#include "vk_present.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mhf::psp::vk {

#include "vk_shaders.inc"

namespace {

// Matches the push constants of vk_shaders/present.*.
struct PresentConstants {
    float uv_max[2];
    float alpha;
    float own; // present_glow.frag
};

// Those of vk_shaders/hdr_out.frag (the first four are present.vert's).
struct HdrConstants {
    float present[4];
    float white, brightest, gamma, pq;
    float effects, pattern, unused[2];
};

// The window's image is cleared, drawn and handed to the presentation engine. A capture copies it out afterwards, which the
// dependency to the outside covers.
constexpr std::array<VkSubpassDependency, 2> kWindowDependencies{{
    {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0}, // the acquire's semaphore waits at this stage
    {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0},
}};
// The canvas: drawn anew once the last picture was read from it, then read by the pass that converts it (and a capture).
constexpr std::array<VkSubpassDependency, 2> kCanvasDependencies{{
    {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
    {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, 0},
}};

constexpr VkFormat kPictureFormat = VK_FORMAT_R8G8B8A8_UNORM;

// A pass that draws all of one colour image.
VkRenderPass make_window_pass(const Api &api, VkDevice dev, VkFormat format, VkAttachmentLoadOp load, VkImageLayout final_layout,
                              const VkSubpassDependency *dependencies, std::uint32_t dependency_count) {
    VkRenderPass pass{};
    VkAttachmentDescription a{};
    a.format = format;
    a.samples = VK_SAMPLE_COUNT_1_BIT;
    a.loadOp = load;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    a.finalLayout = final_layout;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    auto info = make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    info.attachmentCount = 1;
    info.pAttachments = &a;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = dependency_count;
    info.pDependencies = dependencies;
    return check(api.vkCreateRenderPass(dev, &info, nullptr, &pass), "vkCreateRenderPass (present)") ? pass : VK_NULL_HANDLE;
}

// Draws a rectangle over the viewport.
VkPipeline make_window_pipeline(const Api &api, VkDevice dev, VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout, VkRenderPass pass, bool blend) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    auto input = make<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    auto assembly = make<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    auto viewport = make<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    auto raster = make<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    auto multisample = make<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.blendEnable = blend ? VK_TRUE : VK_FALSE; // premultiplied over what is there
    attachment.srcColorBlendFactor = attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstColorBlendFactor = attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.colorBlendOp = attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    attachment.colorWriteMask = 0xF;
    auto blending = make<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blending.attachmentCount = 1;
    blending.pAttachments = &attachment;
    const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dynamic = make<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    auto info = make<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    info.renderPass = pass;
    VkPipeline p{};
    if (!check(api.vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &info, nullptr, &p), "vkCreateGraphicsPipelines (present)")) {
        return VK_NULL_HANDLE;
    }
    return p;
}

} // namespace

std::unique_ptr<Presenter> Presenter::create(Context &context, std::function<void(int &, int &)> pixel_size) {
    if (context.surface == VK_NULL_HANDLE) return nullptr;
    std::unique_ptr<Presenter> p(new Presenter(context, std::move(pixel_size)));
    if (!p->init()) {
        std::fprintf(stderr, "[vulkan] cannot show pictures in the window\n");
        return nullptr;
    }
    return p;
}

Presenter::~Presenter() {
    c_.wait_idle(); // the window's images and show()'s frames: everything that drew into the swapchain
    for (Frame &f : frames_) {
        if (f.fence != VK_NULL_HANDLE) api_.vkDestroyFence(dev_, f.fence, nullptr);
        if (f.acquired != VK_NULL_HANDLE) api_.vkDestroySemaphore(dev_, f.acquired, nullptr);
        if (f.staging != VK_NULL_HANDLE) api_.vkDestroyBuffer(dev_, f.staging, nullptr);
        if (f.staging_memory != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, f.staging_memory, nullptr);
        if (f.view != VK_NULL_HANDLE) api_.vkDestroyImageView(dev_, f.view, nullptr);
        if (f.image != VK_NULL_HANDLE) api_.vkDestroyImage(dev_, f.image, nullptr);
        if (f.image_memory != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, f.image_memory, nullptr);
    }
    if (capture_buffer_ != VK_NULL_HANDLE) api_.vkDestroyBuffer(dev_, capture_buffer_, nullptr);
    if (capture_memory_ != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, capture_memory_, nullptr);
    if (descriptor_pool_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorPool(dev_, descriptor_pool_, nullptr);
    if (pool_ != VK_NULL_HANDLE) api_.vkDestroyCommandPool(dev_, pool_, nullptr);
    destroy_swapchain_resources();
    destroy_canvas();
    if (canvas_pool_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorPool(dev_, canvas_pool_, nullptr);
    c_.destroy_swapchain();
    hdr_.destroy();
    pass_.destroy();
}

VkExtent2D Presenter::window_extent() const {
    int w = 0, h = 0;
    if (pixel_size_) pixel_size_(w, h);
    return {static_cast<std::uint32_t>(std::max(w, 0)), static_cast<std::uint32_t>(std::max(h, 0))};
}

bool Presenter::init() {
    if (!c_.create_swapchain(false, window_extent())) return false;
    if (c_.hdr) {
        if (!pass_.init(c_, kPictureFormat, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCanvasDependencies.data(), 2)) return false;
        hdr_.levels = hdr::levels_now();
        if (!hdr_.init(c_, c_.swapchain_format.format, c_.hdr10(), pass_.set_layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                       kWindowDependencies.data(), 2)) return false;
    } else if (!pass_.init(c_, c_.swapchain_format.format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, kWindowDependencies.data(), 2)) {
        return false;
    }
    if (!recreate_swapchain()) return false;
    const char *mode = c_.present_mode == VK_PRESENT_MODE_MAILBOX_KHR     ? "mailbox"
                       : c_.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate"
                                                                          : "fifo";
    std::fprintf(stderr, "[vulkan] swapchain %ux%u, %zu images, %s\n", c_.swapchain_extent.width, c_.swapchain_extent.height,
                 c_.swapchain_images.size(), mode);
    hdr::display.active = c_.hdr10();
    if (c_.hdr10()) {
        std::fprintf(stderr, "[vulkan] HDR10: white at %.0f nits, flames up to %.0f, effects up to %.0f\n", static_cast<double>(hdr_.levels.white),
                     static_cast<double>(hdr_.levels.brightest), static_cast<double>(hdr_.levels.effects));
    }
    return true;
}

// ---------------------------------------------------------------- the presentation pass

bool PicturePass::init(Context &context, VkFormat format, VkImageLayout final_layout, const VkSubpassDependency *dependencies,
                       std::uint32_t dependency_count) {
    api_ = &context.api;
    dev_ = context.device;
    const Api &api = *api_;
    for (std::size_t i = 0; i < samplers.size(); ++i) {
        auto s = make<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        s.magFilter = s.minFilter = i == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        s.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (!check(api.vkCreateSampler(dev_, &s, nullptr, &samplers[i]), "vkCreateSampler")) return false;
    }
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    auto set = make<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set.bindingCount = 1;
    set.pBindings = &binding;
    if (!check(api.vkCreateDescriptorSetLayout(dev_, &set, nullptr, &set_layout), "vkCreateDescriptorSetLayout")) return false;
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PresentConstants)};
    auto layout = make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!check(api.vkCreatePipelineLayout(dev_, &layout, nullptr, &layout_), "vkCreatePipelineLayout")) return false;
    const auto module = [&](const std::uint32_t *code, std::size_t bytes, VkShaderModule &out) {
        auto info = make<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        info.codeSize = bytes;
        info.pCode = code;
        return check(api.vkCreateShaderModule(dev_, &info, nullptr, &out), "vkCreateShaderModule");
    };
    if (!module(kPresentVertSpirv, sizeof kPresentVertSpirv, vs_) || !module(kPresentFragSpirv, sizeof kPresentFragSpirv, fs_)) {
        return false;
    }
    if (context.hdr) {
        const VkDescriptorSetLayout both[2] = {set_layout, set_layout};
        layout.setLayoutCount = 2;
        layout.pSetLayouts = both;
        if (!check(api.vkCreatePipelineLayout(dev_, &layout, nullptr, &glow_layout_), "vkCreatePipelineLayout (glow)") ||
            !module(kPresentGlowFragSpirv, sizeof kPresentGlowFragSpirv, glow_fs_)) {
            return false;
        }
    }
    pass = make_window_pass(api, dev_, format, VK_ATTACHMENT_LOAD_OP_CLEAR, final_layout, dependencies, dependency_count);
    if (pass == VK_NULL_HANDLE) return false;
    opaque_ = make_pipeline(false);
    blended_ = make_pipeline(true);
    if (context.hdr) glow_ = make_pipeline(false, true);
    return opaque_ != VK_NULL_HANDLE && blended_ != VK_NULL_HANDLE && (glow_ != VK_NULL_HANDLE || !context.hdr);
}

void PicturePass::destroy() {
    if (api_ == nullptr) return;
    const Api &api = *api_;
    for (VkPipeline p : {opaque_, blended_, glow_}) {
        if (p != VK_NULL_HANDLE) api.vkDestroyPipeline(dev_, p, nullptr);
    }
    for (VkShaderModule m : {vs_, fs_, glow_fs_}) {
        if (m != VK_NULL_HANDLE) api.vkDestroyShaderModule(dev_, m, nullptr);
    }
    for (VkSampler s : samplers) {
        if (s != VK_NULL_HANDLE) api.vkDestroySampler(dev_, s, nullptr);
    }
    for (VkPipelineLayout l : {layout_, glow_layout_}) {
        if (l != VK_NULL_HANDLE) api.vkDestroyPipelineLayout(dev_, l, nullptr);
    }
    if (set_layout != VK_NULL_HANDLE) api.vkDestroyDescriptorSetLayout(dev_, set_layout, nullptr);
    if (pass != VK_NULL_HANDLE) api.vkDestroyRenderPass(dev_, pass, nullptr);
    *this = PicturePass{};
}

VkPipeline PicturePass::make_pipeline(bool blend, bool glow) {
    return make_window_pipeline(*api_, dev_, vs_, glow ? glow_fs_ : fs_, glow ? glow_layout_ : layout_, pass, blend);
}

// ---------------------------------------------------------------- the conversion for an HDR display

bool HdrPass::init(Context &context, VkFormat format, bool pq, VkDescriptorSetLayout set_layout, VkImageLayout final_layout,
                   const VkSubpassDependency *dependencies, std::uint32_t dependency_count) {
    api_ = &context.api;
    dev_ = context.device;
    pq_ = pq;
    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HdrConstants)};
    auto layout = make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!check(api_->vkCreatePipelineLayout(dev_, &layout, nullptr, &layout_), "vkCreatePipelineLayout (HDR)")) return false;
    auto module = make<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    module.codeSize = sizeof kPresentVertSpirv;
    module.pCode = kPresentVertSpirv;
    if (!check(api_->vkCreateShaderModule(dev_, &module, nullptr, &vs_), "vkCreateShaderModule")) return false;
    module.codeSize = sizeof kHdrOutFragSpirv;
    module.pCode = kHdrOutFragSpirv;
    if (!check(api_->vkCreateShaderModule(dev_, &module, nullptr, &fs_), "vkCreateShaderModule")) return false;
    // All of the image is drawn: nothing of what it held is needed.
    pass = make_window_pass(*api_, dev_, format, VK_ATTACHMENT_LOAD_OP_DONT_CARE, final_layout, dependencies, dependency_count);
    if (pass == VK_NULL_HANDLE) return false;
    pipeline_ = make_window_pipeline(*api_, dev_, vs_, fs_, layout_, pass, false);
    return pipeline_ != VK_NULL_HANDLE;
}

void HdrPass::destroy() {
    if (api_ == nullptr) return;
    if (pipeline_ != VK_NULL_HANDLE) api_->vkDestroyPipeline(dev_, pipeline_, nullptr);
    if (pass != VK_NULL_HANDLE) api_->vkDestroyRenderPass(dev_, pass, nullptr);
    for (VkShaderModule m : {vs_, fs_}) {
        if (m != VK_NULL_HANDLE) api_->vkDestroyShaderModule(dev_, m, nullptr);
    }
    if (layout_ != VK_NULL_HANDLE) api_->vkDestroyPipelineLayout(dev_, layout_, nullptr);
    const hdr::Levels kept = levels;
    *this = HdrPass{};
    levels = kept;
}

void HdrPass::record(VkCommandBuffer cmd, VkFramebuffer framebuffer, VkExtent2D extent, VkDescriptorSet picture) const {
    auto begin = make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    begin.renderPass = pass;
    begin.framebuffer = framebuffer;
    begin.renderArea = {{0, 0}, extent};
    api_->vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
    api_->vkCmdSetViewport(cmd, 0, 1, &viewport);
    const VkRect2D whole{{0, 0}, extent};
    api_->vkCmdSetScissor(cmd, 0, 1, &whole);
    api_->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    api_->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &picture, 0, nullptr);
    const HdrConstants k{{1.0f, 1.0f, -1.0f, 0.0f}, levels.white, levels.brightest, levels.gamma, pq_ ? 1.0f : 0.0f,
                         levels.effects, static_cast<float>(pattern), {}};
    api_->vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof k, &k);
    api_->vkCmdDraw(cmd, 4, 1, 0, 0);
    api_->vkCmdEndRenderPass(cmd);
}

bool Presenter::make_canvas() {
    auto image = make<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = kPictureFormat;
    image.extent = {c_.swapchain_extent.width, c_.swapchain_extent.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT; // captures
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!check(api_.vkCreateImage(dev_, &image, nullptr, &canvas_.image), "vkCreateImage (HDR)")) return false;
    VkMemoryRequirements req{};
    api_.vkGetImageMemoryRequirements(dev_, canvas_.image, &req);
    auto mem = make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mem.allocationSize = req.size;
    mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mem.memoryTypeIndex == UINT32_MAX) mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, 0);
    if (!check(api_.vkAllocateMemory(dev_, &mem, nullptr, &canvas_.memory), "vkAllocateMemory (HDR)")) return false;
    api_.vkBindImageMemory(dev_, canvas_.image, canvas_.memory, 0);
    auto view = make<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = canvas_.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = kPictureFormat;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (!check(api_.vkCreateImageView(dev_, &view, nullptr, &canvas_.view), "vkCreateImageView (HDR)")) return false;
    auto fb = make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
    fb.renderPass = pass_.pass;
    fb.attachmentCount = 1;
    fb.pAttachments = &canvas_.view;
    fb.width = c_.swapchain_extent.width;
    fb.height = c_.swapchain_extent.height;
    fb.layers = 1;
    if (!check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &canvas_.framebuffer), "vkCreateFramebuffer (HDR)")) return false;
    if (canvas_pool_ == VK_NULL_HANDLE) {
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
        auto pool = make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pool.maxSets = 1;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        if (!check(api_.vkCreateDescriptorPool(dev_, &pool, nullptr, &canvas_pool_), "vkCreateDescriptorPool (HDR)")) return false;
        auto set = make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        set.descriptorPool = canvas_pool_;
        set.descriptorSetCount = 1;
        set.pSetLayouts = &pass_.set_layout;
        if (!check(api_.vkAllocateDescriptorSets(dev_, &set, &canvas_set_), "vkAllocateDescriptorSets (HDR)")) return false;
    }
    const VkDescriptorImageInfo described{pass_.samplers[0], canvas_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto write = make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = canvas_set_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &described;
    api_.vkUpdateDescriptorSets(dev_, 1, &write, 0, nullptr);
    return true;
}

void Presenter::destroy_canvas() {
    if (canvas_.framebuffer != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, canvas_.framebuffer, nullptr);
    if (canvas_.view != VK_NULL_HANDLE) api_.vkDestroyImageView(dev_, canvas_.view, nullptr);
    if (canvas_.image != VK_NULL_HANDLE) api_.vkDestroyImage(dev_, canvas_.image, nullptr);
    if (canvas_.memory != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, canvas_.memory, nullptr);
    canvas_ = {};
}

// ---------------------------------------------------------------- the window

void Presenter::destroy_swapchain_resources() {
    for (VkFramebuffer f : framebuffers_) api_.vkDestroyFramebuffer(dev_, f, nullptr);
    for (VkImageView v : views_) api_.vkDestroyImageView(dev_, v, nullptr);
    for (VkSemaphore s : rendered_) api_.vkDestroySemaphore(dev_, s, nullptr);
    framebuffers_.clear();
    views_.clear();
    rendered_.clear();
}

bool Presenter::recreate_swapchain() {
    c_.wait_idle();
    destroy_swapchain_resources();
    VkSurfaceFormatKHR format = c_.swapchain_format;
    if (c_.swapchain == VK_NULL_HANDLE || stale_) {
        if (!c_.create_swapchain(false, window_extent())) return false;
        if (c_.swapchain_format.format != format.format || c_.swapchain_format.colorSpace != format.colorSpace) {
            std::fprintf(stderr, "[vulkan] the window's format changed\n");
            if (!c_.hdr) return false;
            // The display's HDR was turned off or on: only the last pass is made for the window's format.
            format = c_.swapchain_format;
            hdr::display.active = c_.hdr10();
            hdr_.destroy();
            if (!hdr_.init(c_, format.format, c_.hdr10(), pass_.set_layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, kWindowDependencies.data(), 2)) return false;
        }
    }
    if (c_.hdr) {
        destroy_canvas();
        if (!make_canvas()) return false;
    }
    for (VkImage image : c_.swapchain_images) {
        auto view = make<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = format.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView v{};
        if (!check(api_.vkCreateImageView(dev_, &view, nullptr, &v), "vkCreateImageView (swapchain)")) return false;
        views_.push_back(v);
        auto fb = make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fb.renderPass = c_.hdr ? hdr_.pass : pass_.pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &v;
        fb.width = c_.swapchain_extent.width;
        fb.height = c_.swapchain_extent.height;
        fb.layers = 1;
        VkFramebuffer f{};
        if (!check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &f), "vkCreateFramebuffer (swapchain)")) return false;
        framebuffers_.push_back(f);
        auto sem = make<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        VkSemaphore s{};
        if (!check(api_.vkCreateSemaphore(dev_, &sem, nullptr, &s), "vkCreateSemaphore")) return false;
        rendered_.push_back(s);
    }
    stale_ = false;
    return true;
}

bool Presenter::acquire(VkSemaphore acquired, std::uint32_t &index) {
    if (lost_) return false;
    // A window resized without the driver saying so (X11 may not) gets a swapchain of its new size, once per change.
    const VkExtent2D window = window_extent();
    if (window.width != last_window_.width || window.height != last_window_.height) {
        last_window_ = window;
        if (window.width != 0 && window.height != 0 &&
            (window.width != c_.swapchain_extent.width || window.height != c_.swapchain_extent.height)) {
            stale_ = true;
        }
    }
    if (stale_ && !recreate_swapchain()) {
        stale_ = true; // minimized, say: try again at the next picture
        return false;
    }
    const VkResult r = api_.vkAcquireNextImageKHR(dev_, c_.swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
    if (r == VK_SUBOPTIMAL_KHR) {
        stale_ = true; // this image is still drawn into and shown; the next picture gets a new swapchain
        return true;
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        stale_ = true;
        return false;
    }
    if (!check(r, "vkAcquireNextImageKHR")) {
        lost_ = r == VK_ERROR_DEVICE_LOST || r == VK_ERROR_SURFACE_LOST_KHR;
        return false;
    }
    return true;
}

void PicturePass::record(VkCommandBuffer cmd, VkFramebuffer framebuffer, VkExtent2D extent, const PictureLayer *layers,
                         std::size_t count) const {
    const Api &api = *api_;
    // Letterboxed to `aspect` in `area` (the whole image when empty).
    const auto letterbox = [&](const PictureLayer &layer, float aspect) {
        const bool whole = layer.area.extent.width == 0 || layer.area.extent.height == 0;
        const std::int32_t area_x = whole ? 0 : layer.area.offset.x, area_y = whole ? 0 : layer.area.offset.y;
        const std::int32_t area_w = static_cast<std::int32_t>(whole ? extent.width : layer.area.extent.width);
        const std::int32_t area_h = static_cast<std::int32_t>(whole ? extent.height : layer.area.extent.height);
        std::int32_t w = area_w, h = static_cast<std::int32_t>(std::lround(static_cast<float>(area_w) / aspect));
        if (h > area_h) {
            h = area_h;
            w = static_cast<std::int32_t>(std::lround(static_cast<float>(area_h) * aspect));
        }
        return VkViewport{static_cast<float>(area_x + (area_w - w) / 2), static_cast<float>(area_y + (area_h - h) / 2),
                          static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
    };
    VkClearValue black{};
    black.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    auto begin = make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    begin.renderPass = pass;
    begin.framebuffer = framebuffer;
    begin.renderArea = {{0, 0}, extent};
    begin.clearValueCount = 1;
    begin.pClearValues = &black;
    api.vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkRect2D whole{{0, 0}, extent};
    api.vkCmdSetScissor(cmd, 0, 1, &whole);
    for (std::size_t i = 0; i < count; ++i) {
        const PictureLayer &layer = layers[i];
        if (layer.fill) {
            if (layer.area.extent.width == 0 || layer.area.extent.height == 0) continue;
            VkClearAttachment clear{};
            clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            clear.colorAttachment = 0;
            clear.clearValue.color = {{layer.color[0], layer.color[1], layer.color[2], layer.color[3]}};
            const VkClearRect rect{layer.area, 0, 1};
            api.vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
            continue;
        }
        if (layer.set == VK_NULL_HANDLE) continue;
        const VkViewport viewport = letterbox(layer, layer.aspect > 0.0f ? layer.aspect : 480.0f / 272.0f);
        api.vkCmdSetViewport(cmd, 0, 1, &viewport);
        const bool glows = glow_ != VK_NULL_HANDLE && layer.alpha < 0.0f && (layer.glow != VK_NULL_HANDLE || layer.own_glow);
        const VkPipelineLayout layout = glows ? glow_layout_ : layout_;
        api.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, glows ? glow_ : layer.alpha < 0.0f ? opaque_ : blended_);
        const VkDescriptorSet sets[2] = {layer.set, layer.own_glow ? layer.set : layer.glow};
        api.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, glows ? 2u : 1u, sets, 0, nullptr);
        const PresentConstants k{{layer.uv_max[0], layer.uv_max[1]}, layer.alpha, glows && layer.own_glow ? 1.0f : 0.0f};
        api.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof k, &k);
        api.vkCmdDraw(cmd, 4, 1, 0, 0);
    }
    api.vkCmdEndRenderPass(cmd);
}

void Presenter::record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) {
    if (c_.hdr) {
        pass_.record(cmd, canvas_.framebuffer, c_.swapchain_extent, layers, count);
        hdr_.levels = hdr::levels_now();
        hdr_.pattern = hdr::display.pattern.load(std::memory_order_relaxed);
        hdr_.record(cmd, framebuffers_[index], c_.swapchain_extent, canvas_set_);
    } else {
        pass_.record(cmd, framebuffers_[index], c_.swapchain_extent, layers, count);
    }
    const std::int32_t window_w = static_cast<std::int32_t>(c_.swapchain_extent.width);
    const std::int32_t window_h = static_cast<std::int32_t>(c_.swapchain_extent.height);
    capture_recorded_ = false;
    if (!capture_requested_ || (!c_.hdr && (c_.swapchain_usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0)) return;
    capture_requested_ = false;
    const VkDeviceSize size = static_cast<VkDeviceSize>(window_w) * static_cast<VkDeviceSize>(window_h) * 4u;
    if (size > capture_size_) {
        if (capture_buffer_ != VK_NULL_HANDLE) api_.vkDestroyBuffer(dev_, capture_buffer_, nullptr);
        if (capture_memory_ != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, capture_memory_, nullptr);
        capture_buffer_ = VK_NULL_HANDLE;
        capture_memory_ = VK_NULL_HANDLE;
        capture_size_ = 0;
        if (!create_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, capture_buffer_, capture_memory_, capture_mapped_)) return;
        capture_size_ = size;
    }
    // With HDR the canvas: the picture as it is without.
    const VkImage image = c_.hdr ? canvas_.image : c_.swapchain_images[index];
    const VkPipelineStageFlags read = c_.hdr ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : 0; // hdr_'s before, the next picture's after
    auto to_copy = make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    to_copy.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    to_copy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    to_copy.oldLayout = c_.hdr ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_copy.srcQueueFamilyIndex = to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.image = image;
    to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    api_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | read, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                              nullptr, 1, &to_copy);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {c_.swapchain_extent.width, c_.swapchain_extent.height, 1};
    api_.vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, capture_buffer_, 1, &copy);
    auto back = to_copy;
    back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    back.dstAccessMask = 0;
    back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    back.newLayout = to_copy.oldLayout;
    api_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | read, 0, 0, nullptr, 0, nullptr,
                              1, &back);
    auto host = make<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    api_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
    capture_recorded_ = true;
    capture_extent_ = c_.swapchain_extent;
}

bool Presenter::present(std::uint32_t index) {
    auto info = make<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &rendered_[index];
    info.swapchainCount = 1;
    info.pSwapchains = &c_.swapchain;
    info.pImageIndices = &index;
    const VkResult r = c_.present(info);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) stale_ = true;
    else if (!check(r, "vkQueuePresentKHR")) lost_ = r == VK_ERROR_DEVICE_LOST || r == VK_ERROR_SURFACE_LOST_KHR;
    return !lost_;
}

bool Presenter::take_capture(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    if (!capture_recorded_) return false;
    c_.wait_idle();
    capture_recorded_ = false;
    width = capture_extent_.width;
    height = capture_extent_.height;
    rgba.resize(static_cast<std::size_t>(width) * height);
    std::memcpy(rgba.data(), capture_mapped_, rgba.size() * 4u);
    if (c_.hdr) {
        for (std::uint32_t &p : rgba) p |= 0xFF000000u; // the alpha held what glows
        return true;
    }
    const VkFormat f = c_.swapchain_format.format;
    if (f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB) {
        for (std::uint32_t &p : rgba) p = (p & 0xFF00FF00u) | ((p >> 16u) & 0xFFu) | ((p & 0xFFu) << 16u);
    }
    return true;
}

// ---------------------------------------------------------------- pictures in memory

bool Presenter::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer &buffer, VkDeviceMemory &memory, void *&mapped) {
    auto info = make<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!check(api_.vkCreateBuffer(dev_, &info, nullptr, &buffer), "vkCreateBuffer")) return false;
    VkMemoryRequirements req{};
    api_.vkGetBufferMemoryRequirements(dev_, buffer, &req);
    auto alloc = make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                           VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (alloc.memoryTypeIndex == UINT32_MAX || !check(api_.vkAllocateMemory(dev_, &alloc, nullptr, &memory), "vkAllocateMemory")) {
        api_.vkDestroyBuffer(dev_, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
        return false;
    }
    api_.vkBindBufferMemory(dev_, buffer, memory, 0);
    return check(api_.vkMapMemory(dev_, memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
}

bool Presenter::prepare_frames() {
    auto pool = make<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = c_.queue_family;
    if (!check(api_.vkCreateCommandPool(dev_, &pool, nullptr, &pool_), "vkCreateCommandPool")) return false;
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, static_cast<std::uint32_t>(frames_.size())};
    auto dp = make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dp.maxSets = static_cast<std::uint32_t>(frames_.size());
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &size;
    if (!check(api_.vkCreateDescriptorPool(dev_, &dp, nullptr, &descriptor_pool_), "vkCreateDescriptorPool")) return false;
    for (Frame &f : frames_) {
        auto alloc = make<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        alloc.commandPool = pool_;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        if (!check(api_.vkAllocateCommandBuffers(dev_, &alloc, &f.cmd), "vkAllocateCommandBuffers")) return false;
        auto fence = make<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        if (!check(api_.vkCreateFence(dev_, &fence, nullptr, &f.fence), "vkCreateFence")) return false;
        auto sem = make<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        if (!check(api_.vkCreateSemaphore(dev_, &sem, nullptr, &f.acquired), "vkCreateSemaphore")) return false;
        if (!create_buffer(480u * 272u * 4u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, f.staging, f.staging_memory, f.mapped)) return false;
        auto image = make<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = kPictureFormat;
        image.extent = {480, 272, 1};
        image.mipLevels = 1;
        image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!check(api_.vkCreateImage(dev_, &image, nullptr, &f.image), "vkCreateImage")) return false;
        VkMemoryRequirements req{};
        api_.vkGetImageMemoryRequirements(dev_, f.image, &req);
        auto mem = make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mem.allocationSize = req.size;
        mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mem.memoryTypeIndex == UINT32_MAX) mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, 0);
        if (!check(api_.vkAllocateMemory(dev_, &mem, nullptr, &f.image_memory), "vkAllocateMemory (image)")) return false;
        api_.vkBindImageMemory(dev_, f.image, f.image_memory, 0);
        auto view = make<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = f.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = kPictureFormat;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (!check(api_.vkCreateImageView(dev_, &view, nullptr, &f.view), "vkCreateImageView")) return false;
        auto set = make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        set.descriptorPool = descriptor_pool_;
        set.descriptorSetCount = 1;
        set.pSetLayouts = &pass_.set_layout;
        if (!check(api_.vkAllocateDescriptorSets(dev_, &set, &f.set), "vkAllocateDescriptorSets")) return false;
        VkDescriptorImageInfo described{pass_.samplers[0], f.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        auto write = make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        write.dstSet = f.set;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &described;
        api_.vkUpdateDescriptorSets(dev_, 1, &write, 0, nullptr);
    }
    return true;
}

bool Presenter::show(const std::uint32_t *pixels, int width, int height, int stride) {
    if (lost_) return false;
    if (!frames_ready_) {
        if (!prepare_frames()) {
            lost_ = true;
            return false;
        }
        frames_ready_ = true;
    }
    Frame &f = frames_[frame_];
    if (f.submitted) {
        api_.vkWaitForFences(dev_, 1, &f.fence, VK_TRUE, UINT64_MAX);
        api_.vkResetFences(dev_, 1, &f.fence);
        f.submitted = false;
    }
    std::uint32_t index = 0;
    if (!acquire(f.acquired, index)) return !lost_;
    const int w = std::clamp(width, 0, 480), h = std::clamp(height, 0, 272);
    auto *out = static_cast<std::uint32_t *>(f.mapped);
    std::memset(out, 0, 480u * 272u * 4u);
    for (int y = 0; y < h; ++y) {
        std::memcpy(out + static_cast<std::size_t>(y) * 480u, pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
                    static_cast<std::size_t>(w) * 4u);
    }
    api_.vkResetCommandBuffer(f.cmd, 0);
    auto begin = make<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    api_.vkBeginCommandBuffer(f.cmd, &begin);
    auto to_copy = make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    to_copy.srcAccessMask = 0; // the last read of this frame's image is done: its fence was waited for
    to_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_copy.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; // all of it is written again
    to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_copy.srcQueueFamilyIndex = to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.image = f.image;
    to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    api_.vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                              &to_copy);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {480, 272, 1};
    api_.vkCmdCopyBufferToImage(f.cmd, f.staging, f.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    auto to_read = to_copy;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    api_.vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                              1, &to_read);
    Layer layer;
    layer.set = f.set;
    record(f.cmd, index, &layer, 1);
    api_.vkEndCommandBuffer(f.cmd);
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    auto submit = make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &f.acquired;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &f.cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &rendered_[index];
    const VkResult r = c_.submit(submit, f.fence);
    if (!check(r, "vkQueueSubmit")) {
        lost_ = true;
        return false;
    }
    f.submitted = true;
    frame_ = (frame_ + 1) % frames_.size();
    return present(index);
}

} // namespace mhf::psp::vk
