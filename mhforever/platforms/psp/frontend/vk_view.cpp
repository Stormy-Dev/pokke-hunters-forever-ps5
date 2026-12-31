#include "vk_view.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <utility>

namespace mhf::psp::vk {

namespace {

constexpr VkFormat kViewFormat = VK_FORMAT_R8G8B8A8_UNORM;

std::atomic<int> g_live_views{0};

} // namespace

ViewTarget::ViewTarget(Context &context, std::uint32_t width, std::uint32_t height)
    : c_(context), api_(context.api), dev_(context.device), extent_{width, height} {
    g_live_views.fetch_add(1, std::memory_order_relaxed);
}

int ViewTarget::live() { return g_live_views.load(std::memory_order_relaxed); }

std::unique_ptr<ViewTarget> ViewTarget::create(Context &context, std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0) return nullptr;
    std::unique_ptr<ViewTarget> v(new ViewTarget(context, width, height));
    if (!v->init()) {
        std::fprintf(stderr, "[vulkan] cannot make a %ux%u picture for split screen\n", width, height);
        return nullptr;
    }
    return v;
}

ViewTarget::~ViewTarget() {
    // Its renderer and the compositor are gone and waited for (see the header); only read() may still be in flight.
    if (read_fence_ != VK_NULL_HANDLE) {
        std::lock_guard lock(read_mutex_);
        api_.vkDestroyFence(dev_, read_fence_, nullptr);
    }
    if (read_buffer_ != VK_NULL_HANDLE) api_.vkDestroyBuffer(dev_, read_buffer_, nullptr);
    if (read_memory_ != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, read_memory_, nullptr);
    if (read_pool_ != VK_NULL_HANDLE) api_.vkDestroyCommandPool(dev_, read_pool_, nullptr);
    // show() waited for its own submit.
    if (show_fence_ != VK_NULL_HANDLE) api_.vkDestroyFence(dev_, show_fence_, nullptr);
    if (show_buffer_ != VK_NULL_HANDLE) api_.vkDestroyBuffer(dev_, show_buffer_, nullptr);
    if (show_memory_ != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, show_memory_, nullptr);
    if (show_pool_ != VK_NULL_HANDLE) api_.vkDestroyCommandPool(dev_, show_pool_, nullptr);
    for (Slot &s : images_) {
        if (s.framebuffer != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, s.framebuffer, nullptr);
        if (s.view != VK_NULL_HANDLE) api_.vkDestroyImageView(dev_, s.view, nullptr);
        if (s.image != VK_NULL_HANDLE) api_.vkDestroyImage(dev_, s.image, nullptr);
        if (s.memory != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, s.memory, nullptr);
    }
    pass_.destroy();
    g_live_views.fetch_sub(1, std::memory_order_relaxed);
}

bool ViewTarget::init() {
    // The slot is drawn anew from black: whatever read it before (the compositor's fragment shader, a copy) is waited
    // for. The pass ends with the picture ready for the reads submitted after it.
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    if (!pass_.init(c_, kViewFormat, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, deps, 2)) return false;
    for (Slot &s : images_) {
        auto image = make<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = kViewFormat;
        image.extent = {extent_.width, extent_.height, 1};
        image.mipLevels = 1;
        image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      VK_IMAGE_USAGE_TRANSFER_DST_BIT; // show()
        image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!check(api_.vkCreateImage(dev_, &image, nullptr, &s.image), "vkCreateImage (view)")) return false;
        VkMemoryRequirements req{};
        api_.vkGetImageMemoryRequirements(dev_, s.image, &req);
        auto mem = make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mem.allocationSize = req.size;
        mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mem.memoryTypeIndex == UINT32_MAX) mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, 0);
        if (!check(api_.vkAllocateMemory(dev_, &mem, nullptr, &s.memory), "vkAllocateMemory (view)")) return false;
        api_.vkBindImageMemory(dev_, s.image, s.memory, 0);
        auto view = make<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = s.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = kViewFormat;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (!check(api_.vkCreateImageView(dev_, &view, nullptr, &s.view), "vkCreateImageView (view)")) return false;
        auto fb = make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fb.renderPass = pass_.pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &s.view;
        fb.width = extent_.width;
        fb.height = extent_.height;
        fb.layers = 1;
        if (!check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &s.framebuffer), "vkCreateFramebuffer (view)")) return false;
    }
    return true;
}

bool ViewTarget::acquire(VkSemaphore, std::uint32_t &index) {
    const int slot = slots_.acquire();
    if (slot < 0) return false;
    index = static_cast<std::uint32_t>(slot);
    return true;
}

void ViewTarget::record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) {
    images_[index].glow = c_.hdr;
    pass_.record(cmd, images_[index].framebuffer, extent_, layers, count);
}

bool ViewTarget::present(std::uint32_t index) {
    slots_.publish(static_cast<int>(index), PictureSlots::Clock::now(), std::exchange(meant_, {}));
    std::lock_guard lock(listener_mutex_);
    if (listener_) listener_();
    return true;
}

void ViewTarget::set_listener(std::function<void()> listener) {
    std::lock_guard lock(listener_mutex_);
    listener_ = std::move(listener);
}

ViewTarget::Picture ViewTarget::picture(const PictureSlots::Latched &l) const {
    Picture p;
    if (l.slot < 0) return p;
    p.slot = l.slot;
    p.serial = l.serial;
    p.published = l.published;
    p.image = images_[static_cast<std::size_t>(l.slot)].image;
    p.view = images_[static_cast<std::size_t>(l.slot)].view;
    p.glow = images_[static_cast<std::size_t>(l.slot)].glow;
    return p;
}

bool ViewTarget::prepare_show() {
    auto pool = make<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = c_.queue_family;
    if (!check(api_.vkCreateCommandPool(dev_, &pool, nullptr, &show_pool_), "vkCreateCommandPool")) return false;
    auto alloc = make<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    alloc.commandPool = show_pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    if (!check(api_.vkAllocateCommandBuffers(dev_, &alloc, &show_cmd_), "vkAllocateCommandBuffers")) return false;
    auto fence = make<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    if (!check(api_.vkCreateFence(dev_, &fence, nullptr, &show_fence_), "vkCreateFence")) return false;
    auto info = make<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    info.size = static_cast<VkDeviceSize>(extent_.width) * extent_.height * 4u;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!check(api_.vkCreateBuffer(dev_, &info, nullptr, &show_buffer_), "vkCreateBuffer")) return false;
    VkMemoryRequirements req{};
    api_.vkGetBufferMemoryRequirements(dev_, show_buffer_, &req);
    auto mem = make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    mem.allocationSize = req.size;
    mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mem.memoryTypeIndex == UINT32_MAX || !check(api_.vkAllocateMemory(dev_, &mem, nullptr, &show_memory_), "vkAllocateMemory")) {
        return false;
    }
    api_.vkBindBufferMemory(dev_, show_buffer_, show_memory_, 0);
    return check(api_.vkMapMemory(dev_, show_memory_, 0, VK_WHOLE_SIZE, 0, &show_mapped_), "vkMapMemory");
}

bool ViewTarget::show(const std::uint32_t *pixels, int width, int height, int stride) {
    std::lock_guard lock(show_mutex_);
    if (show_mapped_ == nullptr && !prepare_show()) return false;
    const int slot = slots_.acquire();
    if (slot < 0) return false;
    const auto w = static_cast<std::uint32_t>(std::clamp(width, 0, static_cast<int>(extent_.width)));
    const auto h = static_cast<std::uint32_t>(std::clamp(height, 0, static_cast<int>(extent_.height)));
    auto *out = static_cast<std::uint32_t *>(show_mapped_);
    std::memset(out, 0, static_cast<std::size_t>(extent_.width) * extent_.height * 4u);
    for (std::uint32_t y = 0; y < h; ++y) {
        std::memcpy(out + static_cast<std::size_t>(y) * extent_.width, pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
                    static_cast<std::size_t>(w) * 4u);
    }
    const VkImage image = images_[static_cast<std::size_t>(slot)].image;
    images_[static_cast<std::size_t>(slot)].glow = false; // its alpha is anything
    api_.vkResetCommandBuffer(show_cmd_, 0);
    auto begin = make<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    api_.vkBeginCommandBuffer(show_cmd_, &begin);
    // As the presentation pass: whatever read the slot before (the compositor, a copy) is waited for, all of it is
    // written again, and it ends ready for the reads submitted after it.
    auto to_copy = make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    to_copy.srcAccessMask = 0;
    to_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_copy.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_copy.srcQueueFamilyIndex = to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.image = image;
    to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    api_.vkCmdPipelineBarrier(show_cmd_, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_copy);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {extent_.width, extent_.height, 1};
    api_.vkCmdCopyBufferToImage(show_cmd_, show_buffer_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    auto to_read = to_copy;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    api_.vkCmdPipelineBarrier(show_cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                              &to_read);
    api_.vkEndCommandBuffer(show_cmd_);
    auto submit = make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &show_cmd_;
    api_.vkResetFences(dev_, 1, &show_fence_);
    if (!check(c_.submit(submit, show_fence_), "vkQueueSubmit")) return false; // not published: taken again next time
    api_.vkWaitForFences(dev_, 1, &show_fence_, VK_TRUE, UINT64_MAX);
    return present(static_cast<std::uint32_t>(slot));
}

bool ViewTarget::read(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    std::lock_guard lock(read_mutex_);
    if (read_pool_ == VK_NULL_HANDLE) {
        auto pool = make<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = c_.queue_family;
        if (!check(api_.vkCreateCommandPool(dev_, &pool, nullptr, &read_pool_), "vkCreateCommandPool")) return false;
        auto alloc = make<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        alloc.commandPool = read_pool_;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        if (!check(api_.vkAllocateCommandBuffers(dev_, &alloc, &read_cmd_), "vkAllocateCommandBuffers")) return false;
        auto fence = make<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        if (!check(api_.vkCreateFence(dev_, &fence, nullptr, &read_fence_), "vkCreateFence")) return false;
        auto info = make<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        info.size = static_cast<VkDeviceSize>(extent_.width) * extent_.height * 4u;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (!check(api_.vkCreateBuffer(dev_, &info, nullptr, &read_buffer_), "vkCreateBuffer")) return false;
        VkMemoryRequirements req{};
        api_.vkGetBufferMemoryRequirements(dev_, read_buffer_, &req);
        auto mem = make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        mem.allocationSize = req.size;
        mem.memoryTypeIndex = c_.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                             VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (mem.memoryTypeIndex == UINT32_MAX || !check(api_.vkAllocateMemory(dev_, &mem, nullptr, &read_memory_), "vkAllocateMemory")) {
            return false;
        }
        api_.vkBindBufferMemory(dev_, read_buffer_, read_memory_, 0);
        if (!check(api_.vkMapMemory(dev_, read_memory_, 0, VK_WHOLE_SIZE, 0, &read_mapped_), "vkMapMemory")) return false;
    }
    const Picture p = latch();
    if (p.slot < 0) return false;
    api_.vkResetCommandBuffer(read_cmd_, 0);
    auto begin = make<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    api_.vkBeginCommandBuffer(read_cmd_, &begin);
    auto to_copy = make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    to_copy.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    to_copy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    to_copy.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_copy.srcQueueFamilyIndex = to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.image = p.image;
    to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    api_.vkCmdPipelineBarrier(read_cmd_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_copy);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {extent_.width, extent_.height, 1};
    api_.vkCmdCopyImageToBuffer(read_cmd_, p.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, read_buffer_, 1, &copy);
    auto back = to_copy;
    back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    back.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    back.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    api_.vkCmdPipelineBarrier(read_cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                              nullptr, 1, &back);
    auto host = make<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    api_.vkCmdPipelineBarrier(read_cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0,
                              nullptr);
    api_.vkEndCommandBuffer(read_cmd_);
    auto submit = make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &read_cmd_;
    api_.vkResetFences(dev_, 1, &read_fence_);
    const bool ok = check(c_.submit(submit, read_fence_), "vkQueueSubmit");
    if (ok) api_.vkWaitForFences(dev_, 1, &read_fence_, VK_TRUE, UINT64_MAX);
    release(p.slot);
    if (!ok) return false;
    width = extent_.width;
    height = extent_.height;
    rgba.resize(static_cast<std::size_t>(width) * height);
    std::memcpy(rgba.data(), read_mapped_, rgba.size() * 4u);
    return true;
}

bool wait_for_queue(Context &context) {
    const Api &api = context.api;
    VkFence fence{};
    auto info = make<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    if (!check(api.vkCreateFence(context.device, &info, nullptr, &fence), "vkCreateFence")) return false;
    auto submit = make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    const bool ok = check(context.submit(submit, fence), "vkQueueSubmit (wait)") &&
                    api.vkWaitForFences(context.device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    api.vkDestroyFence(context.device, fence, nullptr);
    return ok;
}

// ---- ViewSwitch

void ViewSwitch::set(ViewTarget *view) {
    std::lock_guard lock(mutex_);
    current_ = view;
}

ViewTarget *ViewSwitch::current() const {
    std::lock_guard lock(mutex_);
    return current_;
}

bool ViewSwitch::uses(const ViewTarget *view) const {
    std::lock_guard lock(mutex_);
    return view != nullptr && (current_ == view || drawing_ == view);
}

bool ViewSwitch::drawn() const {
    std::lock_guard lock(mutex_);
    return drawn_;
}

void ViewSwitch::reset() {
    std::lock_guard lock(mutex_);
    drawn_ = false;
}

bool ViewSwitch::show(const std::uint32_t *pixels, int width, int height, int stride) {
    std::lock_guard lock(mutex_); // a renderer's first acquire waits for it
    return !drawn_ && current_ != nullptr && current_->show(pixels, width, height, stride);
}

VkDescriptorSetLayout ViewSwitch::set_layout() const {
    std::lock_guard lock(mutex_);
    return current_ != nullptr ? current_->set_layout() : VK_NULL_HANDLE;
}

VkSampler ViewSwitch::sampler(bool linear) const {
    std::lock_guard lock(mutex_);
    return current_ != nullptr ? current_->sampler(linear) : VK_NULL_HANDLE;
}

VkExtent2D ViewSwitch::extent() const {
    std::lock_guard lock(mutex_);
    const ViewTarget *v = drawing_ != nullptr ? drawing_ : current_;
    return v != nullptr ? v->extent() : VkExtent2D{0, 0};
}

bool ViewSwitch::acquire(VkSemaphore acquired, std::uint32_t &index) {
    std::lock_guard lock(mutex_);
    drawn_ = true;
    drawing_ = current_;
    if (drawing_ != nullptr && drawing_->acquire(acquired, index)) return true;
    drawing_ = nullptr;
    return false;
}

void ViewSwitch::record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) {
    ViewTarget *view = nullptr;
    {
        std::lock_guard lock(mutex_);
        view = drawing_;
    }
    if (view != nullptr) view->record(cmd, index, layers, count);
}

void ViewSwitch::meant(std::chrono::steady_clock::time_point when) {
    std::lock_guard lock(mutex_);
    if (drawing_ != nullptr) drawing_->meant(when);
}

bool ViewSwitch::present(std::uint32_t index) {
    ViewTarget *view = nullptr;
    {
        std::lock_guard lock(mutex_);
        view = drawing_;
    }
    // Published before it counts as no longer used: the shell may destroy it once uses() is false.
    const bool ok = view != nullptr && view->present(index);
    std::lock_guard lock(mutex_);
    drawing_ = nullptr;
    return ok;
}

} // namespace mhf::psp::vk
