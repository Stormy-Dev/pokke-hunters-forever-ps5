// SPDX-License-Identifier: GPL-3.0-or-later
#include "upscale_net.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>

namespace mhf::ps5 {

namespace {

constexpr std::uint32_t kCode[] = {
#include "upscale_spv.inc"
};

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
constexpr std::uint32_t kConvolve = 0, kRows = 1, kTotals = 2, kNormalize = 3, kEnlarge = 4;
constexpr Step kSteps[]{{kConvolve, 1, 1}, {kConvolve, kWide, 1}, {kConvolve, kWider, 1}, {kConvolve, kPart, 8}, {kConvolve, kWide, 0}, {kConvolve, kLast, 0},
                        {kRows, 1, 0}, {kTotals, 1, 0}, {kNormalize, 1, 0}, {kEnlarge, kLast, 0}};

// A layer as the model's file has it, in the network's order. No inputs: one weight and one bias for each channel (the normalizations).
struct Layer {
    std::uint32_t inputs, outputs; // channels
    std::int32_t reach{};
    bool bias{true};
    // The wide filter's output lies after the channels it leaves alone, so that nothing is copied: its 16 channels are the last here, not the first.
    bool inputs_turned{}, outputs_turned{};
    std::uint32_t weights_at{}, bias_at{}; // in the weight buffer, by 16 bytes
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
    const float sign = (half & 0x8000u) != 0 ? -1.0f : 1.0f;
    const int exponent = half >> 10 & 31, mantissa = half & 1023;
    if (exponent == 0) return sign * static_cast<float>(mantissa) / 16777216.0f;
    const std::uint32_t bits = static_cast<std::uint32_t>(exponent + 112) << 23 | static_cast<std::uint32_t>(mantissa) << 13;
    float value;
    std::memcpy(&value, &bits, 4);
    return sign * value;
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

#define MHF_NET_INSTANCE(X)                                                                                                                 \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceFeatures2) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkDestroyInstance)
#define MHF_NET_DEVICE(X)                                                                                                                   \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)  \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandPool) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch)      \
    X(vkCmdPipelineBarrier) X(vkCmdFillBuffer) X(vkCmdCopyBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences) X(vkQueueSubmit)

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
            f.vkDestroyCommandPool(device_, commands_, nullptr);
            f.vkDestroyDescriptorPool(device_, sets_, nullptr);
            f.vkDestroyPipelineLayout(device_, layout_, nullptr);
            f.vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
            f.vkDestroyDevice(device_, nullptr);
        }
        if (instance_ != VK_NULL_HANDLE) f.vkDestroyInstance(instance_, nullptr);
    }

    bool start(PFN_vkGetInstanceProcAddr gipa, const std::filesystem::path &model, std::string &error) {
        layers_ = network();
        std::vector<std::uint16_t> weights;
        if (!read_model(model, layers_, weights)) return error = "the model is missing or not the one expected", false;
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "textures", 1, nullptr, 0, VK_API_VERSION_1_2};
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
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want11, 0, 1, &queue, 0, nullptr, 0, nullptr, nullptr};
        if (f.vkCreateDevice(gpu, &device, nullptr, &device_) != VK_SUCCESS) return error = "no Vulkan device", false;
#define X(name) f.name = reinterpret_cast<PFN_##name>(f.vkGetDeviceProcAddr(device_, #name));
        MHF_NET_DEVICE(X)
#undef X
        f.vkGetDeviceQueue(device_, index, 0, &queue_);
        f.vkGetPhysicalDeviceMemoryProperties(gpu, &memory_);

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
            const VkSpecializationMapEntry entries[]{{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
            const VkSpecializationInfo special{3, entries, sizeof step, &step};
            VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0, {}, layout_, VK_NULL_HANDLE, 0};
            pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", &special};
            VkPipeline made{};
            ok = f.vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &made) == VK_SUCCESS;
            pipelines_[step] = made;
        }
        if (ok) f.vkDestroyShaderModule(device_, shader, nullptr);
        if (!ok) return error = "the network's shaders cannot be made", false;

        const VkDeviceSize weight_bytes = weights.size() * 2;
        shared_bytes_ = std::max<VkDeviceSize>(weight_bytes, VkDeviceSize{kMaxTexels} * 16 * 8);
        if (!make(weights_, weight_bytes, false) || !make(features_, VkDeviceSize{kFeatureSlices} * kMaxTexels * 8, false) || !make(sums_, VkDeviceSize{kMaxTexels} * 2 * 8, false) || !make(shared_, shared_bytes_, true))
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
        const std::uint64_t plane = std::uint64_t{width + 2} * (height + 2) * pictures;
        if (broken_ || width == 0 || height == 0 || pictures == 0 || plane > kMaxTexels || rgb.size() != std::size_t{width} * height * pictures * 3) return error = "not a size for the network", false;
        const auto one = static_cast<std::uint32_t>(plane), four = (4 * width + 2) * (4 * height + 2) * pictures;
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
                    std::uint16_t *to = &halves[((std::size_t{n} * (height + 2) + y + 1) * (width + 2) + x + 1) * 4];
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
        const auto next = [&](std::uint32_t from, std::uint32_t to, After after = nothing, std::uint32_t also = 0) {
            const Layer &l = layers_[layer++];
            dispatch({kConvolve, (l.inputs + 3) / 4, l.reach}, (l.outputs + 3) / 4, {{width, height}, pictures, after, from, to, also, l.weights_at, l.bias_at, 0});
        };
        next(input, through);
        for (std::uint32_t block = 0; block < kBlocks; ++block) {
            next(through, wider, mish);
            next(wider, mixed);
            next(mixed, mixed + kWide * one); // the first 16 channels; from here on they are the last
            next(mixed + kPart * one, wider, let_through, mixed + kPart * one);
            next(wider, mixed);
            const Layer &l = layers_[layer++];
            const Push p{{width, height}, pictures, 0, mixed, through, 0, l.weights_at, l.bias_at, height * pictures * 4};
            barrier();
            bind({kRows, 1, 0}, p);
            f.vkCmdDispatch(command_, (height * pictures + 7) / 8, 1, 1);
            barrier();
            bind({kTotals, 1, 0}, p);
            f.vkCmdDispatch(command_, (pictures + 7) / 8, 1, 1);
            dispatch({kNormalize, 1, 0}, kWide, p); // and the block's input added
            if (!submit(error)) return false; // short pieces: the screen draws in between
            begin();
        }
        next(through, mixed, add_picture, input);
        next(mixed, wider);
        next(mixed, wider, let_through, wider);
        const Layer &l = layers_[layer];
        dispatch({kEnlarge, kLast, 0}, 1, {{4 * width, 4 * height}, pictures, 0, mixed, result, wider, l.weights_at, l.bias_at, 0});
        barrier();
        const VkBufferCopy down{VkDeviceSize{result} * 8, 0, VkDeviceSize{four} * 8};
        f.vkCmdCopyBuffer(command_, features_.buffer, shared_.buffer, 1, &down);
        if (!submit(error)) return false;
        const std::uint32_t w = 4 * width, h = 4 * height;
        out.resize(std::size_t{w} * h * pictures * 3);
        for (std::uint32_t n = 0; n < pictures; ++n) {
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::uint16_t *from = &halves[((std::size_t{n} * (h + 2) + y + 1) * (w + 2) + 1) * 4];
                std::uint8_t *to = &out[(std::size_t{n} * h + y) * w * 3];
                for (std::uint32_t x = 0; x < w; ++x) {
                    for (int c = 0; c < 3; ++c) to[x * 3 + c] = static_cast<std::uint8_t>(std::clamp(float_of(from[x * 4 + c]), 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
        }
        return true;
    }
    std::uint32_t max_texels() const override { return kMaxTexels; } // the edges of one texel count too
    std::string device() const override { return name_; }

private:
    // For each input texel: the picture, what goes through, the insides of a block, and the 16 texels of the result, whose edges are thinner in proportion.
    static constexpr std::uint32_t kFeatureSlices = 1 + kWide + kWider + kWide + kPart + 16;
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
    }
    bool submit(std::string &error) {
        const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT};
        f.vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &command_;
        broken_ = f.vkEndCommandBuffer(command_) != VK_SUCCESS || f.vkQueueSubmit(queue_, 1, &info, fence_) != VK_SUCCESS ||
                  f.vkWaitForFences(device_, 1, &fence_, VK_TRUE, 60'000'000'000ull) != VK_SUCCESS || f.vkResetFences(device_, 1, &fence_) != VK_SUCCESS;
        if (broken_) error = "the graphics processor did not finish";
        return !broken_;
    }
    void barrier() {
        const VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                                  VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
        constexpr VkPipelineStageFlags kBoth = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        f.vkCmdPipelineBarrier(command_, kBoth, kBoth, 0, 1, &all, 0, nullptr, 0, nullptr);
    }
    void bind(const Step &step, const Push &p) {
        f.vkCmdBindPipeline(command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_.at(step));
        f.vkCmdPushConstants(command_, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    }
    void dispatch(const Step &step, std::uint32_t slices, const Push &p) {
        barrier();
        bind(step, p);
        f.vkCmdDispatch(command_, (p.size[0] + 7) / 8, (p.size[1] * p.pictures + 3) / 4, slices);
    }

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
};

} // namespace

std::unique_ptr<UpscaleNet> UpscaleNet::open(PFN_vkGetInstanceProcAddr gipa, const std::filesystem::path &model, std::string &error) {
    auto net = std::make_unique<Net>();
    if (!net->start(gipa, model, error)) return nullptr;
    return net;
}

} // namespace mhf::ps5
