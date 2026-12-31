// HDR10 output (--hdr): the conversion's colours against known values (hdr_color.hpp), which format the window gets, and the
// pass that does it on the GPU (vk::HdrPass) against the same in C++, with a picture that glows in part and has the display
// drawn over it. No window and no HDR display needed: everything is drawn into images. Runs on lavapipe in CI; exits with
// code 77 (CTest SKIP_RETURN_CODE) only when there is no Vulkan, after the checks that need none.

#include "vk_present.hpp"

#include "check.hpp"
#include "hdr_effects.hpp"
#include "host/sdl_host.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace {

namespace vk = mhf::psp::vk;
namespace hdr = mhf::psp::hdr;
constexpr int kSkipCode = 77;
constexpr std::uint32_t kSize = 64;
constexpr VkFormat kPicture = VK_FORMAT_R8G8B8A8_UNORM; // as the renderers' pictures

bool near(double a, double b, double by) { return std::fabs(a - b) <= by; }

void check_colours() {
    // SMPTE ST 2084 at known brightnesses (10-bit: 100 nits are 520, 203 are 594, 1000 are 769).
    MHF_CHECK(near(hdr::pq(0.0), 0.0, 1e-5));
    MHF_CHECK(near(hdr::pq(100.0), 0.508078, 1e-5));
    MHF_CHECK(near(hdr::pq(203.0), 0.580689, 1e-4));
    MHF_CHECK(near(hdr::pq(1000.0), 0.751827, 1e-5));
    MHF_CHECK(near(hdr::pq(10000.0), 1.0, 1e-9));
    for (const double nits : {0.1, 5.0, 203.0, 800.0, 4000.0}) MHF_CHECK(near(hdr::pq_nits(hdr::pq(nits)), nits, nits * 1e-6));
    // BT.709's red in BT.2020, and white stays white.
    const auto red = hdr::bt2020({1.0, 0.0, 0.0});
    MHF_CHECK(near(red[0], 0.6274, 1e-4) && near(red[1], 0.0691, 1e-4) && near(red[2], 0.0164, 1e-4));
    for (const double v : hdr::bt2020({1.0, 1.0, 1.0})) MHF_CHECK(near(v, 1.0, 1e-6));
    // The picture's white, half and black, and white where it glows most.
    MHF_CHECK(near(hdr::pq_nits(hdr::encode({1.0, 1.0, 1.0})[1]), 203.0, 0.01));
    MHF_CHECK(near(hdr::pq_nits(hdr::encode({0.5, 0.5, 0.5})[1]), 203.0 * std::pow(0.5, 2.2), 0.01));
    MHF_CHECK(near(hdr::encode({0.0, 0.0, 0.0})[0], 0.0, 1e-5));
    MHF_CHECK(near(hdr::pq_nits(hdr::encode({1.0, 1.0, 1.0}, 1.0)[0]), 600.0, 0.01));
}

// What the menu sets, kept to what makes sense: effects never above the peak, the peak never below the page's white.
void check_menu_levels() {
    hdr::set_levels(203.0f, 600.0f, 2000.0f);
    MHF_CHECK(hdr::display.brightest == 600.0f && hdr::display.effects == 600.0f);
    hdr::set_levels(500.0f, 100.0f, -5.0f);
    MHF_CHECK(hdr::display.white == 500.0f && hdr::display.brightest == 500.0f && hdr::display.effects == 0.0f);
    hdr::set_levels(1.0f, 99999.0f, 700.0f);
    MHF_CHECK(hdr::display.white == 80.0f && hdr::display.brightest == 4000.0f && hdr::levels_now().effects == 700.0f);
    const hdr::Levels l;
    hdr::set_levels(l.white, l.brightest, l.effects);
}

// Which draws of the game glow (hdr_effects.hpp), and how much at most.
void check_effects() {
    hdr::Levels levels;
    MHF_CHECK(near(static_cast<double>(hdr::effects_share(levels)), (400.0 - 203.0) / (600.0 - 203.0), 1e-6));
    levels.effects = 0.0f;
    MHF_CHECK(hdr::effects_share(levels) == 0.0f);
    levels.effects = levels.brightest = levels.white;
    MHF_CHECK(hdr::effects_share(levels) == 0.0f);
    hdr::Effects effects;
    hdr::EffectDraw fire;
    fire.textured = fire.adds = true;
    fire.layer = 7;
    fire.tex_hash = 1;
    hdr::EffectDraw water = fire;
    water.tex_hash = 2;
    for (std::uint64_t flip = 0; flip < 40; ++flip) MHF_CHECK(!effects.glows(water, flip)); // there from the start
    MHF_CHECK(effects.glows(fire, 40));
    const auto none = [&](auto &&change) {
        hdr::EffectDraw d = fire;
        change(d);
        return !effects.glows(d, 41);
    };
    MHF_CHECK(none([](hdr::EffectDraw &d) { d.adds = false; }) && none([](hdr::EffectDraw &d) { d.skinned = true; }));
    MHF_CHECK(none([](hdr::EffectDraw &d) { d.through = true; }) && none([](hdr::EffectDraw &d) { d.clear = true; }));
    MHF_CHECK(none([](hdr::EffectDraw &d) { d.haze = true; }) && none([](hdr::EffectDraw &d) { d.moving = false; }));
    MHF_CHECK(none([](hdr::EffectDraw &d) { d.layer = 3; }) && none([](hdr::EffectDraw &d) { d.layer = mhf::psp::gpu::DrawInfo::kNoLayer; }));
    // Another zone, after a pause: what is there first is the map's, and the last one's is forgotten.
    for (std::uint64_t flip = 60; flip < 85; ++flip) MHF_CHECK(!effects.glows(fire, flip));
    MHF_CHECK(effects.glows(water, 85));
}

void check_formats() {
    constexpr VkSurfaceFormatKHR bgra{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    constexpr VkSurfaceFormatKHR srgb{VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    constexpr VkSurfaceFormatKHR ten{VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    constexpr VkSurfaceFormatKHR hdr10{VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT};
    const auto chosen = [](std::vector<VkSurfaceFormatKHR> formats, bool wanted, VkSurfaceFormatKHR want) {
        const VkSurfaceFormatKHR got = vk::choose_surface_format(formats, wanted);
        return got.format == want.format && got.colorSpace == want.colorSpace;
    };
    MHF_CHECK(chosen({srgb, hdr10, bgra}, true, hdr10));
    MHF_CHECK(chosen({hdr10, srgb, bgra}, false, bgra)); // off: as ever
    MHF_CHECK(chosen({srgb, ten, bgra}, true, bgra));    // not offered: as ever
    MHF_CHECK(chosen({srgb, ten}, true, ten));
    MHF_CHECK(chosen({srgb}, true, srgb));
}

// What a pass draws into and a shader reads.
struct Drawn {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkFramebuffer framebuffer{};
};

struct Gpu {
    explicit Gpu(vk::Context &context) : c(context), api(context.api), dev(context.device) {}
    vk::Context &c;
    const vk::Api &api;
    VkDevice dev;
    VkBuffer buffer{};
    VkDeviceMemory buffer_memory{};
    std::uint32_t *mapped{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkDescriptorPool descriptors{};
    std::vector<Drawn> images;

    ~Gpu() {
        for (const Drawn &d : images) {
            if (d.framebuffer != VK_NULL_HANDLE) api.vkDestroyFramebuffer(dev, d.framebuffer, nullptr);
            api.vkDestroyImageView(dev, d.view, nullptr);
            api.vkDestroyImage(dev, d.image, nullptr);
            api.vkFreeMemory(dev, d.memory, nullptr);
        }
        if (buffer != VK_NULL_HANDLE) api.vkDestroyBuffer(dev, buffer, nullptr);
        if (buffer_memory != VK_NULL_HANDLE) api.vkFreeMemory(dev, buffer_memory, nullptr);
        if (pool != VK_NULL_HANDLE) api.vkDestroyCommandPool(dev, pool, nullptr);
        if (descriptors != VK_NULL_HANDLE) api.vkDestroyDescriptorPool(dev, descriptors, nullptr);
    }
    // The buffer's first half holds what is uploaded, its second what is read back.
    bool init() {
        auto b = vk::make<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        b.size = kSize * kSize * 8u;
        b.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (api.vkCreateBuffer(dev, &b, nullptr, &buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        api.vkGetBufferMemoryRequirements(dev, buffer, &req);
        if (!allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, buffer_memory)) return false;
        api.vkBindBufferMemory(dev, buffer, buffer_memory, 0);
        void *at = nullptr;
        if (api.vkMapMemory(dev, buffer_memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS) return false;
        mapped = static_cast<std::uint32_t *>(at);
        auto p = vk::make<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        p.queueFamilyIndex = c.queue_family;
        if (api.vkCreateCommandPool(dev, &p, nullptr, &pool) != VK_SUCCESS) return false;
        auto a = vk::make<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        a.commandPool = pool;
        a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        a.commandBufferCount = 1;
        if (api.vkAllocateCommandBuffers(dev, &a, &cmd) != VK_SUCCESS) return false;
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
        auto d = vk::make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        d.maxSets = 8;
        d.poolSizeCount = 1;
        d.pPoolSizes = &size;
        return api.vkCreateDescriptorPool(dev, &d, nullptr, &descriptors) == VK_SUCCESS;
    }
    bool allocate(const VkMemoryRequirements &req, VkMemoryPropertyFlags wanted, VkDeviceMemory &memory) {
        auto m = vk::make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        m.allocationSize = req.size;
        m.memoryTypeIndex = c.memory_type(req.memoryTypeBits, wanted);
        if (m.memoryTypeIndex == UINT32_MAX) m.memoryTypeIndex = c.memory_type(req.memoryTypeBits, 0);
        return api.vkAllocateMemory(dev, &m, nullptr, &memory) == VK_SUCCESS;
    }
    // kSize each way; `pass`: also drawn into by it.
    Drawn image(VkFormat format, VkRenderPass pass) {
        Drawn d;
        auto i = vk::make<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        i.imageType = VK_IMAGE_TYPE_2D;
        i.format = format;
        i.extent = {kSize, kSize, 1};
        i.mipLevels = i.arrayLayers = 1;
        i.samples = VK_SAMPLE_COUNT_1_BIT;
        i.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                  (pass != VK_NULL_HANDLE ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        MHF_CHECK(api.vkCreateImage(dev, &i, nullptr, &d.image) == VK_SUCCESS);
        VkMemoryRequirements req{};
        api.vkGetImageMemoryRequirements(dev, d.image, &req);
        MHF_CHECK(allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, d.memory));
        api.vkBindImageMemory(dev, d.image, d.memory, 0);
        auto v = vk::make<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        v.image = d.image;
        v.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v.format = format;
        v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        MHF_CHECK(api.vkCreateImageView(dev, &v, nullptr, &d.view) == VK_SUCCESS);
        if (pass != VK_NULL_HANDLE) {
            auto f = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
            f.renderPass = pass;
            f.attachmentCount = 1;
            f.pAttachments = &d.view;
            f.width = f.height = kSize;
            f.layers = 1;
            MHF_CHECK(api.vkCreateFramebuffer(dev, &f, nullptr, &d.framebuffer) == VK_SUCCESS);
        }
        images.push_back(d);
        return d;
    }
    VkDescriptorSet described(const Drawn &d, const vk::PicturePass &by) {
        VkDescriptorSet set{};
        auto a = vk::make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        a.descriptorPool = descriptors;
        a.descriptorSetCount = 1;
        a.pSetLayouts = &by.set_layout;
        MHF_CHECK(api.vkAllocateDescriptorSets(dev, &a, &set) == VK_SUCCESS);
        const VkDescriptorImageInfo info{by.samplers[0], d.view, VK_IMAGE_LAYOUT_GENERAL};
        auto w = vk::make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = set;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &info;
        api.vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        return set;
    }
    void everything_before() {
        auto b = vk::make<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        api.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b,
                                 0, nullptr, 0, nullptr);
    }
};

// A picture that glows by its own alpha, or by a second image (`own` false), with a grey see-through layer over its lower half,
// through both passes; every pixel is what hdr::encode makes of it. `pq` false: the picture as it is. `pattern`: with the menu's
// test picture (hdr::Pattern) in its part of the window.
void check_pass(vk::Context &context, bool own, bool pq, int pattern = hdr::kNoPattern) {
    context.hdr = true;
    vk::PicturePass picture_pass;
    vk::HdrPass hdr_pass;
    Gpu gpu(context);
    MHF_CHECK(gpu.init());
    MHF_CHECK(picture_pass.init(context, kPicture, VK_IMAGE_LAYOUT_GENERAL, nullptr, 0));
    MHF_CHECK(hdr_pass.init(context, VK_FORMAT_A2B10G10R10_UNORM_PACK32, pq, picture_pass.set_layout, VK_IMAGE_LAYOUT_GENERAL, nullptr, 0));
    hdr_pass.pattern = pattern;
    if (mhf::test::failure_count() != 0) return;
    const Drawn picture = gpu.image(kPicture, {}), over = gpu.image(kPicture, {});
    const Drawn canvas = gpu.image(kPicture, picture_pass.pass), window = gpu.image(VK_FORMAT_A2B10G10R10_UNORM_PACK32, hdr_pass.pass);

    // Red and green run with x and y, blue is a mix. `own`: the alpha falls with x; else the red is what glows.
    std::vector<std::uint32_t> pixels(kSize * kSize);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) pixels[y * kSize + x] = (x * 4u) | (y * 4u) << 8u | ((x * y) & 0xFFu) << 16u | (255u - x * 3u) << 24u;
    }
    std::memcpy(gpu.mapped, pixels.data(), pixels.size() * 4u);
    auto begin = vk::make<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    gpu.api.vkBeginCommandBuffer(gpu.cmd, &begin);
    for (const Drawn &d : {picture, over}) {
        auto b = vk::make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = d.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        gpu.api.vkCmdPipelineBarrier(gpu.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {kSize, kSize, 1};
    gpu.api.vkCmdCopyBufferToImage(gpu.cmd, gpu.buffer, picture.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    const VkClearColorValue half{{0.25f, 0.25f, 0.25f, 0.5f}}; // premultiplied
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    gpu.api.vkCmdClearColorImage(gpu.cmd, over.image, VK_IMAGE_LAYOUT_GENERAL, &half, 1, &range);
    gpu.everything_before();
    vk::PictureLayer layers[2];
    layers[0].set = gpu.described(picture, picture_pass);
    layers[0].aspect = 1.0f;
    layers[0].own_glow = own;
    if (!own) layers[0].glow = layers[0].set;
    layers[1].set = gpu.described(over, picture_pass);
    layers[1].alpha = 1.0f;
    layers[1].aspect = 2.0f;
    layers[1].area = {{0, static_cast<std::int32_t>(kSize / 2u)}, {kSize, kSize / 2u}};
    picture_pass.record(gpu.cmd, canvas.framebuffer, {kSize, kSize}, layers, 2);
    gpu.everything_before();
    hdr_pass.record(gpu.cmd, window.framebuffer, {kSize, kSize}, gpu.described(canvas, picture_pass));
    gpu.everything_before();
    copy.bufferOffset = kSize * kSize * 4u;
    gpu.api.vkCmdCopyImageToBuffer(gpu.cmd, window.image, VK_IMAGE_LAYOUT_GENERAL, gpu.buffer, 1, &copy);
    gpu.everything_before();
    gpu.api.vkEndCommandBuffer(gpu.cmd);
    auto submit = vk::make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &gpu.cmd;
    MHF_CHECK(context.submit(submit, VK_NULL_HANDLE) == VK_SUCCESS);
    gpu.api.vkDeviceWaitIdle(gpu.dev);

    int wrong = 0;
    double most = 0.0;
    double brightest = 0.0, darkest = 1e9; // of the test picture, in nits
    const auto in_pattern = [&](std::uint32_t x, std::uint32_t y) { // hdr_out.frag's kPattern
        const double u = (x + 0.5) / kSize, v = (y + 0.5) / kSize;
        return pattern != hdr::kNoPattern && pq && u >= 0.236 && u < 0.953 && v >= 0.56 && v < 0.905;
    };
    const auto nits = [&](std::uint32_t x, std::uint32_t y) { return hdr::pq_nits((gpu.mapped[kSize * kSize + y * kSize + x] & 0x3FFu) / 1023.0); };
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            if (in_pattern(x, y)) {
                brightest = std::max(brightest, nits(x, y));
                darkest = std::min(darkest, nits(x, y));
                continue;
            }
            const std::uint32_t in = pixels[y * kSize + x], out = gpu.mapped[kSize * kSize + y * kSize + x];
            std::array<double, 3> colour{};
            for (std::size_t i = 0; i < 3; ++i) colour[i] = (in >> (8u * i) & 0xFFu) / 255.0;
            double glow = own ? 1.0 - (in >> 24u) / 255.0 : (in & 0xFFu) / 255.0;
            if (y >= kSize / 2u) {
                for (double &v : colour) v = 0.25 + 0.5 * v;
                glow *= 0.5; // the layer over it takes its share of the glow away
            }
            for (double &v : colour) v = std::round(v * 255.0) / 255.0;
            glow = std::round(glow * 255.0) / 255.0;
            const std::array<double, 3> want = pq ? hdr::encode(colour, glow) : colour;
            for (std::size_t i = 0; i < 3; ++i) {
                // One step of the canvas's 8 bits either way comes to a few of the 10.
                const double off = std::fabs((out >> (10u * i) & 0x3FFu) - want[i] * 1023.0);
                most = std::max(most, off);
                const double fine = y < kSize / 2u ? 1.5 : 12.0;
                if (off > fine && ++wrong <= 5) {
                    std::printf("%u,%u channel %d: %u, expected %.1f\n", x, y, static_cast<int>(i), out >> (10u * i) & 0x3FFu, want[i] * 1023.0);
                }
            }
        }
    }
    std::printf("the pass, glow %s, %s: at most %.2f of 1023 off\n", own ? "in the alpha" : "beside it", pq ? "PQ" : "as it is", most);
    MHF_CHECK(wrong == 0);
    if (pattern != hdr::kNoPattern && pq) std::printf("test picture %d: %.1f to %.1f nits\n", pattern, darkest, brightest);
    if (pattern == hdr::kPeakPattern) { // the sign at the peak, all around it as bright as it goes
        const std::uint32_t middle_x = static_cast<std::uint32_t>(0.5945 * kSize), middle_y = static_cast<std::uint32_t>(0.7325 * kSize);
        MHF_CHECK(near(nits(middle_x, middle_y), 600.0, 10.0) && near(darkest, 600.0, 10.0) && near(brightest, 10000.0, 100.0));
    }
    if (pattern == hdr::kWhitePattern) MHF_CHECK(near(brightest, 203.0, 4.0) && darkest < 5.0);
    if (pattern == hdr::kEffectsPattern) MHF_CHECK(brightest > 300.0 && brightest < 410.0 && darkest < 3.0);
    hdr_pass.destroy();
    picture_pass.destroy();
    context.hdr = false;
}

} // namespace

int main() {
    check_colours();
    check_menu_levels();
    check_effects();
    check_formats();
    mhf::host::SdlHost host;
    mhf::host::HostOptions options;
    options.title = "test_hdr_vk";
    options.hidden = true;
    options.vulkan = true;
    mhf::host::VulkanWindow window;
    std::unique_ptr<vk::Context> context;
    if (host.open(options) && host.vulkan_window(window)) {
        vk::WindowHooks hooks; // no surface: drawn into images
        hooks.get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(window.get_instance_proc_addr);
        context = vk::Context::create(hooks);
    }
    if (!context) {
        std::printf("no Vulkan 1.1 device: the pass is skipped\n");
        return mhf::test::failure_count() != 0 ? mhf::test::finish("test_hdr_vk") : kSkipCode;
    }
    MHF_CHECK(!context->hdr);
    check_pass(*context, true, true);
    check_pass(*context, false, true);
    check_pass(*context, true, false);
    for (const int pattern : {hdr::kPeakPattern, hdr::kWhitePattern, hdr::kEffectsPattern}) check_pass(*context, true, true, pattern);
    return mhf::test::finish("test_hdr_vk");
}
