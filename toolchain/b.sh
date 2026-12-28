#!/usr/bin/env bash
# Builds in the container. Usage: toolchain/b.sh base | image | radv | sdk | pc | pc-test | asan | asan-test | vk-validate | ps5-config | ps5 | host-test | ps5-pc-check | title <diag|…> | module <DISC_ID> | shell
#   pc:      MHForever Linux reference build (linux-clang, no launcher) → mhforever/build/linux-clang
#   title:   MHF_DISC=<DISC_ID> its release; MHF_MODULE=1 without recompiled code: the app translates the player's disc itself
#            (with MHF_DISC for that release, without it for both)
#   sdk:     the PS5 SDK alone, for `module` (radv makes it too)
#   pc-test: ctest of that build, as it is: run pc first, it builds nothing itself
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; IMG="${MHF_IMG:-mhforever-ps5-build:3}"; BASE="${MHF_BASE_IMG:-mhforever-ps5-base:b0}"
# This project's own PS5 SDK, Mesa/RADV and title kit (third_party/, not in git), mounted at /om.
TP="$ROOT/third_party"
run() { docker run --rm --security-opt label=disable --platform linux/amd64 -v "$ROOT":/work -v "$TP":/om:ro \
          -e PS5_VULKAN_DIR=/om/PS5_Vulkan -e PS5_PAYLOAD_SDK=/om/PS5_Vulkan/.deps/native/ps5-payload-sdk -e LLVM_CONFIG=/usr/bin/llvm-config -e JOBS="${JOBS:-8}" -e PART \
          -w /work/mhforever "$IMG" bash -c "$1"; }
{ # read whole before anything runs: a change to this file does not reach a run under way
case "${1:-}" in
  base) docker build --platform linux/amd64 -t "$BASE" "$ROOT/toolchain/base" ;;
  image) docker build --platform linux/amd64 --build-arg BASE="$BASE" -t "$IMG" "$ROOT/toolchain" ;;
  # RADV for the titles, from third_party/PS5_Mesa (this project's branch) into PS5_Vulkan/.deps/native/radv-release.
  # Mounted where its build caches were made (/work/third_party), so that only what changed is compiled again.
  radv) # It builds the branch's last commit: a change not committed would be left out without a word.
        [ -z "$(git -C "$TP/PS5_Mesa" status --porcelain -uno)" ] || { echo "PS5_Mesa has changes that are not committed: they would not be built"; exit 1; }
        grep -q "^mesa_revision=$(git -C "$TP/PS5_Mesa" rev-parse HEAD)" "$TP/PS5_Vulkan/tools/build-radv.sh" || { echo "PS5_Vulkan/tools/build-radv.sh names another commit of PS5_Mesa than its last: set mesa_revision"; exit 1; }
        # (safe.directory: on Linux the folder is not root's, and git would not read it. ninja gets JOBS by way of a wrapper.)
        docker run --rm --security-opt label=disable --platform linux/amd64 -v "$TP":/work/third_party -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' -e LLVM_CONFIG=/usr/bin/llvm-config \
          -e PS5_VULKAN_DIR=/work/third_party/PS5_Vulkan -e JOBS="${JOBS:-8}" -w /work/third_party/PS5_Vulkan "$BASE" bash -c '
          n=$(command -v ninja || echo "$HOME/.local/bin/ninja"); printf "#!/bin/sh\nexec %s -j%s \"\$@\"\n" "$n" "$JOBS" > /tmp/ninja && chmod +x /tmp/ninja && export NINJA=/tmp/ninja
          bash tools/setup-native-dependencies.sh && bash tools/build-radv.sh release' ;;
  sdk) docker run --rm --security-opt label=disable --platform linux/amd64 -v "$TP":/work/third_party -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
         -w /work/third_party/PS5_Vulkan "$BASE" bash tools/setup-native-dependencies.sh ;;
  pc) run 'cmake --preset linux-clang -DMHF_BUILD_LAUNCHER=OFF && cmake --build build/linux-clang -j$JOBS' ;;
  pc-test) run 'cd build/linux-clang && SDL_VIDEO_DRIVER=offscreen ctest -j8 --output-on-failure -LE requires_game_data' ;;
  # The options file has its sum in its name: ninja links again when it changed.
  asan) run 'mkdir -p build/linux-clang-asan && o=build/linux-clang-asan/asan_rosetta_$(md5sum < /work/toolchain/asan_rosetta.c | cut -c1-8).o && \
          clang -c /work/toolchain/asan_rosetta.c -o $o && \
          cmake --preset linux-clang-asan -DMHF_BUILD_LAUNCHER=OFF -DCMAKE_EXE_LINKER_FLAGS=/work/mhforever/$o && \
          cmake --build build/linux-clang-asan -j$JOBS' ;;
  # ASan + UBSan (slow): first the tests without a GPU, then those with one (toolchain/asan_rosetta.c says why apart).
  # PART=cpu or PART=gpu runs only the one half.
  asan-test) run 'cd build/linux-clang-asan && export SDL_VIDEO_DRIVER=offscreen MHF_TEST_SLOW=1 UBSAN_OPTIONS=print_stacktrace=1; r=0; \
          [ "$PART" = gpu ] || ASAN_OPTIONS=detect_leaks=0:replace_intrin=1:replace_str=1:intercept_strlen=1 ctest -j6 --timeout 900 --output-on-failure -LE "requires_game_data|opengl|vulkan" -E "host_sdl_seats|host_action_menu" || r=1; \
          [ "$PART" = cpu ] && exit $r; \
          export ASAN_OPTIONS=detect_leaks=0; ctest -j3 --timeout 900 --output-on-failure -L "opengl|vulkan" || r=1; ctest -R "host_sdl_seats|host_action_menu" --output-on-failure || r=1; exit $r' ;;
  # The Vulkan tests under Vulkan's validation layer, with its checks of missing barriers (synchronization validation). Image: toolchain/validation.
  vk-validate) IMG=mhforever-ps5-build:3-validation run 'cd build/linux-clang && export SDL_VIDEO_DRIVER=offscreen MHF_TEST_SLOW=1 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
          VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true VK_LAYER_SETTINGS_PATH=/work/toolchain/vk_layer_settings.txt; ctest -V -j6 --timeout 900 -L vulkan > /tmp/log 2>&1; r=$?; cat /tmp/log; ! grep -qE "VUID-|SYNC-HAZARD|UNASSIGNED-" /tmp/log && exit $r' ;;
  ps5-config) run 'cmake -G Ninja -S . -B build/ps5 -DCMAKE_TOOLCHAIN_FILE=/work/toolchain/ps5.cmake -DCMAKE_BUILD_TYPE=RelWithDebInfo -DMHF_WITH_SDL=OFF -DMHF_BUILD_LAUNCHER=OFF -DMHF_BUILD_TESTS=ON -DMHF_FFMPEG=bundled -DMHF_PSPDEV=/none ${EXTRA:-}' ;;
  ps5) run 'cmake --build build/ps5 -j8 ${TARGETS:+--target $TARGETS} -- -k 0' ;;
  # (Two folders in there are written to: the title kit builds its converter once, radv-link.sh writes a symbol map.)
  title) mkdir -p "$TP/RUFFLE5/ps5-rust-title/host" "$TP/PS5_Vulkan/build"
         docker run --rm --security-opt label=disable --platform linux/amd64 -v "$ROOT":/work -v "$TP":/om:ro -v "$TP/RUFFLE5/ps5-rust-title/host":/om/RUFFLE5/ps5-rust-title/host -v "$TP/PS5_Vulkan/build":/om/PS5_Vulkan/build -e PS5_VULKAN_DIR=/om/PS5_Vulkan -e MHF_CMAKE_ARGS -e MHF_DISC -e MHF_MODULE -e MHF_BUILD_ID -e MHF_LOG_HOST -e MHF_TITLE_ID \
          -e PS5_PAYLOAD_SDK=/om/PS5_Vulkan/.deps/native/ps5-payload-sdk -e LLVM_CONFIG=/usr/bin/llvm-config -e JOBS="${JOBS:-8}" -e PART \
          -w /work "$IMG" bash ps5/tools/build-title.sh "ps5/$2" ;;
  # The player's game module, from mhforever/user_data/generated/<DISC_ID> → ps5/build-code-<DISC_ID>/mhfu-<DISC_ID>.so.
  module) case "${2:-}" in ULUS10391|ULES01213) run "bash /work/ps5/tools/build-module.sh $2" ;; *) echo "usage: toolchain/b.sh module <ULUS10391|ULES01213>" >&2; exit 1 ;; esac ;;
  host-test) run 'mkdir -p /work/build/host-test && cd /work/build/host-test && clang++ -std=c++20 -O1 -g -Wall -Wextra -Wno-missing-field-initializers \
          -I/work/ps5/host -I/work/mhforever/core /work/ps5/host/tests/test_ps5_host_parts.cpp /work/ps5/host/pad_map.cpp /work/ps5/host/pad_seats.cpp \
          /work/ps5/host/audio_queue.cpp /work/ps5/host/vk_presenter.cpp /work/ps5/host/frame_pump.cpp -lvulkan -o test_ps5_host_parts && VK_ICD_FILENAMES=$(ls /usr/share/vulkan/icd.d/lvp_icd*.json | head -1) ./test_ps5_host_parts' ;;
  ps5-pc-check) run 'cmake -G Ninja -S /work/ps5 -B /work/build/pc-check -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ && cmake --build /work/build/pc-check -j$JOBS && cd /work/build/pc-check && VK_ICD_FILENAMES=$(ls /usr/share/vulkan/icd.d/lvp_icd*.json | head -1) ctest --output-on-failure' ;;
  shell) docker run --rm --security-opt label=disable -it --platform linux/amd64 -v "$ROOT":/work -v "$TP":/om:ro -w /work/mhforever "$IMG" bash ;;
  *) sed -n 2,8p "$0"; exit 1 ;;
esac
exit
}
