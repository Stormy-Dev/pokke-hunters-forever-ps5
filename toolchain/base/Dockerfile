# MHForever-PS5 base build host (taken over from the OpenMCM2-PS5 project, so this project builds on its own).
# Arch Linux, the host PS5_Vulkan supports (docs/GETTING_STARTED.md). Runs as linux/amd64, on a Mac too. Host tools only;
# SDK, Mesa and RADV live in this project's third_party/ (mounted at /om).
FROM --platform=linux/amd64 archlinux@sha256:ff915a70e9b20e35d4bd0b596df4d5955ad252c3df03b9fcc8f71890ea5ae334

# pacman's sandbox (Landlock) is not reliable under emulation.
RUN sed -i 's/^#\?DisableSandbox.*/DisableSandbox/' /etc/pacman.conf || true; \
    grep -q '^DisableSandbox' /etc/pacman.conf || sed -i '/^\[options\]/a DisableSandbox' /etc/pacman.conf

# Arch's packages as they were on the day this project's images were made (its archive keeps every day): a compiler of
# next year must not break the build. -Syyuu also goes back from a newer base image.
ARG ARCH_DATE=2026/12/16
RUN echo "Server=https://archive.archlinux.org/repos/${ARCH_DATE}/\$repo/os/\$arch" > /etc/pacman.d/mirrorlist
RUN pacman -Syyuu --noconfirm --needed \
      base-devel clang llvm llvm-libs lld make cmake ninja meson python python-pip python-mako \
      python-markupsafe python-yaml python-packaging git curl wget unzip tar pkgconf rsync \
      libclc spirv-llvm-translator spirv-tools spirv-headers glslang ccache zlib rustup which zip \
    && pacman -Scc --noconfirm

# Rust nightly + rust-src, pinned to the one RUFFLE5 ran on hardware with; newer ones refuse its target file.
ARG RUST_NIGHTLY=nightly-2026-10-20
ENV RUSTUP_HOME=/opt/rustup CARGO_HOME=/opt/cargo PATH=/opt/cargo/bin:$PATH
RUN rustup toolchain install ${RUST_NIGHTLY} --profile minimal --component rust-src \
    && rustup default ${RUST_NIGHTLY} && rustc -Vv

WORKDIR /work
