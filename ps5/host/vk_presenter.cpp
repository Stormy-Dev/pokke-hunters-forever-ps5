// SPDX-License-Identifier: GPL-3.0-or-later
#include "vk_presenter.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mhf::ps5 {

Rect fit_rect(int src_w, int src_h, int dst_w, int dst_h) {
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return {};
    Rect r;
    // Width-limited unless that makes it too tall (compared in integers: src_w/src_h vs dst_w/dst_h).
    if (static_cast<long long>(dst_w) * src_h <= static_cast<long long>(dst_h) * src_w) {
        r.w = dst_w;
        r.h = static_cast<int>(static_cast<long long>(dst_w) * src_h / src_w);
    } else {
        r.h = dst_h;
        r.w = static_cast<int>(static_cast<long long>(dst_h) * src_w / src_h);
    }
    r.x = (dst_w - r.w) / 2;
    r.y = (dst_h - r.h) / 2;
    return r;
}

int choose_mode(const std::vector<ModeInfo> &modes, int want_w, int want_h, std::uint32_t want_mhz) {
    int best = -1;
    long long best_rate = 0, best_size = 0;
    for (std::size_t i = 0; i < modes.size(); ++i) {
        const auto &m = modes[i];
        const long long rate = std::llabs(static_cast<long long>(m.refresh_mhz) - static_cast<long long>(want_mhz)) / 100; // 0.1 Hz steps
        const long long size = std::llabs(static_cast<long long>(m.width) * m.height - static_cast<long long>(want_w) * want_h);
        if (best < 0 || rate < best_rate || (rate == best_rate && size < best_size)) {
            best = static_cast<int>(i);
            best_rate = rate;
            best_size = size;
        }
    }
    return best;
}

namespace {

constexpr int kSlots = 2; // frames in flight

// The Vulkan commands used, loaded through vkGetInstanceProcAddr / vkGetDeviceProcAddr (a title has no loader).
#define MHF_VK_INSTANCE_FUNCS(X)                                                                                       \
    X(vkDestroyInstance)                                                                                               \
    X(vkEnumeratePhysicalDevices)                                                                                      \
    X(vkGetPhysicalDeviceProperties)                                                                                   \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                        \
    X(vkGetPhysicalDeviceMemoryProperties)                                                                             \
    X(vkGetPhysicalDeviceFormatProperties)                                                                             \
    X(vkCreateDevice)                                                                                                  \
    X(vkGetDeviceProcAddr)
#define MHF_VK_DISPLAY_FUNCS(X)                                                                                        \
    X(vkDestroySurfaceKHR)                                                                                             \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)                                                                            \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                                                                       \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)                                                                            \
    X(vkGetPhysicalDeviceDisplayPropertiesKHR)                                                                         \
    X(vkGetPhysicalDeviceDisplayPlanePropertiesKHR)                                                                    \
    X(vkGetDisplayPlaneSupportedDisplaysKHR)                                                                           \
    X(vkGetDisplayModePropertiesKHR)                                                                                   \
    X(vkCreateDisplayPlaneSurfaceKHR)
#define MHF_VK_DEVICE_FUNCS(X)                                                                                         \
    X(vkDestroyDevice)                                                                                                 \
    X(vkGetDeviceQueue)                                                                                                \
    X(vkDeviceWaitIdle)                                                                                                \
    X(vkCreateCommandPool)                                                                                             \
    X(vkDestroyCommandPool)                                                                                            \
    X(vkAllocateCommandBuffers)                                                                                        \
    X(vkBeginCommandBuffer)                                                                                            \
    X(vkEndCommandBuffer)                                                                                              \
    X(vkResetCommandBuffer)                                                                                            \
    X(vkQueueSubmit)                                                                                                   \
    X(vkCreateFence)                                                                                                   \
    X(vkDestroyFence)                                                                                                  \
    X(vkWaitForFences)                                                                                                 \
    X(vkResetFences)                                                                                                   \
    X(vkCreateSemaphore)                                                                                               \
    X(vkDestroySemaphore)                                                                                              \
    X(vkCreateImage)                                                                                                   \
    X(vkDestroyImage)                                                                                                  \
    X(vkCreateBuffer)                                                                                                  \
    X(vkDestroyBuffer)                                                                                                 \
    X(vkGetImageMemoryRequirements)                                                                                    \
    X(vkGetBufferMemoryRequirements)                                                                                   \
    X(vkAllocateMemory)                                                                                                \
    X(vkFreeMemory)                                                                                                    \
    X(vkBindImageMemory)                                                                                               \
    X(vkBindBufferMemory)                                                                                              \
    X(vkMapMemory)                                                                                                     \
    X(vkCmdPipelineBarrier)                                                                                            \
    X(vkCmdCopyBufferToImage)                                                                                          \
    X(vkCmdCopyImageToBuffer)                                                                                          \
    X(vkCmdClearColorImage)                                                                                            \
    X(vkCmdBlitImage)
#define MHF_VK_SWAPCHAIN_FUNCS(X)                                                                                      \
    X(vkCreateSwapchainKHR)                                                                                            \
    X(vkDestroySwapchainKHR)                                                                                           \
    X(vkGetSwapchainImagesKHR)                                                                                         \
    X(vkAcquireNextImageKHR)                                                                                           \
    X(vkQueuePresentKHR)

#define MHF_VK_DECLARE(name) PFN_##name name{};

struct Fn {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr{};
    PFN_vkCreateInstance vkCreateInstance{};
    MHF_VK_INSTANCE_FUNCS(MHF_VK_DECLARE)
    MHF_VK_DISPLAY_FUNCS(MHF_VK_DECLARE)
    MHF_VK_DEVICE_FUNCS(MHF_VK_DECLARE)
    MHF_VK_SWAPCHAIN_FUNCS(MHF_VK_DECLARE)
};

const char *result_name(VkResult r) {
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    default: return "VkResult";
    }
}

struct Slot {
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkSemaphore acquired{};
    VkImage src{};
    VkDeviceMemory src_memory{};
    VkBuffer staging{};
    VkDeviceMemory staging_memory{};
    void *mapped{};
    int src_w{}, src_h{};
};

} // namespace

struct VkPresenter::Impl {
    Fn f;
    Log log;
    Options options;
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkPhysicalDeviceMemoryProperties memory_props{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t family{};
    VkSurfaceKHR surface{};
    VkSwapchainKHR swapchain{};
    std::vector<VkImage> images;
    std::vector<VkSemaphore> done; // per swapchain image
    VkFormat format{VK_FORMAT_B8G8R8A8_UNORM};
    VkExtent2D extent{};
    std::uint32_t refresh{};
    VkCommandPool pool{};
    std::array<Slot, kSlots> slots{};
    std::uint64_t frame{};
    VkFilter filter{VK_FILTER_LINEAR};
    // Offscreen target.
    VkImage target{};
    VkDeviceMemory target_memory{};
    bool lost{};

    void say(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        char line[512];
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(line, sizeof line, fmt, args);
        va_end(args);
        if (log) log(line);
    }

    bool check(VkResult r, const char *what) {
        if (r == VK_SUCCESS) return true;
        say("[vk] %s: %s (%d)", what, result_name(r), static_cast<int>(r));
        if (r == VK_ERROR_DEVICE_LOST) lost = true;
        return false;
    }

    int memory_type(std::uint32_t bits, VkMemoryPropertyFlags want) const {
        for (std::uint32_t i = 0; i < memory_props.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (memory_props.memoryTypes[i].propertyFlags & want) == want) return static_cast<int>(i);
        }
        return -1;
    }

    bool load_instance(PFN_vkGetInstanceProcAddr gipa) {
        f.vkGetInstanceProcAddr = gipa;
        f.vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
        if (!f.vkCreateInstance) {
            say("[vk] no vkCreateInstance");
            return false;
        }
        return true;
    }

    bool load_after_instance() {
        bool ok = true;
#define MHF_VK_LOAD_I(name)                                                                                            \
    f.name = reinterpret_cast<PFN_##name>(f.vkGetInstanceProcAddr(instance, #name));                                  \
    if (!f.name) {                                                                                                     \
        say("[vk] missing %s", #name);                                                                                 \
        ok = false;                                                                                                    \
    }
        MHF_VK_INSTANCE_FUNCS(MHF_VK_LOAD_I)
        if (options.display) {
            MHF_VK_DISPLAY_FUNCS(MHF_VK_LOAD_I)
        }
#undef MHF_VK_LOAD_I
        return ok;
    }

    bool load_after_device() {
        bool ok = true;
#define MHF_VK_LOAD_D(name)                                                                                            \
    f.name = reinterpret_cast<PFN_##name>(f.vkGetDeviceProcAddr(device, #name));                                      \
    if (!f.name) {                                                                                                     \
        say("[vk] missing %s", #name);                                                                                 \
        ok = false;                                                                                                    \
    }
        MHF_VK_DEVICE_FUNCS(MHF_VK_LOAD_D)
        if (options.display) {
            MHF_VK_SWAPCHAIN_FUNCS(MHF_VK_LOAD_D)
        }
#undef MHF_VK_LOAD_D
        return ok;
    }

    bool create_instance() {
        std::vector<const char *> ext;
        if (options.display) {
            ext.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
            ext.push_back(VK_KHR_DISPLAY_EXTENSION_NAME);
        }
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = options.app_name;
        app.pEngineName = "MHForever";
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        info.pApplicationInfo = &app;
        info.enabledExtensionCount = static_cast<std::uint32_t>(ext.size());
        info.ppEnabledExtensionNames = ext.data();
        return check(f.vkCreateInstance(&info, nullptr, &instance), "vkCreateInstance");
    }

    bool pick_device() {
        std::uint32_t count = 0;
        if (!check(f.vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices")) return false;
        if (count == 0) {
            say("[vk] no physical device");
            return false;
        }
        std::vector<VkPhysicalDevice> devices(count);
        f.vkEnumeratePhysicalDevices(instance, &count, devices.data());
        physical = devices[0];
        VkPhysicalDeviceProperties props{};
        f.vkGetPhysicalDeviceProperties(physical, &props);
        say("[vk] device: %s, Vulkan %u.%u.%u, driver 0x%x", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
            VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion);
        f.vkGetPhysicalDeviceMemoryProperties(physical, &memory_props);
        std::uint32_t families = 0;
        f.vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, nullptr);
        std::vector<VkQueueFamilyProperties> fam(families);
        f.vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, fam.data());
        for (std::uint32_t i = 0; i < families; ++i) {
            if (fam[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                family = i;
                return true;
            }
        }
        say("[vk] no graphics queue");
        return false;
    }

    bool create_display_surface() {
        std::uint32_t count = 0;
        if (!check(f.vkGetPhysicalDeviceDisplayPropertiesKHR(physical, &count, nullptr), "display properties")) return false;
        if (count == 0) {
            say("[vk] no display");
            return false;
        }
        std::vector<VkDisplayPropertiesKHR> displays(count);
        f.vkGetPhysicalDeviceDisplayPropertiesKHR(physical, &count, displays.data());
        const VkDisplayKHR display = displays[0].display;
        say("[vk] display: %s %ux%u", displays[0].displayName ? displays[0].displayName : "?",
            displays[0].physicalResolution.width, displays[0].physicalResolution.height);
        std::uint32_t mode_count = 0;
        f.vkGetDisplayModePropertiesKHR(physical, display, &mode_count, nullptr);
        if (mode_count == 0) {
            say("[vk] the display has no modes");
            return false;
        }
        std::vector<VkDisplayModePropertiesKHR> modes(mode_count);
        f.vkGetDisplayModePropertiesKHR(physical, display, &mode_count, modes.data());
        std::vector<ModeInfo> infos;
        for (const auto &m : modes) {
            const auto &p = m.parameters;
            say("[vk]   mode %ux%u @ %u mHz", p.visibleRegion.width, p.visibleRegion.height, p.refreshRate);
            infos.push_back({static_cast<int>(p.visibleRegion.width), static_cast<int>(p.visibleRegion.height), p.refreshRate});
        }
        const VkDisplayModePropertiesKHR *chosen = &modes[static_cast<std::size_t>(choose_mode(infos, options.target_w, options.target_h, options.want_mhz))];
        extent = chosen->parameters.visibleRegion;
        refresh = chosen->parameters.refreshRate;
        std::uint32_t plane_count = 0;
        f.vkGetPhysicalDeviceDisplayPlanePropertiesKHR(physical, &plane_count, nullptr);
        std::uint32_t plane = 0;
        for (std::uint32_t i = 0; i < plane_count; ++i) {
            std::uint32_t n = 0;
            f.vkGetDisplayPlaneSupportedDisplaysKHR(physical, i, &n, nullptr);
            std::vector<VkDisplayKHR> supported(n);
            f.vkGetDisplayPlaneSupportedDisplaysKHR(physical, i, &n, supported.data());
            if (std::find(supported.begin(), supported.end(), display) != supported.end()) {
                plane = i;
                break;
            }
        }
        VkDisplaySurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR};
        info.displayMode = chosen->displayMode;
        info.planeIndex = plane;
        info.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        info.globalAlpha = 1.0f;
        info.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
        info.imageExtent = extent;
        if (!check(f.vkCreateDisplayPlaneSurfaceKHR(instance, &info, nullptr, &surface), "vkCreateDisplayPlaneSurfaceKHR"))
            return false;
        say("[vk] surface %ux%u @ %u mHz on plane %u of %u", extent.width, extent.height, refresh, plane, plane_count);
        return true;
    }

    bool create_device() {
        if (options.display) {
            VkBool32 supported = VK_FALSE;
            f.vkGetPhysicalDeviceSurfaceSupportKHR(physical, family, surface, &supported);
            if (!supported) say("[vk] queue family %u does not report present support (trying anyway)", family);
        }
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        const char *ext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &q;
        info.enabledExtensionCount = options.display ? 1u : 0u;
        info.ppEnabledExtensionNames = ext;
        if (!check(f.vkCreateDevice(physical, &info, nullptr, &device), "vkCreateDevice")) return false;
        if (!load_after_device()) return false;
        f.vkGetDeviceQueue(device, family, 0, &queue);
        return true;
    }

    bool create_swapchain() {
        VkSurfaceCapabilitiesKHR caps{};
        if (!check(f.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps), "surface capabilities")) return false;
        std::uint32_t n = 0;
        f.vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(n);
        f.vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &n, formats.data());
        display_takes_hdr = std::any_of(formats.begin(), formats.end(), [](const VkSurfaceFormatKHR &s) { return s.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT; }) ? 1 : 0;
        if (formats.empty()) {
            say("[vk] the surface has no formats");
            return false;
        }
        VkSurfaceFormatKHR chosen = formats[0];
        for (const auto &fmt : formats) {
            if (fmt.format == VK_FORMAT_B8G8R8A8_UNORM) chosen = fmt;
        }
        format = chosen.format;
        if (caps.currentExtent.width != 0xFFFFFFFFu) extent = caps.currentExtent;
        if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
            say("[vk] the swapchain images cannot be transfer targets (usage 0x%x)", caps.supportedUsageFlags);
            return false;
        }
        std::uint32_t count = std::max(caps.minImageCount, 3u);
        if (caps.maxImageCount != 0) count = std::min(count, caps.maxImageCount);
        VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if ((caps.supportedCompositeAlpha & alpha) == 0) {
            for (std::uint32_t bit = 1; bit != 0 && bit <= caps.supportedCompositeAlpha; bit <<= 1) {
                if (caps.supportedCompositeAlpha & bit) {
                    alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(bit);
                    break;
                }
            }
        }
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.surface = surface;
        info.minImageCount = count;
        info.imageFormat = chosen.format;
        info.imageColorSpace = chosen.colorSpace;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = alpha;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        info.clipped = VK_TRUE;
        if (!check(f.vkCreateSwapchainKHR(device, &info, nullptr, &swapchain), "vkCreateSwapchainKHR")) return false;
        f.vkGetSwapchainImagesKHR(device, swapchain, &n, nullptr);
        images.resize(n);
        f.vkGetSwapchainImagesKHR(device, swapchain, &n, images.data());
        done.resize(n);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto &s : done) {
            if (!check(f.vkCreateSemaphore(device, &si, nullptr, &s), "vkCreateSemaphore")) return false;
        }
        say("[vk] swapchain: %u images %ux%u, format %d, FIFO", n, extent.width, extent.height, static_cast<int>(format));
        return true;
    }

    bool create_image(int w, int h, VkFormat fmt, VkImageUsageFlags usage, VkImage &image, VkDeviceMemory &memory) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = fmt;
        info.extent = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!check(f.vkCreateImage(device, &info, nullptr, &image), "vkCreateImage")) return false;
        VkMemoryRequirements req{};
        f.vkGetImageMemoryRequirements(device, image, &req);
        const int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type < 0) {
            say("[vk] no device-local memory for an image");
            return false;
        }
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = static_cast<std::uint32_t>(type);
        if (!check(f.vkAllocateMemory(device, &alloc, nullptr, &memory), "vkAllocateMemory (image)")) return false;
        return check(f.vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory");
    }

    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer &buffer, VkDeviceMemory &memory, void *&mapped) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (!check(f.vkCreateBuffer(device, &info, nullptr, &buffer), "vkCreateBuffer")) return false;
        VkMemoryRequirements req{};
        f.vkGetBufferMemoryRequirements(device, buffer, &req);
        const int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (type < 0) {
            say("[vk] no host-visible coherent memory");
            return false;
        }
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = static_cast<std::uint32_t>(type);
        if (!check(f.vkAllocateMemory(device, &alloc, nullptr, &memory), "vkAllocateMemory (buffer)")) return false;
        if (!check(f.vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory")) return false;
        return check(f.vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
    }

    void destroy_source(Slot &s) {
        if (s.src) f.vkDestroyImage(device, s.src, nullptr);
        if (s.src_memory) f.vkFreeMemory(device, s.src_memory, nullptr);
        if (s.staging) f.vkDestroyBuffer(device, s.staging, nullptr);
        if (s.staging_memory) f.vkFreeMemory(device, s.staging_memory, nullptr);
        s.src = {};
        s.src_memory = {};
        s.staging = {};
        s.staging_memory = {};
        s.mapped = nullptr;
        s.src_w = s.src_h = 0;
    }

    bool ensure_source(Slot &s, int w, int h) {
        if (s.src && s.src_w == w && s.src_h == h) return true;
        destroy_source(s);
        if (!create_image(w, h, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          s.src, s.src_memory))
            return false;
        if (!create_buffer(static_cast<VkDeviceSize>(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, s.staging,
                           s.staging_memory, s.mapped))
            return false;
        s.src_w = w;
        s.src_h = h;
        return true;
    }

    bool create_frames() {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pi.queueFamilyIndex = family;
        if (!check(f.vkCreateCommandPool(device, &pi, nullptr, &pool), "vkCreateCommandPool")) return false;
        for (auto &s : slots) {
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ai.commandPool = pool;
            ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ai.commandBufferCount = 1;
            if (!check(f.vkAllocateCommandBuffers(device, &ai, &s.cmd), "vkAllocateCommandBuffers")) return false;
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            if (!check(f.vkCreateFence(device, &fi, nullptr, &s.fence), "vkCreateFence")) return false;
            VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            if (options.display && !check(f.vkCreateSemaphore(device, &si, nullptr, &s.acquired), "vkCreateSemaphore"))
                return false;
        }
        // The blit's filter: linear only where the formats allow it.
        VkFormatProperties src{}, dst{};
        f.vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &src);
        f.vkGetPhysicalDeviceFormatProperties(physical, format, &dst);
        if ((src.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) == 0 ||
            (dst.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) == 0) {
            say("[vk] blit not supported (src 0x%x, dst 0x%x)", src.optimalTilingFeatures, dst.optimalTilingFeatures);
            return false;
        }
        const bool linear_ok = (src.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        filter = options.linear && linear_ok ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        return true;
    }

    static void barrier(const Fn &f, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                        VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                        VkPipelineStageFlags dst_stage) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = src_access;
        b.dstAccessMask = dst_access;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        f.vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    bool present(const std::uint32_t *pixels, int w, int h, int stride) {
        if (lost || w <= 0 || h <= 0) return false;
        Slot &s = slots[frame % kSlots];
        if (!check(f.vkWaitForFences(device, 1, &s.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences")) return false;
        if (!ensure_source(s, w, h)) return false;
        auto *dst = static_cast<std::uint32_t *>(s.mapped);
        for (int y = 0; y < h; ++y) std::memcpy(dst + static_cast<std::size_t>(y) * w, pixels + static_cast<std::size_t>(y) * stride, static_cast<std::size_t>(w) * 4);

        VkImage target_image = target;
        std::uint32_t index = 0;
        if (options.display) {
            const VkResult r = f.vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, s.acquired, VK_NULL_HANDLE, &index);
            if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
                check(r, "vkAcquireNextImageKHR");
                return !lost;
            }
            target_image = images[index];
        }
        f.vkResetFences(device, 1, &s.fence);
        f.vkResetCommandBuffer(s.cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        f.vkBeginCommandBuffer(s.cmd, &bi);
        const VkPipelineStageFlags T = VK_PIPELINE_STAGE_TRANSFER_BIT;
        barrier(f, s.cmd, s.src, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), 1};
        f.vkCmdCopyBufferToImage(s.cmd, s.staging, s.src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(f, s.cmd, s.src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, T, T);
        barrier(f, s.cmd, target_image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT, T, T);
        const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        f.vkCmdClearColorImage(s.cmd, target_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
        barrier(f, s.cmd, target_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, T, T);
        const Rect r = fit_rect(w, h, static_cast<int>(extent.width), static_cast<int>(extent.height));
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {w, h, 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[0] = {r.x, r.y, 0};
        blit.dstOffsets[1] = {r.x + r.w, r.y + r.h, 1};
        f.vkCmdBlitImage(s.cmd, s.src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target_image,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
        if (options.display) {
            barrier(f, s.cmd, target_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_TRANSFER_WRITE_BIT, 0, T, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        } else {
            barrier(f, s.cmd, target_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, T, T);
        }
        if (!check(f.vkEndCommandBuffer(s.cmd), "vkEndCommandBuffer")) return false;

        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &s.cmd;
        if (options.display) {
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &s.acquired;
            submit.pWaitDstStageMask = &T;
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &done[index];
        }
        if (!check(f.vkQueueSubmit(queue, 1, &submit, s.fence), "vkQueueSubmit")) return false;
        ++frame;
        if (options.display) {
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &done[index];
            pi.swapchainCount = 1;
            pi.pSwapchains = &swapchain;
            pi.pImageIndices = &index;
            const VkResult pr = f.vkQueuePresentKHR(queue, &pi);
            if (pr != VK_SUCCESS && pr != VK_SUBOPTIMAL_KHR) check(pr, "vkQueuePresentKHR");
        }
        return !lost;
    }

    std::vector<std::uint32_t> read_target() {
        std::vector<std::uint32_t> out;
        if (options.display || !target) return out;
        f.vkDeviceWaitIdle(device);
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        void *mapped = nullptr;
        const VkDeviceSize size = static_cast<VkDeviceSize>(extent.width) * extent.height * 4;
        if (!create_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, buffer, memory, mapped)) return out;
        Slot &s = slots[frame % kSlots];
        f.vkWaitForFences(device, 1, &s.fence, VK_TRUE, UINT64_MAX);
        f.vkResetFences(device, 1, &s.fence);
        f.vkResetCommandBuffer(s.cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        f.vkBeginCommandBuffer(s.cmd, &bi);
        if (frame == 0) {
            barrier(f, s.cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0,
                    VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        }
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {extent.width, extent.height, 1};
        f.vkCmdCopyImageToBuffer(s.cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
        f.vkEndCommandBuffer(s.cmd);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &s.cmd;
        if (check(f.vkQueueSubmit(queue, 1, &submit, s.fence), "vkQueueSubmit (read back)")) {
            f.vkWaitForFences(device, 1, &s.fence, VK_TRUE, UINT64_MAX);
            out.resize(static_cast<std::size_t>(extent.width) * extent.height);
            std::memcpy(out.data(), mapped, out.size() * 4);
        }
        f.vkDestroyBuffer(device, buffer, nullptr);
        f.vkFreeMemory(device, memory, nullptr);
        return out;
    }

    void close() {
        if (device) {
            f.vkDeviceWaitIdle(device);
            for (auto &s : slots) {
                destroy_source(s);
                if (s.fence) f.vkDestroyFence(device, s.fence, nullptr);
                if (s.acquired) f.vkDestroySemaphore(device, s.acquired, nullptr);
                s = {};
            }
            for (auto sem : done) f.vkDestroySemaphore(device, sem, nullptr);
            done.clear();
            if (pool) f.vkDestroyCommandPool(device, pool, nullptr);
            if (swapchain) f.vkDestroySwapchainKHR(device, swapchain, nullptr);
            if (target) f.vkDestroyImage(device, target, nullptr);
            if (target_memory) f.vkFreeMemory(device, target_memory, nullptr);
            f.vkDestroyDevice(device, nullptr);
        }
        if (surface) f.vkDestroySurfaceKHR(instance, surface, nullptr);
        if (instance) f.vkDestroyInstance(instance, nullptr);
        pool = {};
        swapchain = {};
        target = {};
        target_memory = {};
        device = {};
        surface = {};
        instance = {};
        images.clear();
    }
};

VkPresenter::VkPresenter() : impl_(std::make_unique<Impl>()) {}
VkPresenter::~VkPresenter() { close(); }

bool VkPresenter::open(PFN_vkGetInstanceProcAddr gipa, const Options &options, Log log) {
    Impl &m = *impl_;
    m.options = options;
    m.log = std::move(log);
    if (!m.load_instance(gipa) || !m.create_instance() || !m.load_after_instance() || !m.pick_device()) return false;
    if (options.display) {
        if (!m.create_display_surface() || !m.create_device() || !m.create_swapchain()) return false;
    } else {
        m.extent = {static_cast<std::uint32_t>(options.target_w), static_cast<std::uint32_t>(options.target_h)};
        m.format = VK_FORMAT_B8G8R8A8_UNORM;
        if (!m.create_device() ||
            !m.create_image(options.target_w, options.target_h, m.format,
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, m.target, m.target_memory))
            return false;
    }
    return m.create_frames();
}

bool VkPresenter::present(const std::uint32_t *abgr, int width, int height, int stride) {
    return impl_->device && impl_->present(abgr, width, height, stride);
}

void VkPresenter::close() { impl_->close(); }
int VkPresenter::target_width() const { return static_cast<int>(impl_->extent.width); }
int VkPresenter::target_height() const { return static_cast<int>(impl_->extent.height); }
std::uint32_t VkPresenter::refresh_millihertz() const { return impl_->refresh; }
std::vector<std::uint32_t> VkPresenter::read_target() { return impl_->read_target(); }

} // namespace mhf::ps5
