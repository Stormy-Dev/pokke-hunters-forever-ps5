# The build image with Vulkan's validation layer, for toolchain/b.sh vk-validate. An image of its own: the builds stay as they are.
FROM mhforever-ps5-build:3
RUN pacman -Sy --noconfirm --needed vulkan-validation-layers && pacman -Scc --noconfirm
