# MHForever-PS5 build host: the base image (toolchain/base: Arch, LLVM, meson, glslang; PS5 SDK + RADV live in the
# mounted third_party/) plus what MHForever's Linux build needs (docs: BUILDING.md).
ARG BASE=mhforever-ps5-base:b0
FROM ${BASE}
RUN pacman -Syu --noconfirm --needed \
      ffmpeg nasm libx11 libxext libxrandr libxcursor libxi libxfixes libxss libxtst libxkbcommon wayland \
      wayland-protocols libdecor mesa libglvnd vulkan-icd-loader vulkan-headers vulkan-swrast \
      shaderc spirv-tools python-tomli xorg-server-xvfb \
    && pacman -Scc --noconfirm
WORKDIR /work
# pspdev for MHForever's own PSP test programs (homebrew/), pinned as MHForever's CI pins it (.github/workflows).
ARG PSPDEV_RELEASE=v20261001
ARG PSPDEV_SHA256=a86efe624e770005290919617859e9df24bd8fcd3e364f4587f23ec7364b0acd
RUN curl -sSfL --retry 5 -o /tmp/pspdev.tar.gz \
      "https://github.com/pspdev/pspdev/releases/download/${PSPDEV_RELEASE}/pspdev-ubuntu-latest-x86_64.tar.gz" \
    && echo "${PSPDEV_SHA256}  /tmp/pspdev.tar.gz" | sha256sum --check - \
    && tar xzf /tmp/pspdev.tar.gz -C /opt && rm /tmp/pspdev.tar.gz
# Node.js for MHForever's launcher UI: its CLI installer prepares the game's executable from the player's own ISO.
RUN pacman -Sy --noconfirm --needed nodejs npm webkit2gtk-4.1 gtk3 && pacman -Scc --noconfirm
