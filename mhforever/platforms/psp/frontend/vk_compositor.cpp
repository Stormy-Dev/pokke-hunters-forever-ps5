#include "vk_compositor.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>

namespace mhf::psp::vk {

std::unique_ptr<Compositor> Compositor::create(Context &context, PictureTarget &target, Scene scene, Options options) {
    if (scene.views.empty() || scene.views.size() > 4) return nullptr;
    std::unique_ptr<Compositor> c(new Compositor(context, target, std::move(scene), options));
    if (!c->init()) {
        std::fprintf(stderr, "[vulkan] the split screen compositor could not start\n");
        return nullptr;
    }
    return c;
}

Compositor::~Compositor() {
    stop();
    if (descriptor_pool_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorPool(dev_, descriptor_pool_, nullptr);
    if (acquired_ != VK_NULL_HANDLE) api_.vkDestroySemaphore(dev_, acquired_, nullptr);
    if (fence_ != VK_NULL_HANDLE) api_.vkDestroyFence(dev_, fence_, nullptr);
    if (pool_ != VK_NULL_HANDLE) api_.vkDestroyCommandPool(dev_, pool_, nullptr);
}

bool Compositor::init() {
    auto pool = make<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = c_.queue_family;
    if (!check(api_.vkCreateCommandPool(dev_, &pool, nullptr, &pool_), "vkCreateCommandPool")) return false;
    auto alloc = make<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    alloc.commandPool = pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    if (!check(api_.vkAllocateCommandBuffers(dev_, &alloc, &cmd_), "vkAllocateCommandBuffers")) return false;
    auto fence = make<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    if (!check(api_.vkCreateFence(dev_, &fence, nullptr, &fence_), "vkCreateFence")) return false;
    auto sem = make<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    if (!check(api_.vkCreateSemaphore(dev_, &sem, nullptr, &acquired_), "vkCreateSemaphore")) return false;
    constexpr std::uint32_t kSets = 8; // a picture's: four players, the panel, the hint
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSets};
    auto dp = make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    dp.maxSets = kSets;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &size;
    return check(api_.vkCreateDescriptorPool(dev_, &dp, nullptr, &descriptor_pool_), "vkCreateDescriptorPool");
}

ViewRect Compositor::view_rect(int views, int k, int width, int height, const Options &options) {
    const std::vector<ViewRect> rects = split_layout(views, width, height, options.side_by_side);
    if (k < 0 || k >= static_cast<int>(rects.size())) return {};
    const ViewRect &rect = rects[static_cast<std::size_t>(k)];
    return rects.size() > 1 ? inset(rect, options.border) : rect;
}

VkDescriptorSet Compositor::descriptor(VkImageView view) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    const VkDescriptorSetLayout layout = target_.set_layout();
    auto alloc = make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    alloc.descriptorPool = descriptor_pool_;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &layout;
    if (!check(api_.vkAllocateDescriptorSets(dev_, &alloc, &set), "vkAllocateDescriptorSets")) return VK_NULL_HANDLE;
    VkDescriptorImageInfo image{target_.sampler(true), view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto write = make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    api_.vkUpdateDescriptorSets(dev_, 1, &write, 0, nullptr);
    return set;
}

void Compositor::finish_last() {
    if (submitted_) {
        api_.vkWaitForFences(dev_, 1, &fence_, VK_TRUE, UINT64_MAX);
        submitted_ = false;
    }
    for (const Held &h : held_) h.view->release(h.slot);
    held_.clear();
}

void Compositor::listen(const Scene &scene, bool on) {
    for (ViewTarget *v : {scene.panel, scene.hint}) {
        if (v != nullptr) v->set_listener(nullptr); // drawn now and then: the 100 ms wake shows them
    }
    for (ViewTarget *v : scene.views) {
        if (!on) {
            v->set_listener(nullptr);
            continue;
        }
        v->set_listener([this] {
            {
                std::lock_guard lock(mutex_);
                news_ = true;
            }
            wake_.notify_one();
        });
    }
}

void Compositor::take_scene() {
    std::optional<Scene> next;
    std::uint64_t asked = 0;
    {
        std::lock_guard lock(mutex_);
        if (!pending_) return;
        next.swap(pending_);
        asked = asked_;
    }
    const bool on = running_.load();
    listen(scene_, false);
    scene_ = std::move(*next);
    listen(scene_, on);
    {
        std::lock_guard lock(mutex_);
        taken_ = asked;
    }
    scene_taken_.notify_all();
}

void Compositor::set_scene(Scene scene) {
    {
        std::lock_guard lock(mutex_);
        pending_ = std::move(scene);
        ++asked_;
        news_ = true;
    }
    if (!running_.load()) {
        finish_last();
        take_scene();
        return;
    }
    wake_.notify_one();
}

bool Compositor::wait_scene(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return scene_taken_.wait_for(lock, timeout, [this] { return taken_ >= asked_; });
}

bool Compositor::compose() {
    const auto start = std::chrono::steady_clock::now();
    struct Timed {
        Compositor &c;
        std::chrono::steady_clock::time_point start;
        ~Timed() {
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
            c.compose_us_.store(c.compose_us_.load(std::memory_order_relaxed) + us, std::memory_order_relaxed);
            if (us > c.longest_us_.load(std::memory_order_relaxed)) c.longest_us_.store(us, std::memory_order_relaxed);
        }
    } timed{*this, start};
    finish_last();
    take_scene();
    api_.vkResetDescriptorPool(dev_, descriptor_pool_, 0);
    std::uint32_t index = 0;
    if (!target_.acquire(acquired_, index)) return false;
    const VkExtent2D extent = target_.extent();
    const int width = static_cast<int>(extent.width), height = static_cast<int>(extent.height);
    const int n = static_cast<int>(scene_.views.size());
    const std::vector<ViewRect> rects = split_layout(n, width, height, options_.side_by_side);

    api_.vkResetCommandBuffer(cmd_, 0);
    auto begin = make<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    api_.vkBeginCommandBuffer(cmd_, &begin);
    // Its renderer's pass made a picture ready for sampling; this says so once more for the reads that follow (and covers
    // a test's copy out of it).
    const auto ready = [this](VkImage image) {
        auto barrier = make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        api_.vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    };
    std::array<PictureLayer, 12> layers{};
    std::size_t count = 0;
    // A picture in `rect` (a border around it when there are several), letterboxed to fill what is inside it.
    const auto place = [&](ViewTarget *view, const ViewRect &rect, bool bordered) {
        const ViewTarget::Picture picture = view->latch();
        if (picture.slot >= 0) held_.push_back({view, picture.slot});
        ViewRect inner = rect;
        if (bordered && options_.border > 0) {
            PictureLayer &border = layers[count++];
            border.fill = true;
            border.area = {{rect.x, rect.y}, {static_cast<std::uint32_t>(rect.width), static_cast<std::uint32_t>(rect.height)}};
            for (int i = 0; i < 4; ++i) border.color[i] = options_.border_color[i];
            inner = inset(rect, options_.border);
        }
        if (picture.slot < 0 || inner.width <= 0 || inner.height <= 0) return;
        ready(picture.image);
        PictureLayer &layer = layers[count++];
        layer.set = descriptor(picture.view);
        layer.area = {{inner.x, inner.y}, {static_cast<std::uint32_t>(inner.width), static_cast<std::uint32_t>(inner.height)}};
        layer.aspect = static_cast<float>(inner.width) / static_cast<float>(inner.height); // fills it: the view letterboxed
    };
    for (int k = 0; k < n; ++k) place(scene_.views[static_cast<std::size_t>(k)], rects[static_cast<std::size_t>(k)], n > 1);
    if (n == 3 && scene_.panel != nullptr) place(scene_.panel, split_status_panel(3, width, height), true);
    if (scene_.hint != nullptr) {
        const ViewTarget::Picture picture = scene_.hint->latch();
        if (picture.slot >= 0) {
            held_.push_back({scene_.hint, picture.slot});
            const VkExtent2D e = scene_.hint->extent();
            const int w = std::min(static_cast<int>(e.width), width), h = std::min(static_cast<int>(e.height), height);
            if (w > 0 && h > 0) {
                ready(picture.image);
                PictureLayer &layer = layers[count++];
                layer.set = descriptor(picture.view);
                layer.area = {{width - w, 0}, {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h)}};
                layer.aspect = static_cast<float>(w) / static_cast<float>(h);
                layer.alpha = 1.0f; // premultiplied, over the players' pictures
            }
        }
    }
    target_.record(cmd_, index, layers.data(), count);
    api_.vkEndCommandBuffer(cmd_);

    const VkSemaphore rendered = target_.rendered(index);
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    auto submit = make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    if (rendered != VK_NULL_HANDLE) {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired_;
        submit.pWaitDstStageMask = &wait_stage;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &rendered;
    }
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd_;
    api_.vkResetFences(dev_, 1, &fence_);
    if (!check(c_.submit(submit, fence_), "vkQueueSubmit (compositor)")) {
        finish_last(); // nothing was submitted that reads them
        return false;
    }
    submitted_ = true;
    pictures_.fetch_add(1, std::memory_order_relaxed);
    if (present_late_hook != nullptr && meant_ != std::chrono::steady_clock::time_point{}) {
        // Not when the waits for the GPU and for an image were over: those differ from picture to picture.
        const auto late = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - meant_).count();
        present_late_hook(static_cast<std::uint64_t>(std::max<std::int64_t>(late, 0)));
    }
    return target_.present(index);
}

void Compositor::start() {
    if (thread_.joinable()) return;
    {
        std::lock_guard lock(mutex_);
        stop_ = false;
        news_ = true;
    }
    running_ = true;
    listen(scene_, true);
    thread_ = std::thread([this] { run(); });
}

void Compositor::run() {
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(100), [this] { return stop_ || news_; });
            if (stop_) return;
            // Four players' pictures come at four moments of every period. One for each was up to four whole pictures
            // where the display shows one: the rest were drawn for nothing, and which of them showed changed all the time.
            const std::chrono::nanoseconds period(display_period_hook != nullptr ? display_period_hook() : 0u);
            if (period.count() > 0) {
                wake_.wait_until(lock, due_, [this] { return stop_; });
                if (stop_) return;
                const auto now = std::chrono::steady_clock::now();
                meant_ = now - due_ < period ? due_ : now;
                due_ = now - due_ < period ? due_ + period : now + period; // evenly, unless it fell behind
            }
            news_ = false;
        }
        compose();
    }
}

void Compositor::stop() {
    if (thread_.joinable()) {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_one();
        thread_.join();
    }
    running_ = false;
    finish_last();
    take_scene(); // a scene asked for meanwhile counts as taken: nothing is held
    listen(scene_, false); // no renderer calls into it any more
}

} // namespace mhf::psp::vk
