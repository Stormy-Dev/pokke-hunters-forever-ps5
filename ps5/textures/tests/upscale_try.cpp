// SPDX-License-Identifier: GPL-3.0-or-later
// upscale_try <model> <in.ppm> <out.ppm> [pictures]: one picture through the network, to compare with realesrgan-ncnn-vulkan's.
#include "upscale_net.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char *);

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    std::string error;
    const auto net = mhf::ps5::UpscaleNet::open(vkGetInstanceProcAddr, argv[1], error);
    if (net == nullptr) return std::printf("no network: %s\n", error.c_str()), 1;
    unsigned w = 0, h = 0;
    const unsigned pictures = argc > 4 ? static_cast<unsigned>(std::atoi(argv[4])) : 1;
    std::FILE *file = std::fopen(argv[2], "rb");
    if (file == nullptr || std::fscanf(file, "P6 %u %u 255", &w, &h) != 2) return 1;
    std::fgetc(file);
    std::vector<std::uint8_t> one(std::size_t{w} * h * 3), in, out;
    if (std::fread(one.data(), 1, one.size(), file) != one.size()) return 1;
    std::fclose(file);
    for (unsigned i = 0; i < pictures; ++i) in.insert(in.end(), one.begin(), one.end());
    const auto since = std::chrono::steady_clock::now();
    if (!net->run(in, w, h, pictures, out, error)) return std::printf("failed: %s\n", error.c_str()), 1;
    std::printf("%s: %u of %ux%u in %.0f ms\n", net->device().c_str(), pictures, w, h, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count());
    const std::size_t size = one.size() * 16;
    for (unsigned i = 1; i < pictures; ++i) {
        if (!std::equal(out.begin(), out.begin() + static_cast<long>(size), out.begin() + static_cast<long>(size * i))) return std::printf("picture %u differs\n", i), 1;
    }
    file = std::fopen(argv[3], "wb");
    std::fprintf(file, "P6\n%u %u\n255\n", 4 * w, 4 * h);
    std::fwrite(out.data(), 1, size, file);
    return std::fclose(file);
}
