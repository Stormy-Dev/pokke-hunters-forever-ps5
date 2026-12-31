/* SPDX-License-Identifier: GPL-3.0-or-later
 * The driver's HDR10 swapchains on RADV's host model (run.sh beside this file): what is offered, that frames are flipped
 * through a set of their own, and that SDR still works after it. Built on PS5_Vulkan's test_videoout_swapchain.c, whose
 * swapchains take the format chosen here. Argument: "hdr" when the title declares HDR and the display takes it, else "sdr". */
#include <stdbool.h>
#include <stdio.h>
#include <time.h>
#include <vulkan/vulkan.h>

static VkFormat chosen_format = VK_FORMAT_B8G8R8A8_UNORM;
static VkColorSpaceKHR chosen_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
#define VK_FORMAT_B8G8R8A8_UNORM chosen_format
#define VK_COLOR_SPACE_SRGB_NONLINEAR_KHR chosen_space
/* At a pace the display keeps up with: the driver leaves out a picture that a newer one overtakes. */
static VkResult paced_present(VkQueue queue, const VkPresentInfoKHR *info)
{
    const VkResult r = vkQueuePresentKHR(queue, info);
    const struct timespec pause = {0, 30 * 1000 * 1000};
    nanosleep(&pause, NULL);
    return r;
}
#define vkQueuePresentKHR paced_present
#define main swapchain_sizes_main
#include "test_videoout_swapchain.c"
#undef main
#undef vkQueuePresentKHR
#undef VK_FORMAT_B8G8R8A8_UNORM
#undef VK_COLOR_SPACE_SRGB_NONLINEAR_KHR

#define EXPECT(what)                                                                               \
    do                                                                                             \
    {                                                                                              \
        if (!(what))                                                                               \
        {                                                                                          \
            fprintf(stderr, "%s:%d: not so: %s\n", __FILE__, __LINE__, #what);                     \
            exit(EXIT_FAILURE);                                                                    \
        }                                                                                          \
    } while (0)

int main(int argc, char **argv)
{
    const bool hdr = argc > 1 && strcmp(argv[1], "hdr") == 0;
    struct context c;
    memset(&c, 0, sizeof(c));
    make_context(&c);

    VkSurfaceFormatKHR formats[8];
    uint32_t count = 8;
    CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical, c.surface, &count, formats));
    EXPECT(count == (hdr ? 3u : 2u));
    EXPECT(formats[0].format == VK_FORMAT_B8G8R8A8_UNORM && formats[0].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
    EXPECT(formats[1].format == VK_FORMAT_B8G8R8A8_SRGB && formats[1].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
    if (hdr)
        EXPECT(formats[2].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && formats[2].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT);

    chosen_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    chosen_space = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    if (hdr)
    {
        swapchain = present_at(&c, 3840, 2160, VK_NULL_HANDLE);
    }
    else
    {
        /* Asked for all the same, it is refused and SDR goes on. */
        const VkSwapchainCreateInfoKHR info = {
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = c.surface,
            .minImageCount = 3,
            .imageFormat = chosen_format,
            .imageColorSpace = chosen_space,
            .imageExtent = {3840, 2160},
            .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
            .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        };
        EXPECT(vkCreateSwapchainKHR(c.device, &info, NULL, &swapchain) != VK_SUCCESS);
        swapchain = VK_NULL_HANDLE;
    }
    chosen_format = VK_FORMAT_B8G8R8A8_UNORM;
    chosen_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    swapchain = present_at(&c, 3840, 2160, swapchain);
    vkDestroySwapchainKHR(c.device, swapchain, NULL);

    vkDestroyCommandPool(c.device, c.pool, NULL);
    vkDestroyDevice(c.device, NULL);
    vkDestroySurfaceKHR(c.instance, c.surface, NULL);
    vkDestroyInstance(c.instance, NULL);
    printf("test_videoout_hdr %s: pass\n", hdr ? "hdr" : "sdr");
    return EXIT_SUCCESS;
}
