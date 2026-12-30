// SPDX-License-Identifier: GPL-3.0-or-later
#include "upscale_net.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <compare>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <thread>
#include <utility>

namespace mhf::ps5 {

namespace {

constexpr std::uint32_t kCode[] = {
#include "upscale_spv.inc"
};
constexpr std::uint32_t kMatrixCode[] = {
#include "upscale_matrix_spv.inc"
};
constexpr std::uint32_t kWaveCode[] = {
#include "upscale_fft_spv.inc"
};
// How the features lie and what goes over them. A PC's matrix units (VK_KHR_cooperative_matrix) take 16 channels that lie together, and an edge
// as wide as the widest filter reaches. Everything else goes slice by slice, with fewer multiplications: the wide filter by way of the frequencies,
// those of 3x3 for 2x2 texels at once. Measured on the PS5: 613 ns a texel, where every filter as it is written, slice after slice, took 2604.
struct Way {
    std::uint32_t edge{1}, pack{1}; // empty texels round a picture; slices that lie together
    bool together{true};            // all slices of a few texels before the next texels: what they read is still in the cache
    std::uint32_t outs[3]{4, 2, 4}; // slices a convolution makes at once: the filter of 1, of 3 and the wide one
    std::uint32_t segment{2};       // texels of a row to a sum
    bool waves{true};               // the wide filter by way of the frequencies (upscale_fft.comp)
    bool fours{true};               // filters of 3x3 for 2x2 texels at once
};
constexpr Way kMatrixWay{8, 4, false, {1, 1, 1}, 16, false, false};
// For one read of the weights and the texels: rows of texels, of the wide filter's too, and groups of outputs. The large ones measured on an RTX 4050 and
// an RX 9070 XT, both fastest with them; the small ones let a driver without a graphics processor get through its shaders.
struct Bites {
    std::uint32_t rows, rows_wide, groups;
};
constexpr Bites kBites16{2, 4, 4}, kBites8{1, 1, 2};
constexpr std::chrono::milliseconds kPiece{40}; // of work for the graphics processor at once: a system stops what takes seconds

// Slices of four channels: the network's own width, twice that inside a block, and what the wide filter goes over.
constexpr std::uint32_t kBlocks = 28, kWide = 16, kWider = 32, kPart = 4, kLast = 12;
constexpr std::uint32_t kMaxTexels = 2 * 290 * 290; // of the pictures with their edges: about 700 bytes each

struct Push {
    std::uint32_t size[2], pictures, after, in_at, out_at, also_at, weights_at, bias_at, totals_at;
};
enum After : std::uint32_t { nothing, mish, let_through, add_picture };

// What upscale.comp does; a pipeline each.
struct Step {
    std::uint32_t step, inputs;
    std::int32_t reach;
    auto operator<=>(const Step &) const = default;
};
constexpr std::uint32_t kConvolve = 0, kSegments = 1, kTotals = 2, kNormalize = 3, kEnlarge = 4, kMatrix = 5, kLines = 6, kThere = 7, kMultiply = 8, kBack = 9, kFours = 10;
constexpr Step kSteps[]{{kConvolve, 1, 1}, {kConvolve, kWide, 1}, {kConvolve, kWider, 1}, {kConvolve, kPart, 8}, {kConvolve, kWide, 0}, {kConvolve, kLast, 0},
                        {kSegments, 1, 0}, {kLines, 1, 0}, {kTotals, 1, 0}, {kNormalize, 1, 0}, {kEnlarge, kLast, 0}, {kFours, kWide, 1}, {kFours, kWider, 1}};

// A layer as the model's file has it, in the network's order. No inputs: one weight and one bias for each channel (the normalizations).
struct Layer {
    std::uint32_t inputs, outputs; // channels
    std::int32_t reach{};
    bool bias{true};
    // The wide filter's output lies after the channels it leaves alone, so that nothing is copied: its 16 channels are the last here, not the first.
    bool inputs_turned{}, outputs_turned{};
    bool matrix{};
    std::uint32_t weights_at{}, bias_at{}; // in the weight buffer, by 16 bytes
    std::uint32_t waves_at{};              // the wide filter's, by frequency
    std::uint32_t fours_at{};              // of one of 3x3, for 2x2 texels at once; 0: none
};

std::uint16_t half_of(float value) { // rounds to nearest; the biases are far from both ends of the range
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const std::uint32_t sign = bits >> 16 & 0x8000u;
    const int exponent = static_cast<int>(bits >> 23 & 0xFFu) - 112;
    std::uint32_t mantissa = bits & 0x7FFFFFu;
    if (exponent >= 31) return static_cast<std::uint16_t>(sign | 0x7BFFu);
    if (exponent <= 0) {
        if (exponent < -10) return static_cast<std::uint16_t>(sign);
        mantissa = (mantissa | 0x800000u) >> (1 - exponent);
        return static_cast<std::uint16_t>(sign | ((mantissa + 0x1000u) >> 13));
    }
    return static_cast<std::uint16_t>(sign | ((static_cast<std::uint32_t>(exponent) << 23 | mantissa) + 0x1000u) >> 13);
}

float float_of(std::uint16_t half) {
    const int exponent = half >> 10 & 31, mantissa = half & 1023;
    const float value = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24) : std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25);
    return (half & 0x8000u) != 0 ? -value : value;
}

std::vector<Layer> network() {
    std::vector<Layer> layers{{3, 64, 1}};
    for (std::uint32_t i = 0; i < kBlocks; ++i)
        layers.insert(layers.end(), {{64, 128, 1}, {128, 64, 1}, {16, 16, 8}, {64, 64, 1, true, true, true}, {64, 64, 0, true, true}, {0, 64}});
    layers.insert(layers.end(), {{64, 48, 1}, {48, 128, 0}, {48, 128, 0, false}, {48, 3, 0}});
    return layers;
}

// The file (model/convert.py): a mark, then for each layer the weights [output][input][texel] and the biases, all as halves.
bool read_model(const std::filesystem::path &path, std::vector<Layer> &layers, std::vector<std::uint16_t> &weights) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> bytes{std::istreambuf_iterator<char>(file), {}};
    constexpr char kMark[8] = "MHFNET2";
    if (bytes.size() < 8 || std::memcmp(bytes.data(), kMark, 8) != 0) return false;
    std::vector<std::uint16_t> halves(bytes.size() / 2 - 4);
    std::memcpy(halves.data(), &bytes[8], halves.size() * 2);
    std::size_t at = 0;
    const auto turn = [](bool turned, std::uint32_t channel) { return turned ? (channel + 48) % 64 : channel; };
    const auto channels = [&](const Layer &layer) { // one value for each output; where they are now
        const auto start = static_cast<std::uint32_t>(weights.size() / 8);
        weights.resize(weights.size() + std::size_t{(layer.outputs + 7) / 8} * 8);
        return start;
    };
    for (Layer &layer : layers) {
        const std::size_t taps = static_cast<std::size_t>((2 * layer.reach + 1) * (2 * layer.reach + 1));
        const std::size_t count = std::max<std::size_t>(1, layer.inputs) * layer.outputs * taps;
        if (at + count + (layer.bias ? layer.outputs : 0) > halves.size()) return false;
        if (layer.inputs == 0) {
            layer.weights_at = channels(layer);
            std::copy_n(&halves[at], count, &weights[std::size_t{layer.weights_at} * 8]);
        } else if (layer.matrix) { // [16 outputs][texel][16 inputs], then 16 rows of inputs by 16 outputs
            layer.weights_at = static_cast<std::uint32_t>(weights.size() / 8);
            weights.resize(weights.size() + count);
            std::uint16_t *to = &weights[std::size_t{layer.weights_at} * 8];
            for (std::uint32_t o = 0; o < layer.outputs; ++o) for (std::uint32_t i = 0; i < layer.inputs; ++i) for (std::size_t t = 0; t < taps; ++t) {
                const std::uint32_t row = turn(layer.outputs_turned, o), column = turn(layer.inputs_turned, i);
                to[((row / 16 * taps + t) * (layer.inputs / 16) + column / 16) * 256 + column % 16 * 16 + row % 16] = halves[at + (std::size_t{o} * layer.inputs + i) * taps + t];
            }
        } else {
            const std::uint32_t in = (layer.inputs + 3) / 4, out = (layer.outputs + 3) / 4;
            layer.weights_at = static_cast<std::uint32_t>(weights.size() / 8);
            weights.resize(weights.size() + in * out * taps * 16);
            std::uint16_t *to = &weights[std::size_t{layer.weights_at} * 8];
            const bool texels_first = layer.reach > 1; // the order upscale.comp goes in
            for (std::uint32_t o = 0; o < layer.outputs; ++o) {
                const std::uint32_t row = turn(layer.outputs_turned, o);
                for (std::uint32_t i = 0; i < layer.inputs; ++i) {
                    const std::uint32_t column = turn(layer.inputs_turned, i); // a block's columns are the inputs
                    for (std::size_t t = 0; t < taps; ++t) {
                        const std::size_t block = std::size_t{row / 4} * in * taps + (texels_first ? t * in + column / 4 : column / 4 * taps + t);
                        to[block * 16 + (column % 4) * 4 + row % 4] = halves[at + (std::size_t{o} * layer.inputs + i) * taps + t];
                    }
                }
            }
        }
        at += count;
        layer.bias_at = channels(layer); // zeros when it has none
        for (std::uint32_t o = 0; layer.bias && o < layer.outputs; ++o) weights[std::size_t{layer.bias_at} * 8 + turn(layer.outputs_turned, o)] = halves[at + o];
        at += layer.bias ? layer.outputs : 0;
    }
    return at == halves.size();
}

// The wide filters as upscale_fft.comp multiplies by them, for each of 32x32 frequencies: [output pair][input pair], what a pair of channels is multiplied by,
// and what its mirror image is.
void add_waves(std::vector<Layer> &layers, std::vector<std::uint16_t> &weights) {
    using Complex = std::complex<float>;
    constexpr std::uint32_t kSide = 32, kAll = kSide * kSide, kChannels = 16;
    std::array<Complex, kSide> turn;
    for (std::uint32_t i = 0; i < kSide; ++i) turn[i] = std::polar(1.0f, 6.2831853f * static_cast<float>(i) / kSide);
    for (Layer &layer : layers) {
        if (layer.reach != 8) continue;
        const std::uint16_t *from = &weights[std::size_t{layer.weights_at} * 8];
        std::vector<Complex> all(std::size_t{kAll} * kChannels * kChannels); // [output][input][frequency]
        for (std::uint32_t o = 0; o < kChannels; ++o) for (std::uint32_t i = 0; i < kChannels; ++i) {
            std::array<Complex, 17 * kSide> rows{};
            for (std::uint32_t y = 0; y < 17; ++y) for (std::uint32_t x = 0; x < 17; ++x) {
                const float tap = float_of(from[((o / 4 * 289 + y * 17 + x) * 4 + i / 4) * 16 + i % 4 * 4 + o % 4]);
                for (std::uint32_t u = 0; u < kSide; ++u) rows[y * kSide + u] += tap * turn[(u * (x + kSide - 8)) % kSide];
            }
            Complex *to = &all[(std::size_t{o} * kChannels + i) * kAll];
            for (std::uint32_t v = 0; v < kSide; ++v) for (std::uint32_t y = 0; y < 17; ++y) {
                const Complex by = turn[(v * (y + kSide - 8)) % kSide];
                for (std::uint32_t u = 0; u < kSide; ++u) to[v * kSide + u] += rows[y * kSide + u] * by;
            }
        }
        layer.waves_at = static_cast<std::uint32_t>(weights.size() / 8);
        weights.resize(weights.size() + std::size_t{kAll} * 64 * 4);
        std::uint16_t *to = &weights[std::size_t{layer.waves_at} * 8];
        const Complex one{0, 1};
        for (std::uint32_t w = 0; w < kAll; ++w) for (std::uint32_t m = 0; m < 8; ++m) for (std::uint32_t k = 0; k < 8; ++k) {
            const auto pair = [&](std::uint32_t i) { return all[(std::size_t{2 * m} * kChannels + i) * kAll + w] + one * all[(std::size_t{2 * m + 1} * kChannels + i) * kAll + w]; };
            const Complex even = pair(2 * k), odd = one * pair(2 * k + 1), a = (even - odd) * 0.5f, b = (even + odd) * 0.5f;
            for (const float part : {a.real(), a.imag(), b.real(), b.imag()}) *to++ = half_of(part);
        }
    }
}

// The filters of 3x3 as upscale.comp's fours() multiplies by them: [output][input][16][4x4 block].
void add_fours(std::vector<Layer> &layers, std::vector<std::uint16_t> &weights) {
    constexpr float kTurn[4][3]{{1, 0, 0}, {0.5f, 0.5f, 0.5f}, {0.5f, -0.5f, 0.5f}, {0, 0, 1}};
    for (Layer &layer : layers) {
        if (layer.reach != 1 || layer.inputs < 16) continue;
        const std::size_t blocks = std::size_t{(layer.inputs + 3) / 4} * ((layer.outputs + 3) / 4), start = weights.size();
        layer.fours_at = static_cast<std::uint32_t>(start / 8);
        weights.resize(start + blocks * 16 * 16);
        const std::uint16_t *from = &weights[std::size_t{layer.weights_at} * 8];
        std::uint16_t *to = &weights[start];
        for (std::size_t block = 0; block < blocks; ++block, from += 9 * 16, to += 16 * 16) for (std::size_t n = 0; n < 16; ++n) {
            float half[4][3]{};
            for (int y = 0; y < 4; ++y) for (int x = 0; x < 3; ++x) for (int k = 0; k < 3; ++k) half[y][x] += kTurn[y][k] * float_of(from[(k * 3 + x) * 16 + static_cast<int>(n)]);
            for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) {
                float sum = 0;
                for (int k = 0; k < 3; ++k) sum += half[y][k] * kTurn[x][k];
                to[static_cast<std::size_t>(y * 4 + x) * 16 + n] = half_of(sum);
            }
        }
    }
}

#define MHF_NET_INSTANCE(X)                                                                                                                 \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceProperties2) X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkDestroyInstance)
#define MHF_NET_DEVICE(X)                                                                                                                   \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)  \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandPool) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch)      \
    X(vkCmdPipelineBarrier) X(vkCmdWriteTimestamp) X(vkCmdResetQueryPool) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkGetQueryPoolResults) X(vkCmdFillBuffer) X(vkCmdCopyBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences) X(vkQueueSubmit)

class Net final : public UpscaleNet {
public:
    ~Net() override {
        if (device_ != VK_NULL_HANDLE) {
            f.vkDeviceWaitIdle(device_);
            for (const auto &[step, pipeline] : pipelines_) f.vkDestroyPipeline(device_, pipeline, nullptr);
            for (Buffer *b : {&weights_, &features_, &sums_, &shared_}) {
                f.vkDestroyBuffer(device_, b->buffer, nullptr);
                f.vkFreeMemory(device_, b->memory, nullptr);
            }
            f.vkDestroyFence(device_, fence_, nullptr);
            f.vkDestroyQueryPool(device_, times_, nullptr);
            f.vkDestroyCommandPool(device_, commands_, nullptr);
            f.vkDestroyDescriptorPool(device_, sets_, nullptr);
            f.vkDestroyPipelineLayout(device_, layout_, nullptr);
            f.vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
            f.vkDestroyDevice(device_, nullptr);
        }
        if (instance_ != VK_NULL_HANDLE) f.vkDestroyInstance(instance_, nullptr);
    }

    bool start(PFN_vkGetInstanceProcAddr gipa, const std::filesystem::path &model, std::string &error) {
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "textures", 1, nullptr, 0, VK_API_VERSION_1_3};
        VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, nullptr};
        if (create == nullptr || create(&info, nullptr, &instance_) != VK_SUCCESS) return error = "no Vulkan instance", false;
#define X(name) f.name = reinterpret_cast<PFN_##name>(gipa(instance_, #name));
        MHF_NET_INSTANCE(X)
#undef X
        std::uint32_t count = 1;
        VkPhysicalDevice gpu{};
        if (const VkResult r = f.vkEnumeratePhysicalDevices(instance_, &count, &gpu); (r != VK_SUCCESS && r != VK_INCOMPLETE) || count == 0) return error = "no graphics processor", false;
        VkPhysicalDeviceProperties properties;
        f.vkGetPhysicalDeviceProperties(gpu, &properties);
        name_ = properties.deviceName;
        VkPhysicalDeviceVulkan12Features has12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, nullptr};
        VkPhysicalDeviceVulkan11Features has11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &has12};
        VkPhysicalDeviceFeatures2 has{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &has11, {}};
        f.vkGetPhysicalDeviceFeatures2(gpu, &has);
        if (has11.storageBuffer16BitAccess == VK_FALSE || has12.shaderFloat16 == VK_FALSE) return error = "no half floats on " + name_, false;
        VkPhysicalDeviceSubgroupProperties sub{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, nullptr};
        VkPhysicalDeviceProperties2 more{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sub, {}};
        f.vkGetPhysicalDeviceProperties2(gpu, &more);
        subgroup_ = sub.subgroupSize;
        const char *asked = std::getenv("MHF_SHARP_WAY"); // plain or matrix, for tests
        const auto is = [&](const char *way) { return asked != nullptr && std::strcmp(asked, way) == 0; };
        if (asked == nullptr ? properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU : is("matrix")) matrix_ = matrix_units(gpu, properties.apiVersion);
        if (matrix_ != 0) way_ = kMatrixWay;
        if (const char *lab = std::getenv("MHF_SHARP_LAB"); lab != nullptr) { // for tests: together, outs, outs, outs, segment, waves, fours
            unsigned v[7]{0, 1, 1, 1, 16, 0, 0};
            std::sscanf(lab, "%u,%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]);
            way_.waves = v[5] != 0 && matrix_ == 0;
            way_.fours = v[6] != 0 && matrix_ == 0;
            way_.together = v[0] != 0;
            for (int i = 0; i < 3; ++i) way_.outs[i] = v[i + 1];
            way_.segment = v[4];
        }
        layers_ = network();
        for (Layer &l : layers_) l.matrix = matrix_ != 0 && l.inputs >= 16 && l.outputs >= 16;
        std::vector<std::uint16_t> weights;
        if (!read_model(model, layers_, weights)) return error = "the model is missing or not the one expected", false;
        if (way_.waves) add_waves(layers_, weights);
        if (way_.fours) add_fours(layers_, weights);
        std::uint32_t families = 0;
        f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &families, nullptr);
        std::vector<VkQueueFamilyProperties> family(families);
        f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &families, family.data());
        const auto found = std::find_if(family.begin(), family.end(), [](const auto &q) { return (q.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0; });
        if (found == family.end()) return error = "no compute queue", false;
        const auto index = static_cast<std::uint32_t>(found - family.begin());
        const float priority = 0.0f;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, index, 1, &priority};
        VkPhysicalDeviceVulkan12Features want12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, nullptr};
        want12.shaderFloat16 = VK_TRUE;
        VkPhysicalDeviceVulkan11Features want11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &want12};
        want11.storageBuffer16BitAccess = VK_TRUE;
        VkPhysicalDeviceCooperativeMatrixFeaturesKHR units{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR, &want11, VK_TRUE, VK_FALSE};
        VkPhysicalDeviceVulkan13Features want13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &units}; // a group's size as a constant: 1.3 always has it
        want13.maintenance4 = VK_TRUE;
        const char *extension = VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME;
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want11, 0, 1, &queue, 0, nullptr, 0, nullptr, nullptr};
        if (matrix_ != 0) device.pNext = &want13, device.enabledExtensionCount = 1, device.ppEnabledExtensionNames = &extension;
        want12.vulkanMemoryModel = has12.vulkanMemoryModel;
        if (f.vkCreateDevice(gpu, &device, nullptr, &device_) != VK_SUCCESS) return error = "no Vulkan device", false;
#define X(name) f.name = reinterpret_cast<PFN_##name>(f.vkGetDeviceProcAddr(device_, #name));
        MHF_NET_DEVICE(X)
#undef X
        f.vkGetDeviceQueue(device_, index, 0, &queue_);
        f.vkGetPhysicalDeviceMemoryProperties(gpu, &memory_);

        if (std::getenv("MHF_SHARP_STEPS") != nullptr && family[index].timestampValidBits == 64) { // for tests: what each kind of step takes
            const VkQueryPoolCreateInfo times{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, kTimes, 0};
            f.vkCreateQueryPool(device_, &times, nullptr, &times_);
            tick_ = properties.limits.timestampPeriod;
        }
        const VkDescriptorSetLayoutBinding bindings[]{{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                      {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                      {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 3, bindings};
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
        const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &size};
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        const VkCommandPoolCreateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, index};
        const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        bool ok = f.vkCreateDescriptorSetLayout(device_, &set_info, nullptr, &set_layout_) == VK_SUCCESS &&
                  f.vkCreateDescriptorPool(device_, &pool_info, nullptr, &sets_) == VK_SUCCESS && f.vkCreateCommandPool(device_, &command_info, nullptr, &commands_) == VK_SUCCESS &&
                  f.vkCreateFence(device_, &fence_info, nullptr, &fence_) == VK_SUCCESS;
        const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set_layout_, 1, &range};
        const VkDescriptorSetAllocateInfo set_alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, sets_, 1, &set_layout_};
        const VkCommandBufferAllocateInfo command_alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, commands_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        ok = ok && f.vkCreatePipelineLayout(device_, &layout_info, nullptr, &layout_) == VK_SUCCESS && f.vkAllocateDescriptorSets(device_, &set_alloc, &set_) == VK_SUCCESS &&
             f.vkAllocateCommandBuffers(device_, &command_alloc, &command_) == VK_SUCCESS;
        const VkShaderModuleCreateInfo code{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof kCode, kCode};
        VkShaderModule shader{};
        ok = ok && f.vkCreateShaderModule(device_, &code, nullptr, &shader) == VK_SUCCESS;
        for (const Step &step : kSteps) {
            if (!ok) break;
            const std::uint32_t values[]{step.step, step.inputs, static_cast<std::uint32_t>(step.reach), way_.edge, way_.pack, way_.together ? 1u : 0u, outs(step), way_.segment};
            const VkSpecializationMapEntry entries[]{{0, 0, 4}, {1, 4, 4}, {2, 8, 4}, {3, 12, 4}, {4, 16, 4}, {6, 20, 4}, {7, 24, 4}, {8, 28, 4}};
            const VkSpecializationInfo special{8, entries, sizeof values, values};
            VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0, {}, layout_, VK_NULL_HANDLE, 0};
            pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", &special};
            VkPipeline made{};
            ok = f.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &made) == VK_SUCCESS;
            pipelines_[step] = made;
        }
        if (ok) f.vkDestroyShaderModule(device_, shader, nullptr);
        if (ok && way_.waves) {
            const VkShaderModuleCreateInfo code2{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof kWaveCode, kWaveCode};
            ok = f.vkCreateShaderModule(device_, &code2, nullptr, &shader) == VK_SUCCESS;
            for (const std::uint32_t step : {kThere, kMultiply, kBack}) {
                if (!ok) break;
                const std::uint32_t values[]{step, way_.edge};
                const VkSpecializationMapEntry entries[]{{0, 0, 4}, {3, 4, 4}};
                const VkSpecializationInfo special{2, entries, sizeof values, values};
                VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0, {}, layout_, VK_NULL_HANDLE, 0};
                pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", &special};
                VkPipeline made{};
                ok = f.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &made) == VK_SUCCESS;
                pipelines_[{step, 0, 0}] = made;
            }
            f.vkDestroyShaderModule(device_, shader, nullptr);
        }
        if (ok && matrix_ != 0) {
            const VkShaderModuleCreateInfo code2{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof kMatrixCode, kMatrixCode};
            ok = f.vkCreateShaderModule(device_, &code2, nullptr, &shader) == VK_SUCCESS;
            for (const Layer &l : layers_) {
                const Step step = matrix_step(l);
                if (!ok || !l.matrix || pipelines_.contains(step)) continue;
                const std::uint32_t values[]{l.inputs, static_cast<std::uint32_t>(l.reach), way_.edge, matrix_, rows_of(l), subgroup_, step.step >> 8};
                const VkSpecializationMapEntry entries[]{{1, 0, 4}, {2, 4, 4}, {3, 8, 4}, {5, 12, 4}, {6, 16, 4}, {7, 20, 4}, {8, 24, 4}};
                const VkSpecializationInfo special{7, entries, sizeof values, values};
                VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0, {}, layout_, VK_NULL_HANDLE, 0};
                pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", &special};
                VkPipeline made{};
                ok = f.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &made) == VK_SUCCESS;
                pipelines_[step] = made;
            }
            f.vkDestroyShaderModule(device_, shader, nullptr);
        }
        if (!ok) return error = "the network's shaders cannot be made", false;

        const VkDeviceSize weight_bytes = weights.size() * 2;
        // Room for the pictures with their edges; the matrix units' are wider. No more than a shader may see at once.
        const VkDeviceSize each = VkDeviceSize{kFeatureSlices + (way_.waves ? kFrequencies : 0)} * 8;
        room_ = static_cast<std::uint32_t>(std::min<VkDeviceSize>(way_.edge > 1 ? kMaxTexels * 3 / 2 : kMaxTexels, properties.limits.maxStorageBufferRange / each));
        shared_bytes_ = std::max<VkDeviceSize>(weight_bytes, VkDeviceSize{kMaxTexels} * 16 * 8);
        if (!make(weights_, weight_bytes, false) || !make(features_, each * room_, false) || !make(sums_, VkDeviceSize{kMaxTexels} * 4 * 8, false) || !make(shared_, shared_bytes_, true))
            return error = "not enough memory for the network", false;
        const VkDescriptorBufferInfo infos[]{{features_.buffer, 0, VK_WHOLE_SIZE}, {weights_.buffer, 0, VK_WHOLE_SIZE}, {sums_.buffer, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet writes[3]{};
        for (std::uint32_t i = 0; i < 3; ++i) writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set_, i, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr};
        f.vkUpdateDescriptorSets(device_, 3, writes, 0, nullptr);
        std::memcpy(shared_.mapped, weights.data(), weight_bytes);
        begin();
        const VkBufferCopy copy{0, 0, weight_bytes};
        f.vkCmdCopyBuffer(command_, shared_.buffer, weights_.buffer, 1, &copy);
        return submit(error);
    }

    bool run(std::span<const std::uint8_t> rgb, std::uint32_t width, std::uint32_t height, std::uint32_t pictures, std::vector<std::uint8_t> &out, std::string &error) override {
        const std::uint64_t plane = std::uint64_t{width + 2 * way_.edge} * (height + 2 * way_.edge) * pictures;
        const std::size_t bytes = std::size_t{width} * height * 3;
        if (broken_ || width == 0 || height == 0 || pictures == 0 || rgb.size() != bytes * pictures || plane / pictures > room_) return error = "not a size for the network", false;
        if (plane > room_) { // small pictures, whose edges are most of them: in two parts
            std::vector<std::uint8_t> rest;
            const std::uint32_t half = pictures / 2;
            if (!run(rgb.first(bytes * half), width, height, half, out, error) || !run(rgb.subspan(bytes * half), width, height, pictures - half, rest, error)) return false;
            out.insert(out.end(), rest.begin(), rest.end());
            return true;
        }
        const auto one = static_cast<std::uint32_t>(plane), E = way_.edge, four = 16 * width * height * pictures;
        // Where the features lie: the picture, what goes from block to block, the insides of one, and the result.
        const std::uint32_t input = 0, through = one, wider = through + kWide * one, mixed = wider + kWider * one, result = mixed + (kWide + kPart) * one;
        auto *halves = static_cast<std::uint16_t *>(shared_.mapped);
        std::memset(halves, 0, std::size_t{one} * 8);
        std::array<std::uint16_t, 256> value;
        for (std::uint32_t i = 0; i < 256; ++i) value[i] = half_of(static_cast<float>(i) / 255.0f);
        for (std::uint32_t n = 0; n < pictures; ++n) {
            for (std::uint32_t y = 0; y < height; ++y) {
                for (std::uint32_t x = 0; x < width; ++x) {
                    const std::uint8_t *from = &rgb[((std::size_t{n} * height + y) * width + x) * 3];
                    std::uint16_t *to = &halves[((std::size_t{n} * (height + 2 * E) + y + E) * (width + 2 * E) + x + E) * 4];
                    for (int c = 0; c < 3; ++c) to[c] = value[from[c]];
                }
            }
        }
        begin();
        if (cleared_[0] != width || cleared_[1] != height || cleared_[2] != pictures) { // the empty edges lie elsewhere now
            f.vkCmdFillBuffer(command_, features_.buffer, 0, VK_WHOLE_SIZE, 0); // nothing below ever writes to an edge
            cleared_ = {width, height, pictures};
            barrier();
        }
        const VkBufferCopy up{0, VkDeviceSize{input} * 8, VkDeviceSize{one} * 8};
        f.vkCmdCopyBuffer(command_, shared_.buffer, features_.buffer, 1, &up);
        std::size_t layer = 0;
        bool good = true;
        // Squares of 16x16 for the frequencies, in a place of their own (nothing else may write to an edge). Not for tiny pictures.
        const std::uint32_t squares = (width + 15) / 16 * ((height + 15) / 16) * pictures;
        const bool waves = way_.waves && std::uint64_t{squares} * 4096 <= std::uint64_t{kFrequencies} * one;
        const auto next = [&](std::uint32_t from, std::uint32_t to, After after = nothing, std::uint32_t also = 0) {
            const Layer &l = layers_[layer++];
            const Push p{{width, height}, pictures, after, from, to, also, l.weights_at, l.bias_at, 0};
            if (waves && l.reach == 8) {
                Push q = p;
                q.also_at = result + 16 * one, q.weights_at = l.waves_at;
                for (const std::uint32_t step : {kThere, kMultiply, kBack}) {
                    barrier();
                    bind({step, 0, 0}, q);
                    if (step == kMultiply) f.vkCmdDispatch(command_, (squares + 31) / 32, 1024, 1);
                    else f.vkCmdDispatch(command_, kPart, std::min(squares, 32768u), (squares + 32767) / 32768);
                }
            } else if (l.matrix) {
                barrier();
                bind(matrix_step(l), p);
                f.vkCmdDispatch(command_, (width + matrix_ - 1) / matrix_, (height + rows_of(l) - 1) / rows_of(l) * pictures, l.outputs / matrix_ / (matrix_step(l).step >> 8));
            } else if (l.fours_at != 0) {
                Push q = p;
                q.weights_at = l.fours_at;
                const Step step{kFours, l.inputs / 4, 1};
                barrier();
                bind(step, q);
                go((width + 1) / 2, (height + 1) / 2 * pictures, l.outputs / 4 / outs(step));
            } else dispatch({kConvolve, (l.inputs + 3) / 4, l.reach}, (l.outputs + 3) / 4, p);
            if (rest_ && good) {
                good = submit(error);
                begin();
            }
        };
        next(input, through);
        std::uint32_t pending = 0;
        for (std::uint32_t block = 0; block < kBlocks; ++block) {
            next(through, wider, mish);
            next(wider, mixed);
            next(mixed, mixed + kWide * one); // the first 16 channels; from here on they are the last
            next(mixed + kPart * one, wider, let_through, mixed + kPart * one);
            next(wider, mixed);
            const Layer &l = layers_[layer++];
            const std::uint32_t segments = (width + way_.segment - 1) / way_.segment;
            const Push p{{width, height}, pictures, 0, mixed, through, 0, l.weights_at, l.bias_at, (segments + 1) * height * pictures * 4};
            barrier();
            bind({kSegments, 1, 0}, p);
            f.vkCmdDispatch(command_, (segments + 7) / 8, height * pictures, 1);
            barrier();
            bind({kLines, 1, 0}, p);
            f.vkCmdDispatch(command_, (height * pictures + 7) / 8, 1, 1);
            barrier();
            bind({kTotals, 1, 0}, p);
            f.vkCmdDispatch(command_, (pictures + 7) / 8, 1, 1);
            dispatch({kNormalize, 1, 0}, kWide, p); // and the block's input added
            if (!good) return false;
            if (++pending < at_once_ && !rest_) continue;
            if (!submit(error)) return false; // short pieces: the screen draws in between
            const auto each = took_ / pending;
            at_once_ = each.count() <= 0 ? 1 : static_cast<std::uint32_t>(std::clamp<std::int64_t>(std::chrono::nanoseconds(kPiece) / each, 1, kBlocks));
            pending = 0;
            begin();
        }
        next(through, mixed, add_picture, input);
        next(mixed, wider);
        next(mixed, wider, let_through, wider);
        const Layer &l = layers_[layer];
        dispatch({kEnlarge, kLast, 0}, 1, {{4 * width, 4 * height}, pictures, 0, mixed, result, wider, l.weights_at, l.bias_at, 0});
        barrier();
        const VkBufferCopy down{VkDeviceSize{result} * 8, 0, VkDeviceSize{four} * 4};
        f.vkCmdCopyBuffer(command_, features_.buffer, shared_.buffer, 1, &down);
        if (!good || !submit(error)) return false;
        if (times_ != VK_NULL_HANDLE) {
            timed_texels_ += double{1} * width * height * pictures;
            if (timed_texels_ > 600'000) {
                for (const auto &[step, ns] : spent_) std::fprintf(stderr, "[net] step %u inputs %u reach %d: %.1f ns a texel\n", step.step, step.inputs, step.reach, ns / timed_texels_);
                spent_.clear();
                timed_texels_ = 0;
            }
        }
        const std::uint32_t w = 4 * width, h = 4 * height;
        out.resize(std::size_t{w} * h * pictures * 3);
        for (std::uint32_t n = 0; n < pictures; ++n) {
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::uint8_t *from = static_cast<const std::uint8_t *>(shared_.mapped) + (std::size_t{n} * h + y) * w * 4;
                std::uint8_t *to = &out[(std::size_t{n} * h + y) * w * 3];
                for (std::uint32_t x = 0; x < w; ++x) {
                    for (int c = 0; c < 3; ++c) to[x * 3 + c] = from[x * 4 + c];
                }
            }
        }
        return true;
    }
    std::uint32_t max_texels() const override { return std::min(kMaxTexels, room_) / (rest_ ? 2 : 1); } // the edges of one texel count too
    void pace(std::function<float()> rest) override { rest_ = std::move(rest); }
    std::uint32_t longest() override { return std::exchange(longest_, 0); }
    std::string device() const override { return name_; }

private:
    // For each input texel: the picture, what goes through, the insides of a block, and the 16 texels of the result, whose edges are thinner in proportion.
    static constexpr std::uint32_t kFeatureSlices = 1 + kWide + kWider + kWide + kPart + 16;
    static constexpr std::uint32_t kFrequencies = 20; // more, for the wide filter by way of them: 16, and what the squares are larger than the pictures
    struct Buffer {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        void *mapped{};
    };

    bool make(Buffer &b, VkDeviceSize size, bool shared) {
        const VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
        if (f.vkCreateBuffer(device_, &info, nullptr, &b.buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements needs;
        f.vkGetBufferMemoryRequirements(device_, b.buffer, &needs);
        constexpr VkMemoryPropertyFlags kCoherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        // The results are read by the processor: from cached memory if there is any.
        for (const VkMemoryPropertyFlags wanted : shared ? std::vector<VkMemoryPropertyFlags>{kCoherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, kCoherent}
                                                         : std::vector<VkMemoryPropertyFlags>{VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0}) {
            for (std::uint32_t i = 0; i < memory_.memoryTypeCount; ++i) {
                if ((needs.memoryTypeBits >> i & 1u) == 0 || (memory_.memoryTypes[i].propertyFlags & wanted) != wanted) continue;
                const VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, needs.size, i};
                if (f.vkAllocateMemory(device_, &alloc, nullptr, &b.memory) != VK_SUCCESS) continue;
                return f.vkBindBufferMemory(device_, b.buffer, b.memory, 0) == VK_SUCCESS &&
                       (!shared || f.vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped) == VK_SUCCESS);
            }
        }
        return false;
    }
    void begin() {
        f.vkResetCommandPool(device_, commands_, 0);
        const VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        f.vkBeginCommandBuffer(command_, &info);
        f.vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
        timed_.clear();
        if (times_ != VK_NULL_HANDLE) f.vkCmdResetQueryPool(command_, times_, 0, kTimes);
    }
    void note_times() {
        if (times_ == VK_NULL_HANDLE || timed_.size() < 2) return;
        std::vector<std::uint64_t> at(timed_.size());
        f.vkGetQueryPoolResults(device_, times_, 0, static_cast<std::uint32_t>(at.size()), at.size() * 8, at.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        for (std::size_t i = 0; i + 1 < at.size(); ++i) spent_[timed_[i]] += static_cast<double>(at[i + 1] - at[i]) * tick_;
    }
    bool submit(std::string &error) {
        const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT};
        f.vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &command_;
        const auto since = std::chrono::steady_clock::now();
        mark({99, 0, 0}); // the end of the last one
        broken_ = f.vkEndCommandBuffer(command_) != VK_SUCCESS || f.vkQueueSubmit(queue_, 1, &info, fence_) != VK_SUCCESS ||
                  f.vkWaitForFences(device_, 1, &fence_, VK_TRUE, 60'000'000'000ull) != VK_SUCCESS || f.vkResetFences(device_, 1, &fence_) != VK_SUCCESS;
        if (broken_) error = "the graphics processor did not finish";
        const auto took = std::chrono::steady_clock::now() - since;
        took_ = took;
        if (!broken_) note_times();
        // with the game's own work in front of it: then it rests longer
        longest_ = std::max(longest_, static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(took).count()));
        if (rest_ && !broken_) std::this_thread::sleep_for(std::chrono::duration_cast<std::chrono::microseconds>(took * rest_()));
        return !broken_;
    }
    const Bites &bites() const { return matrix_ == 16 ? kBites16 : kBites8; }
    std::uint32_t rows_of(const Layer &l) const { return l.reach > 1 ? bites().rows_wide : bites().rows; }
    Step matrix_step(const Layer &l) const { return {kMatrix | (l.outputs % (16 * bites().groups) == 0 ? bites().groups : 1) << 8, l.inputs, l.reach}; } // the groups above the step's number
    // The size of the matrices that the graphics processor multiplies in halves: 16, 8, or 0 for none.
    std::uint32_t matrix_units(VkPhysicalDevice gpu, std::uint32_t version) {
        if (version < VK_API_VERSION_1_3 || f.vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR == nullptr) return 0;
        std::uint32_t n = 0, most = 0;
        f.vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> extensions(n);
        f.vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, extensions.data());
        if (std::none_of(extensions.begin(), extensions.end(), [](const auto &e) { return std::strcmp(e.extensionName, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME) == 0; })) return 0;
        f.vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR(gpu, &n, nullptr);
        std::vector<VkCooperativeMatrixPropertiesKHR> kinds(n, {VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR});
        f.vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR(gpu, &n, kinds.data());
        for (const auto &k : kinds) {
            const bool halves = k.AType == VK_COMPONENT_TYPE_FLOAT16_KHR && k.BType == k.AType && k.CType == k.AType && k.ResultType == k.AType && k.scope == VK_SCOPE_SUBGROUP_KHR;
            if (halves && k.MSize == k.NSize && k.NSize == k.KSize && (k.MSize == 8 || k.MSize == 16)) most = std::max(most, k.MSize);
        }
        return most;
    }
    void barrier() {
        const VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                                  VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
        constexpr VkPipelineStageFlags kBoth = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        f.vkCmdPipelineBarrier(command_, kBoth, kBoth, 0, 1, &all, 0, nullptr, 0, nullptr);
    }
    void mark(const Step &step) { // after a barrier: what comes before is done
        if (times_ == VK_NULL_HANDLE || timed_.size() >= kTimes) return;
        f.vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, times_, static_cast<std::uint32_t>(timed_.size()));
        timed_.push_back(step);
    }
    void bind(const Step &step, const Push &p) {
        mark(step);
        f.vkCmdBindPipeline(command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_.at(step));
        f.vkCmdPushConstants(command_, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    }
    void dispatch(const Step &step, std::uint32_t slices, const Push &p) {
        barrier();
        bind(step, p);
        go(p.size[0], p.size[1] * p.pictures, slices / outs(step));
    }
    void go(std::uint32_t across, std::uint32_t down, std::uint32_t turns) {
        const std::uint32_t wide = (across + 7) / 8, high = (down + 3) / 4;
        if (way_.together) f.vkCmdDispatch(command_, turns, wide, high);
        else f.vkCmdDispatch(command_, wide, high, turns);
    }
    std::uint32_t outs(const Step &step) const { return step.step != kConvolve && step.step != kFours ? 1 : way_.outs[step.reach > 1 ? 2 : step.reach]; }

    struct Functions {
#define X(name) PFN_##name name{};
        MHF_NET_INSTANCE(X) MHF_NET_DEVICE(X)
#undef X
    } f;
    std::vector<Layer> layers_;
    std::string name_;
    VkInstance instance_{};
    VkDevice device_{};
    VkQueue queue_{};
    VkPhysicalDeviceMemoryProperties memory_{};
    VkDescriptorSetLayout set_layout_{};
    VkDescriptorPool sets_{};
    VkDescriptorSet set_{};
    VkPipelineLayout layout_{};
    VkCommandPool commands_{};
    VkCommandBuffer command_{};
    VkFence fence_{};
    std::map<Step, VkPipeline> pipelines_;
    Buffer weights_, features_, sums_, shared_;
    VkDeviceSize shared_bytes_{};
    std::array<std::uint32_t, 3> cleared_{};
    bool broken_{};
    static constexpr std::uint32_t kTimes = 1024;
    VkQueryPool times_{};
    std::vector<Step> timed_;
    std::map<Step, double> spent_;
    double tick_{}, timed_texels_{};
    std::uint32_t at_once_{1}; // blocks
    std::chrono::nanoseconds took_{};
    std::uint32_t matrix_{}, subgroup_{}; // the matrices' size, 0 without
    std::uint32_t room_{};                // for texels, with their edges
    Way way_;
    std::function<float()> rest_;
    std::uint32_t longest_{};
};

} // namespace

std::unique_ptr<UpscaleNet> UpscaleNet::open(PFN_vkGetInstanceProcAddr gipa, const std::filesystem::path &model, std::string &error) {
    auto net = std::make_unique<Net>();
    if (!net->start(gipa, model, error)) return nullptr;
    return net;
}

} // namespace mhf::ps5
