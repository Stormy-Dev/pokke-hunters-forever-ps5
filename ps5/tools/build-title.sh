#!/usr/bin/env bash
# MHForever-PS5 titles — build script (one title per call).
# SPDX-License-Identifier: GPL-3.0-or-later
# From OpenMCM2-PS5's tools/build-title.sh (itself after RUFFLE5 ruffle-ps5-title/build-title.sh): the same
# hardware-proven chain — the shell, ruffle-ps5-m1's shim in title mode, PS5_Vulkan's radv-link.sh recipe, the
# ps5-rust-title converter + FSELF signer — with the title's C++ built by CMake (ps5/CMakeLists.txt) instead of Rust.
#
# Runs in the build container (toolchain/b.sh title <folder>):
#   PS5_VULKAN_DIR   PS5_Vulkan checkout with .deps/native/radv-release/lib/libvulkan_radeon.ps5.a
#   PS5_PAYLOAD_SDK  its SDK (default $PS5_VULKAN_DIR/.deps/native/ps5-payload-sdk)
#   LLVM_CONFIG      host llvm-config
#   PS5_RUST_KIT / PS5_RUST_M1   RUFFLE5's ps5-rust-title / ruffle-ps5-m1
#   MHF_BUILD_ID     shown in the log (default: <prefix>-date-mhf.<rev>-ps5.<rev>)
#   MHF_DISC         the game's release (ULUS10391, ULES01213), each in its own build folders (see below)
#   MHF_MODULE=1     with MHF_DISC: the title without recompiled code, in folders of its own (build-module-<DISC_ID>); it
#                    translates the player's disc itself. Default: the code is linked in, as the kit does
#   ps5/tools/build-title.sh <title folder> [--clean]
#     → <title>/build[-<DISC_ID>]/app/<titleId>/ and <title>/build[-<DISC_ID>]/<ZIP_NAME>-<id>.zip
# A title folder holds sce_sys/ (param.json, icon0.png) and title.env (APP_NAME, LOG_NAME, ZIP_NAME, BUILD_PREFIX,
# TARGET: the CMake target in ps5/CMakeLists.txt).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
log() { echo "==> $*"; }
ok()  { echo "   ✓ $*"; }
die() { echo "error: $*" >&2; exit 1; }
need() { [[ -e "$1" ]] || die "$2"; }

CLEAN=0; TITLE=""
for a in "$@"; do case "$a" in --clean) CLEAN=1 ;; -h|--help) sed -n '2,20p' "$0"; exit 0 ;; -*) die "unknown option $a" ;; *) TITLE="$a" ;; esac; done
[[ -n "$TITLE" ]] || die "usage: tools/build-title.sh <title folder> [--clean]"
HERE="$(cd "$TITLE" && pwd)"
need "$HERE/title.env" "$HERE has no title.env"
# shellcheck source=/dev/null
source "$HERE/title.env"
for v in APP_NAME LOG_NAME ZIP_NAME BUILD_PREFIX TARGET; do [[ -n "${!v:-}" ]] || die "title.env sets no $v"; done
cd "$ROOT"
JOBS="${JOBS:-8}"
NICE=(nice -n 19); command -v ionice >/dev/null 2>&1 && NICE+=(ionice -c 2 -n 7)

# --- 1. environment -------------------------------------------------------------------------------
if [[ -z "${LLVM_CONFIG:-}" && -x "$HOME/llvm18/bin/llvm-config" ]]; then export LLVM_CONFIG="$HOME/llvm18/bin/llvm-config"; fi
[[ -n "${LLVM_CONFIG:-}" ]] || die "LLVM_CONFIG not set"
export LLVM_CONFIG
LLVM_BIN="$("$LLVM_CONFIG" --bindir)"; export PATH="$LLVM_BIN:$HOME/.local/bin:$PATH"
VK="${PS5_VULKAN_DIR:-$HOME/ps5gpu/PS5_Vulkan}"
MESA_SRC="${PS5_MESA_DIR:-$(dirname "$VK")/PS5_Mesa}" # RADV's source (its licences go into the package)
need "$VK/tools/radv-link.sh" "PS5_VULKAN_DIR=$VK has no tools/radv-link.sh"
RADV_ARCHIVE="${RADV_ARCHIVE:-$VK/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a}"
need "$RADV_ARCHIVE" "no RADV archive at $RADV_ARCHIVE — run toolchain/b.sh radv first"
SDK="${PS5_PAYLOAD_SDK:-$VK/.deps/native/ps5-payload-sdk}"
need "$SDK/bin/prospero-clang" "no prospero-clang under PS5_PAYLOAD_SDK=$SDK"
need "$SDK/target/lib/libps5platform.a" "$SDK has no platform layer (libps5platform.a): the title needs PS5_Vulkan's SDK (.deps/native/ps5-payload-sdk), not the plain v0.43"
export PS5_PAYLOAD_SDK="$SDK"
SYSROOT="$SDK/target"; STUBDIR="$SYSROOT/lib"
TCC="$SDK/bin/prospero-clang"; TCXX="$SDK/bin/prospero-clang++"; LLD="$SDK/bin/prospero-lld"
TBIN="$("$SDK/bin/prospero-llvm-config" --bindir 2>/dev/null || true)"; [[ -n "$TBIN" ]] || TBIN="$LLVM_BIN"
NM="$TBIN/llvm-nm"; READELF="$TBIN/llvm-readelf"; AR="$TBIN/llvm-ar"; OBJDUMP="$TBIN/llvm-objdump"
for t in "$TCC" "$TCXX" "$LLD" "$NM" "$READELF" "$AR"; do [[ -x "$t" ]] || die "missing tool: $t"; done
KIT="${PS5_RUST_KIT:-/om/RUFFLE5/ps5-rust-title}"; KIT="$(cd "$KIT" 2>/dev/null && pwd || true)"
[[ -n "$KIT" && -f "$KIT/native-app/native_app_builder.cpp" ]] || die "ps5-rust-title kit not found (PS5_RUST_KIT=<path>)"
M1="${PS5_RUST_M1:-/om/RUFFLE5/ruffle-ps5-m1}"; M1="$(cd "$M1" 2>/dev/null && pwd || true)"
[[ -n "$M1" && -f "$M1/shim/ps5_shim.c" ]] || die "ruffle-ps5-m1 kit not found (PS5_RUST_M1=<path>)"
NATIVE="$KIT/native-app"
TOOL="$KIT/host/ps5-native-tool"
if [[ ! -x "$TOOL" ]]; then
    log "building the host converter (clang++ + zlib)"
    ZI="${ZLIB_INCLUDE:-$VK/.deps/native/zlib/root/usr/include}"; ZA="${ZLIB_ARCHIVE:-$VK/.deps/native/zlib/root/usr/lib/libz.a}"
    [[ -f "$ZA" && -f "$ZI/zlib.h" ]] || die "static zlib not found (ZLIB_INCLUDE/ZLIB_ARCHIVE; build-radv-server.sh's setup makes one)"
    mkdir -p "$KIT/host"
    clang++ -std=c++20 -O2 -static -I "$ZI" "$NATIVE/native_app_builder.cpp" "$NATIVE/self_container.cpp" \
        "$NATIVE/elf_object.cpp" "$NATIVE/sce_module_writer.cpp" "$ZA" -o "$TOOL"
fi
LIBC_PRX="$NATIVE/runtime/libc.prx"; need "$LIBC_PRX" "native-app/runtime/libc.prx missing"
(cd "$NATIVE/runtime" && sha256sum -c libc.prx.sha256 >/dev/null) || die "libc.prx does not match its pinned digest"
ok "SDK $SDK ($("$TCC" --version | head -1)); RADV $(du -h "$RADV_ARCHIVE" | cut -f1); kit $KIT; m1 $M1; $JOBS jobs"

# Hardware-validated loader profile (Jelly5 app/scripts/build.sh, PS5_Vulkan tools/build-radv-title.sh).
MODULE_SDK=0x02000009
COMPANION_SDK=0x08050001
FSELF_MAGIC=0x1D3D154F
TFLAGS=(-fno-plt -fno-stack-protector -ffunction-sections -fdata-sections)

PARAM="$HERE/sce_sys/param.json"
TITLE_ID="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$PARAM")"
# MHF_TITLE_ID=<PPSAnnnnn>: another ID than param.json's (a release beside the developer's test title).
PARAM_ID="$TITLE_ID"; TITLE_ID="${MHF_TITLE_ID:-$TITLE_ID}"
[[ "$TITLE_ID" =~ ^[A-Z]{4}[0-9]{5}$ ]] || die "MHF_TITLE_ID=$TITLE_ID is not a title ID (PPSA12345)"
# MHF_DISC=<DISC_ID> (ULUS10391, ULES01213): the game recompiled from that release (mhforever/user_data/generated/
# <DISC_ID>), in its own build folders (ps5/build-<DISC_ID>, <title>/build-<DISC_ID>), so going from one release to the
# other rebuilds nothing. Without it: ps5/build and <title>/build, with whatever MHF_CMAKE_ARGS configured there.
# MHF_MODULE=1: no recompiled code in the title: it translates the player's disc itself (or loads a game module, -DMHF_PS5_DEV_MODULE=ON). With MHF_DISC for that release
# (build-module-<DISC_ID>), without it for both, and the title takes the one whose files are on the console (build-module).
SUFFIX=""
[[ "${MHF_MODULE:-}" == 0 ]] && MHF_MODULE=""
if [[ -n "${MHF_DISC:-}" ]]; then
    case "$MHF_DISC" in
        ULUS10391) PROGRAM=mhfu-us ;;
        ULES01213) PROGRAM=mhfu ;;
        *) die "MHF_DISC=$MHF_DISC: not a release this port builds (ULUS10391, ULES01213)" ;;
    esac
    GENERATED="$(cd "$ROOT/.." && pwd)/mhforever/user_data/generated/$MHF_DISC"
    [[ -n "${MHF_MODULE:-}" ]] || need "$GENERATED" "no recompiled code at $GENERATED (games/mhfu/tools/prepare.py, BUILDING.md)"
    SUFFIX="-$MHF_DISC"
    if [[ -n "${MHF_MODULE:-}" ]]; then
        SUFFIX="-module-$MHF_DISC"
        REGION="$(bash "$ROOT/tools/region-data.sh" "$MHF_DISC")"
        MHF_CMAKE_ARGS="-DMHF_PS5_DEV_MODULE=OFF -DMHF_MHFU_MODULE=ON -DMHF_MHFU_DISC=$MHF_DISC -DMHF_MHFU_REGION_DATA=$REGION -DMHF_MHFU_GENERATED= -DMHF_MHFU_PROGRAM_NAME=$PROGRAM ${MHF_CMAKE_ARGS:-}"
    else
        MHF_CMAKE_ARGS="-DMHF_MHFU_GENERATED=$GENERATED -DMHF_MHFU_PROGRAM_NAME=$PROGRAM ${MHF_CMAKE_ARGS:-}"
    fi
elif [[ -n "${MHF_MODULE:-}" ]]; then
    SUFFIX="-module"
    REGION="$(bash "$ROOT/tools/region-data.sh" ULUS10391 ULES01213)"
    MHF_CMAKE_ARGS="-DMHF_PS5_DEV_MODULE=OFF -DMHF_MHFU_MODULE=ON -DMHF_MHFU_DISC=ULUS10391;ULES01213 -DMHF_MHFU_REGION_DATA=$REGION -DMHF_MHFU_GENERATED= -DMHF_MHFU_PROGRAM_NAME=mhfu ${MHF_CMAKE_ARGS:-}"
fi
BUILD="$HERE/build$SUFFIX"; APPDIR="$BUILD/app/$TITLE_ID"
[[ $CLEAN == 1 ]] && rm -rf "$BUILD"
rm -rf "$BUILD/obj" "$BUILD/stubs" "$BUILD/setting.txt"; mkdir -p "$BUILD/obj" "$BUILD/stubs" "$BUILD/app"

# --- 2. the title's C++ (CMake, ps5/CMakeLists.txt) ------------------------------------------------------
[[ -f "$ROOT/../tools/local.env" ]] && source "$ROOT/../tools/local.env"
if [[ -z "${MHF_BUILD_ID:-}" ]]; then
    rev() { git -C "$1" rev-parse --short HEAD 2>/dev/null || echo none; }
    dirty() { [[ -n "$(git -C "$1" status --porcelain --untracked-files=no 2>/dev/null)" ]] && echo "+" || true; }
    MHF_BUILD_ID="$BUILD_PREFIX-$(date -u +%Y%m%d-%H%M)-mhf.$(rev "$ROOT/../mhforever")$(dirty "$ROOT/../mhforever")-ps5.$(rev "$ROOT")$(dirty "$ROOT")"
fi
export MHF_BUILD_ID
ok "build id $MHF_BUILD_ID"
# The developer's own address (tools/local.env, not committed): only the test titles have it built in, never a release.
LOG_HOST=""; [[ "$BUILD_PREFIX" == diag || "$BUILD_PREFIX" == probe ]] && LOG_HOST="${MHF_LOG_HOST:-}"
CM="$ROOT/build$SUFFIX"
cmake -G Ninja -S "$ROOT" -B "$CM" -DCMAKE_TOOLCHAIN_FILE="$ROOT/../toolchain/ps5.cmake" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DMHF_BUILD_ID="$MHF_BUILD_ID" -DMHF_LOG_HOST="$LOG_HOST" -DMHF_PS5_TITLE_DIR="/data/homebrew/$TITLE_ID" ${MHF_CMAKE_ARGS:-} >/dev/null
"${NICE[@]}" cmake --build "$CM" -j "$JOBS" --target "$TARGET"
LINKFILE="$(find "$CM" -name "$TARGET.link" | head -1)"
need "$LINKFILE" "CMake built $TARGET but wrote no $TARGET.link"
mapfile -t TITLE_INPUTS < "$LINKFILE"
ok "$TARGET: ${#TITLE_INPUTS[@]} objects and archives"
# the shim in title mode (-DPS5_TITLE): libkernel-backed bodies for the POSIX calls the SDK's libc.a
# implements with raw syscalls, the FBSD_1.0 symver wrappers std binds, --wrap=ioctl's SO_NBIO body
"$TCC" -O2 -Wall -DPS5_TITLE "${TFLAGS[@]}" -c "$M1/shim/ps5_shim.c" -o "$BUILD/obj/ps5_shim_title.o"
"$TCC" -O2 -Wall "${TFLAGS[@]}" -c "$M1/shim/execinfo_stub.c" -o "$BUILD/obj/execinfo_stub.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$ROOT/shell/dl_stubs.c" -o "$BUILD/obj/dl_stubs.o"
"$AR" rcs "$BUILD/obj/libps5shim_title.a" "$BUILD/obj/ps5_shim_title.o" "$BUILD/obj/execinfo_stub.o" "$BUILD/obj/dl_stubs.o"
SHIM_LIBS=("$BUILD/obj/libps5shim_title.a")

# --- 3. the shell and the runtime pieces ---------------------------------------------------------------
# The CRT and C++ runtime are PS5_Vulkan's copies (tooling/native: the ones RADV titles ship with —
# the CRT sets the IEEE floating-point state); the converter, linker script, stubs and libc.prx are
# the kit's (the same BlackBearReloaded tail, hardware-validated with Rust std).
log "compiling the shell and the native-app runtime"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -DTITLE_ID="\"$TITLE_ID\"" -DAPP_NAME="\"$APP_NAME\"" \
    -DLOG_NAME="\"$LOG_NAME\"" -c "$ROOT/shell/main.c" -o "$BUILD/obj/main.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$ROOT/shell/pad.c" -o "$BUILD/obj/pad.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$ROOT/shell/libc_fixes.c" -o "$BUILD/obj/libc_fixes.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$KIT/shell/boot_log.c" -o "$BUILD/obj/boot_log.o"
VKNATIVE="$VK/tooling/native"; [[ -f "$VKNATIVE/app_crt.cpp" ]] || VKNATIVE="$NATIVE"
"$TCXX" -std=c++20 -O2 -fno-exceptions -fno-rtti "${TFLAGS[@]}" -c "$VKNATIVE/app_crt.cpp" -o "$BUILD/obj/app_crt.o"
"$TCXX" -std=c++20 -O2 -fno-exceptions -fno-rtti "${TFLAGS[@]}" -c "$VKNATIVE/app_cpp_runtime.cpp" -o "$BUILD/obj/app_cpp_runtime.o"
# libunwind.a names "pthread" as a dependent library; the console's pthreads come from libkernel.
"$AR" rcs "$BUILD/obj/libpthread.a" "$BUILD/obj/app_cpp_runtime.o"
"$TCC" -std=gnu11 -O2 -w "${TFLAGS[@]}" -c "$NATIVE/stubs/libc_ext.c" -o "$BUILD/obj/libc_ext.o"
"$TCC" -std=gnu11 -O2 -w "${TFLAGS[@]}" -c "$NATIVE/stubs/evo_dns.c" -o "$BUILD/obj/evo_dns.o"
"$TCC" -std=gnu11 -O2 -w "${TFLAGS[@]}" -c "$NATIVE/stubs/malloc_shim.c" -o "$BUILD/obj/malloc_shim.o"
# malloc_shim first as in the kit; with the platform's --wrap=malloc it is only the __real_ fallback
RUNTIME_OBJS=("$BUILD/obj/malloc_shim.o" "$BUILD/obj/app_crt.o" "$BUILD/obj/app_cpp_runtime.o"
              "$BUILD/obj/libc_ext.o" "$BUILD/obj/evo_dns.o")
OBJS=("$BUILD/obj/main.o" "$BUILD/obj/pad.o" "$BUILD/obj/libc_fixes.o" "$BUILD/obj/boot_log.o")

# --- 4. the RADV link recipe (PS5_Vulkan tools/radv-link.sh) ----------------------------------------
export PS5_CLANG="$LLVM_BIN/clang"        # for Clang's builtins archive (__emutls_get_address)
# The recipe names the builtins by their classic path (lib/linux/libclang_rt.builtins-x86_64.a, as
# Debian's clang lays them out); the LLVM release tarball uses the per-target layout. Same archive.
RES="$("$PS5_CLANG" --print-resource-dir)"
if [[ ! -f "$RES/lib/linux/libclang_rt.builtins-x86_64.a" && -f "$RES/lib/x86_64-unknown-linux-gnu/libclang_rt.builtins.a" ]]; then
    mkdir -p "$RES/lib/linux"
    ln -sf ../x86_64-unknown-linux-gnu/libclang_rt.builtins.a "$RES/lib/linux/libclang_rt.builtins-x86_64.a"
    ok "builtins: the tarball's per-target libclang_rt.builtins.a linked under the name radv-link.sh expects"
fi
# shellcheck source=/dev/null
source "$VK/tools/radv-link.sh"
radv_link_recipe "$VK" "$SDK" "$RADV_ARCHIVE" || die "radv_link_recipe failed (missing input above)"
PLATFORM="$SDK/target/lib/libps5platform.a"
ok "RADV link: ${#radv_link_inputs[@]} inputs, ${#radv_link_flags[@]} flags (wraps + ps5_* bindings)"

# --- 5. PRX import stubs for system modules the SDK has no link stub for -----------------------------
# AGC: RADV's command processor imports (libSceAgc / libSceAgcDriver), as PS5_Vulkan's titles stub them.
UNDEF="$BUILD/obj-undef.txt"
for o in "${OBJS[@]}" "${RUNTIME_OBJS[@]}" "${TITLE_INPUTS[@]}" "${SHIM_LIBS[@]}" "$RADV_ARCHIVE" "$PLATFORM"; do
    "$NM" -u "$o" 2>/dev/null | grep -oE '\bsce[A-Za-z0-9_]+' || true
done | sort -u > "$UNDEF"
PRX_STUB_SOS=()
for base in libSceVideodec2 libSceAudiodec libSceAgc libSceAgcDriver libSceCommonDialog libSceWebBrowserDialog; do
    csrc="$BUILD/stubs/$base.c"; : > "$csrc"
    while read -r s; do
        case "$base" in
            libSceAgcDriver) [[ "$s" == sceAgcDriver* ]] || continue ;;
            libSceAgc)       [[ "$s" == sceAgc* && "$s" != sceAgcDriver* ]] || continue ;;
            libSceVideodec2) [[ "$s" == sceVideodec2* ]] || continue ;;
            libSceAudiodec)  [[ "$s" == sceAudiodec* ]] || continue ;;
            libSceCommonDialog) [[ "$s" == sceCommonDialog* ]] || continue ;;
            libSceWebBrowserDialog) [[ "$s" == sceWebBrowserDialog* ]] || continue ;;
        esac
        echo "void $s(void){}" >> "$csrc"
    done < "$UNDEF"
    [[ -s "$csrc" ]] || continue
    so="$BUILD/stubs/$base.so"
    "$TCC" -shared -nostdlib -nodefaultlibs -fPIC -Wl,-soname,"$base.sprx" -o "$so" "$csrc"
    PRX_STUB_SOS+=("$so")
    printf '   %-28s %s syms\n' "$base.sprx" "$(wc -l < "$csrc")"
done
ok "sce* imports: $(wc -l < "$UNDEF") ($(tr '\n' ' ' < "$UNDEF"))"

# --- 6. link (the kit's line + the RADV recipe) ---------------------------------------------------------
log "linking"
CXX_RUNTIME=("$SYSROOT/lib/libc++.a" "$SYSROOT/lib/libc++abi.a" "$SYSROOT/lib/libunwind.a")
# SDK link stubs, minus the WebKit-process and system-process kernel variants: apps import libkernel only.
SDK_STUBS=()
for so in "$STUBDIR"/*.so; do
    case "$(basename "$so")" in libkernel_web.so|libScePosixForWebKit.so|libkernel_sys.so) continue ;; esac
    SDK_STUBS+=("$so")
done
# libc.a without its raw-syscall members (a title may not execute the syscall instruction)
LIBC_TITLE="$BUILD/obj/libc_title.a"
rm -rf "$BUILD/libc-title"; mkdir -p "$BUILD/libc-title"
(cd "$BUILD/libc-title" && "$AR" x "$SYSROOT/lib/libc.a" && rm -f mman.o mount.o syscalls.o && "$AR" rcs "$LIBC_TITLE" ./*.o)
LINK_LOG="$BUILD/link.log"
printf 'int ps5_import_count(void) { return 0; }\nconst char *ps5_import_null(int i) { (void)i; return 0; }\n' > "$BUILD/obj/import_check0.c"
"$TCC" -std=gnu11 -O1 -fPIC -w "${TFLAGS[@]}" -c "$BUILD/obj/import_check0.c" -o "$BUILD/obj/import_check0.o"
link_app() {
    # The kit's line (--allow-multiple-definition for evo_dns's resolver names; --wrap=ioctl for
    # std's set_nonblocking → SO_NBIO) with the RADV recipe's wraps/bindings and inputs spliced in:
    # the archive whole, then libc++/libc++abi/libunwind + builtins + the platform layer as a group.
    # --no-dynamic-linker (+ -z nodynamic-undefined-weak, the name newer lld gives the same rule):
    # Mesa's dispatch tables name every Vulkan entry point through a weak reference, hundreds of
    # which nothing defines (vk_common_*, wsi_*); without this lld exports each as a dynamic import
    # and the converter refuses them. With it they resolve to 0 at link time, as PS5_Vulkan's and
    # PS5_RetroArch's titles link (tools/check-driver.sh, build-title.sh). std's weak references
    # (posix_spawn_file_actions_addchdir_np) resolve the same way.
    "$LLD" -T "$NATIVE/ps5-pie.ld" --eh-frame-hdr --allow-multiple-definition \
        --no-dynamic-linker -z nodynamic-undefined-weak \
        --wrap=ioctl "${radv_link_flags[@]}" \
        --version-script "$NATIVE/app-symbols.map" --exclude-libs=ALL --error-limit=0 \
        -L "$BUILD/obj" -e _start -o "$BUILD/llvm-pie.elf" \
        "${RUNTIME_OBJS[@]}" "${OBJS[@]}" "$@" "${PRX_STUB_SOS[@]}" \
        --start-group "${TITLE_INPUTS[@]}" "${SHIM_LIBS[@]}" --end-group "${CXX_RUNTIME[@]}" \
        "${radv_link_inputs[@]}" \
        --as-needed "${SDK_STUBS[@]}" "${PRX_STUB_SOS[@]}" \
        --start-group "$LIBC_TITLE" --end-group \
        2> "$LINK_LOG"
}
if ! link_app "$BUILD/obj/import_check0.o"; then
    grep -oE "undefined symbol: .*" "$LINK_LOG" | sed 's/^undefined symbol: //' | sort -u > "$BUILD/undefined-symbols.txt" || true
    if [[ -s "$BUILD/undefined-symbols.txt" ]]; then
        echo "   $(wc -l < "$BUILD/undefined-symbols.txt") undefined symbols (build/undefined-symbols.txt):"
        head -60 "$BUILD/undefined-symbols.txt" | sed 's/^/     /'
    else tail -30 "$LINK_LOG"; fi
    die "link failed — send me build/undefined-symbols.txt or the lines above"
fi
# Runtime import check: the loader binds an import the console does not export to NULL, silently.
# Relink with a table of every import; the shell can toast the NULL ones at start. The imports are
# what the converter sees: the undefined entries of the dynamic symbol table (not nm's static
# table, where Mesa's unresolved weak entry points still appear as 'w').
IMPORTS="$BUILD/imports.txt"
"$READELF" --dyn-syms "$BUILD/llvm-pie.elf" | awk '$7=="UND" && $8!="" {print $8}' | sed 's/@.*//' | sort -u > "$IMPORTS"
python3 - "$IMPORTS" "$BUILD/obj/import_check.c" <<'PY'
import sys
names = [n for n in open(sys.argv[1]).read().split() if n and not n.startswith("ps5_import")]
c = ["/* generated by build-title.sh: every import of the eboot */"]
c += ["extern void %s(void) __asm__(\"%s\") __attribute__((weak));" % (n.replace('@','_').replace('.','_'), n) for n in names]
c += ["static const void *const s_addr[] = {"] + ["    (const void *)&%s," % n.replace('@','_').replace('.','_') for n in names] + ["};"]
c += ["static const char *const s_name[] = {"] + ['    "%s",' % n for n in names] + ["};"]
c += ["int ps5_import_count(void) { return %d; }" % len(names),
      "const char *ps5_import_null(int i) { return s_addr[i] ? 0 : s_name[i]; }"]
open(sys.argv[2], "w").write("\n".join(c) + "\n")
PY
"$TCC" -std=gnu11 -O1 -fPIC -w "${TFLAGS[@]}" -c "$BUILD/obj/import_check.c" -o "$BUILD/obj/import_check.o"
link_app "$BUILD/obj/import_check.o" || { tail -30 "$LINK_LOG"; die "relink with the import check failed"; }
ok "linked $(stat -c %s "$BUILD/llvm-pie.elf") bytes, $(wc -l < "$IMPORTS") imports"
if "$READELF" -d "$BUILD/llvm-pie.elf" | grep NEEDED | grep -E 'libkernel_|PosixForWebKit'; then
    die "the app imports a kernel variant (above): it would die before main"
fi
"$READELF" -d "$BUILD/llvm-pie.elf" | grep NEEDED | sed 's/^ */   /'
if "$READELF" -l "$BUILD/llvm-pie.elf" | grep -q 'TLS'; then die "the ELF has a TLS segment"; fi
# The title that goes without recompiled code must really have none (mhf_gen is the namespace of every generated function).
if [[ -n "${MHF_MODULE:-}" ]]; then
    generated="$("$NM" "$BUILD/llvm-pie.elf" | grep -c '_ZN7mhf_gen' || true)"
    [[ "$generated" == 0 ]] || die "$generated symbols of recompiled code in a title that must have none"
    ok "no recompiled code in the image"
fi
# every import must be something a library THIS title links exports: the SDK stubs (minus the
# kernel variants) and the generated AGC stubs
"$NM" -D --defined-only "${SDK_STUBS[@]}" "${PRX_STUB_SOS[@]}" 2>/dev/null | awk 'NF==3{print $3}' | sort -u > "$BUILD/sdk-exports.txt"
if missing=$(comm -23 "$IMPORTS" "$BUILD/sdk-exports.txt" | grep -v '^ps5_import'); [[ -n "$missing" ]]; then
    echo "   imports no linked library exports (the loader would bind them to NULL):"; echo "$missing" | sed 's/^/     /'
    die "unexported imports — send me the list above"
fi
ok "import check: all $(wc -l < "$IMPORTS") imports are exported by the title's libraries"
# No raw syscalls: a title that executes the syscall instruction dies (SYSTEM_ILLEGAL_FUNCTION_CALL).
if [[ -x "$OBJDUMP" ]]; then
    rawfns=$("$OBJDUMP" -d --no-show-raw-insn "$BUILD/llvm-pie.elf" | awk '/^[0-9a-f]+ <.*>:$/{f=$2} /[[:space:]](syscall|sysenter)$/{print f}' | sort -u | tr '\n' ' ')
    if [[ -n "$rawfns" ]]; then
        echo "   functions that execute a raw syscall (illegal in a title): $rawfns"
        die "raw syscalls in the image — send me the function names above"
    fi
    ok "no raw syscall instructions in the image"
fi

# --- 7. convert, sign, assemble --------------------------------------------------------------------------
log "converting + signing"
CONV_STUB_ARGS=(); for so in "${PRX_STUB_SOS[@]}"; do CONV_STUB_ARGS+=(--stub "$so"); done
"$TOOL" link --in "$BUILD/llvm-pie.elf" --out "$BUILD/eboot.elf" \
    --stub-dir "$STUBDIR" "${CONV_STUB_ARGS[@]}" \
    --module-sdk "$MODULE_SDK" --companion-sdk "$COMPANION_SDK" --file-name eboot.elf
rm -rf -- "$APPDIR"; mkdir -p "$APPDIR/sce_sys" "$APPDIR/sce_module"
"$TOOL" self --sign --in "$BUILD/eboot.elf" --out "$APPDIR/eboot.bin" --magic "$FSELF_MAGIC"
sed "s/$PARAM_ID/$TITLE_ID/g; s/\"conceptId\": \"${PARAM_ID:4}\"/\"conceptId\": \"${TITLE_ID:4}\"/" "$PARAM" > "$APPDIR/sce_sys/param.json"
cp "$LIBC_PRX" "$APPDIR/sce_module/libc.prx"
# The game title's helper: a payload of its own (not part of the title), it brings the disc's picture to the home screen's tile.
if [[ -f "$HERE/tile/tile_helper.c" ]]; then
    cp "$HERE/sce_sys/icon0.png" "$APPDIR/icon.png" # the app's own icon once more: sce_sys/icon0.png may become the disc's
    "$TCC" -std=gnu11 -O2 -Wall -Wextra -Werror -o "$APPDIR/tile.elf" "$HERE/tile/tile_helper.c"
fi
for asset in icon0.png pic0.png pic1.png pic0.dds pic1.dds; do
    [[ -f "$HERE/sce_sys/$asset" ]] && cp "$HERE/sce_sys/$asset" "$APPDIR/sce_sys/"
done
grep -q "\"titleId\": \"$TITLE_ID\"" "$APPDIR/sce_sys/param.json" || die "param.json titleId is not $TITLE_ID"
echo "$MHF_BUILD_ID" > "$APPDIR/build-id.txt"
# test data the title's tests read (ps5/diag/CMakeLists.txt: testdata.txt)
TD="$(find "$CM" -name testdata.txt -path "*${HERE##*/}*" | head -1)"
if [[ -n "$TD" ]]; then while read -r p; do [[ -n "$p" ]] && mkdir -p "$APPDIR/testdata" && cp -r "$p" "$APPDIR/testdata/"; done < "$TD"; fi
# The licences of everything in the package (as MHForever's scripts/package_release.py carries them on a PC), and where
# the source of each part is: the program, libc.prx and RADV are GPL-3 / MIT builds that must travel with their source.
MHF_SRC="$ROOT/../mhforever"; L="$APPDIR/licenses"; mkdir -p "$L"
lic() { [[ -f "$2" ]] && cp "$2" "$L/$1" || die "licence missing: $2"; }
lic LICENSE-GPL-3.0.txt "$MHF_SRC/LICENSE"
lic MHForever-THIRD_PARTY.md "$MHF_SRC/THIRD_PARTY.md"
lic psprecomp-LICENSE.txt "$MHF_SRC/third_party/psprecomp/LICENSE"
lic ppsspp_prx-NOTICE.md "$MHF_SRC/third_party/ppsspp_prx/NOTICE.md"
lic pokke_save_crypto-LICENSE.txt "$MHF_SRC/third_party/pokke_save_crypto/LICENSE"
lic aemu_postoffice-NOTICE.md "$MHF_SRC/third_party/aemu_postoffice/NOTICE.md"
lic FFmpeg-LICENSE.txt "$MHF_SRC/third_party/ffmpeg/FFmpeg-LICENSE.txt"
lic FFmpeg-LICENSE-LGPLv3.txt "$MHF_SRC/third_party/ffmpeg/FFmpeg-LICENSE-LGPLv3.txt"
lic FFmpeg-SOURCE.txt "$MHF_SRC/third_party/ffmpeg/FFmpeg-SOURCE.txt"
lic basisu-LICENSE.txt "$MHF_SRC/third_party/basisu/LICENSE"
lic xxhash-LICENSE.txt "$MHF_SRC/third_party/xxhash/LICENSE"
lic smaa-LICENSE.txt "$MHF_SRC/third_party/smaa/LICENSE.txt"
if [[ -n "${MHF_MODULE:-}" ]]; then lic la-ps5-LICENSE.txt "$MHF_SRC/third_party/la_ps5/LICENSE"; fi
lic LiberationSans-LICENSE.txt "$MHF_SRC/third_party/fonts/liberation-sans/LICENSE"
lic NotoSansJP-LICENSE.txt "$MHF_SRC/third_party/fonts/noto-sans-jp/LICENSE"
lic PBRify-LICENSE.txt "$ROOT/textures/model/LICENSE"
lic texture-networks-NOTICE.md "$ROOT/textures/model/README.md"
# ENet (MIT) keeps its notice in its header only; cityhash (MIT) in its source.
sed -n '/The MIT License/,/\*\//p' "$MHF_SRC/third_party/aemu_postoffice/ext/enet/enet.h" > "$L/enet-LICENSE.txt"
sed -n '1,/^$/p' "$MHF_SRC/third_party/cityhash/cityhash.h" > "$L/cityhash-LICENSE.txt"
# stb (MIT or public domain) keeps its licence at the end of each header.
sed -n '/^This software is available under 2 licenses/,/^\*\/$/p' "$MHF_SRC/third_party/stb/stb_image.h" | sed '$d' > "$L/stb-LICENSE.txt"
lic Mesa-license.rst "$MESA_SRC/docs/license.rst"
lic Mesa-MIT.txt "$MESA_SRC/licenses/MIT"
lic PS5_Vulkan-LICENSE.txt "$VK/LICENSE"
lic PS5_Vulkan-NOTICE.md "$VK/NOTICE.md"
# zlib (linked into the title, zlib licence) from the source PS5_Vulkan built it from.
lic zlib-LICENSE.txt "$VK/.deps/native/zlib/zlib-1.3.2/LICENSE"
lic native-app-LICENSE.txt "$NATIVE/LICENSE"
# The payload SDK's libc parts (their own notices), and LLVM's C++ runtime (libc++, libc++abi, libunwind, builtins).
python3 "$ROOT/tools/libc_licenses.py" "$BUILD/libc-title" "$(dirname "$VK")/PS5_PayloadSDK/libc" > "$L/libc-LICENSES.txt" || die "libc licences incomplete"
sed '1,/^License-Text:/d' "$MESA_SRC/licenses/Apache-2.0" | cat - "$ROOT/licenses/LLVM-exception.txt" > "$L/LLVM-runtime-LICENSE.txt"
[[ -s "$L/enet-LICENSE.txt" && -s "$L/cityhash-LICENSE.txt" ]] || die "ENet or cityhash licence not found"
"$TOOL" self --inspect --file "$APPDIR/eboot.bin" | grep -E "integrity|digest" | sed 's/^/   /' || true
cat > "$L/SOURCES.txt" <<END
$APP_NAME, build $MHF_BUILD_ID

The complete source of this program, and the scripts that build it: https://github.com/Stormy-Dev/pokke-hunters-forever-ps5
(kit-version.txt there has the build's name; every release is a commit of that repository). GPL-3.0, see LICENSE-GPL-3.0.txt.

It is a modified version, made by Stormy-Dev, of MHForever (https://github.com/Mango77x/MHForever, GPL-3.0), and not their build.

What it is built with, each at the commit in the repository's toolchain/THIRD_PARTY.md:
  RADV (Mesa)               https://github.com/mpereiraesaa/PS5_Mesa, with toolchain/patches/PS5_Mesa.patch
  PS5_Vulkan                https://github.com/mpereiraesaa/PS5_Vulkan
  PS5 payload SDK, libc     https://github.com/mihawk-99/PS5_PayloadSDK
  title tools, libc.prx     https://github.com/TheUnwelcomed/RUFFLE5
  texture network (weights) https://github.com/Kim2091/Kim2091-Models, 4x-PBRify_RPLKSRd_V3 by Kim2091 (CC0-1.0)
                            https://github.com/Phhofm/models, 4xBHI_realplksr_dysample_real by Philip Hofmann, CC BY 4.0
                            (https://creativecommons.org/licenses/by/4.0/), changed in form only (half floats)
END
ZIP="$BUILD/$ZIP_NAME-$MHF_BUILD_ID.zip"; rm -f "$BUILD/$ZIP_NAME"-*.zip
(cd "$BUILD/app" && zip -qr "$ZIP" "$TITLE_ID")
( cd "$APPDIR" && find . -type f -print0 | sort -z | xargs -0 sha256sum ) > "$BUILD/SHA256SUMS.txt"
echo "module=${MHF_MODULE:+1} disc=${MHF_DISC:-}" > "$BUILD/setting.txt" # deploy.sh compares it
log "done: $APPDIR"
echo "   $(du -sh "$APPDIR/eboot.bin" | cut -f1) eboot.bin · build $MHF_BUILD_ID · zip: $ZIP"
echo "   deploy: ${MHF_MODULE:+MHF_MODULE=1 }${MHF_DISC:+MHF_DISC=$MHF_DISC }ps5/tools/deploy.sh ps5/${HERE##*/} (FTP to /data/homebrew/$TITLE_ID/); log: tools/logrecv.py"
