// SPDX-License-Identifier: GPL-3.0-or-later
// The console's display as n2den's Vulkan surface: RADV's VK_KHR_display exposes one display with one plane, and a
// display-plane surface on it takes the place of a window. Adapted from EglantinePS5's headless/vulkan_surface.cpp
// (blackbearreloaded/ProsperoEden, GPL-3.0-or-later), which does the same for Eden's renderer on the same driver.
// The 60 Hz mode is taken (Kirby paces itself at 60); the driver lists 120 Hz first when the output offers it.
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

VkSurfaceKHR CreatePs5DisplaySurface(const vk::Instance& instance) {
    const auto& dispatch = instance.Dispatch();
    const auto proc = [&](const char* name) {
        auto function = dispatch.vkGetInstanceProcAddr(*instance, name);
        if (!function) {
            std::fprintf(stderr, "[n2den] PS5 display: %s is missing\n", name);
            throw vk::Exception(VK_ERROR_EXTENSION_NOT_PRESENT);
        }
        return function;
    };
    const auto check = [](VkResult result, const char* what) {
        if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
            std::fprintf(stderr, "[n2den] PS5 display: %s failed (%d)\n", what, static_cast<int>(result));
            throw vk::Exception(result);
        }
    };
    uint32_t count = 1;
    VkPhysicalDevice physical{};
    check(reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(proc("vkEnumeratePhysicalDevices"))(*instance, &count,
                                                                                                 &physical),
          "vkEnumeratePhysicalDevices");
    VkDisplayPropertiesKHR display{};
    count = 1;
    check(reinterpret_cast<PFN_vkGetPhysicalDeviceDisplayPropertiesKHR>(
              proc("vkGetPhysicalDeviceDisplayPropertiesKHR"))(physical, &count, &display),
          "vkGetPhysicalDeviceDisplayPropertiesKHR");
    if (count == 0) {
        std::fprintf(stderr, "[n2den] PS5 display: the driver lists no display\n");
        throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
    }
    const auto get_modes =
        reinterpret_cast<PFN_vkGetDisplayModePropertiesKHR>(proc("vkGetDisplayModePropertiesKHR"));
    count = 0;
    check(get_modes(physical, display.display, &count, nullptr), "vkGetDisplayModePropertiesKHR");
    std::vector<VkDisplayModePropertiesKHR> modes(count);
    check(get_modes(physical, display.display, &count, modes.data()), "vkGetDisplayModePropertiesKHR");
    modes.resize(count);
    if (modes.empty()) {
        std::fprintf(stderr, "[n2den] PS5 display: the display has no mode\n");
        throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
    }
    // The output height asked for (NXRT_PS5_OUTPUT, default 1080: a quarter of 4K's pixels to present and upscale into,
    // and memory the game needs); the 60 Hz mode of that height when the driver lists one, else the first 60 Hz mode.
    unsigned want = 1080;
    if (const char* v = std::getenv("NXRT_PS5_OUTPUT"); v && *v) want = static_cast<unsigned>(std::strtoul(v, nullptr, 10));
    for (const auto& candidate : modes)
        std::fprintf(stderr, "[n2den] PS5 display: mode %ux%u at %.2f Hz\n", candidate.parameters.visibleRegion.width,
                     candidate.parameters.visibleRegion.height, candidate.parameters.refreshRate / 1000.0);
    VkDisplayModePropertiesKHR mode = modes.front();
    bool found = false;
    for (const auto& candidate : modes) {
        if (candidate.parameters.refreshRate < 119000 && candidate.parameters.visibleRegion.height == want) {
            mode = candidate;
            found = true;
            break;
        }
    }
    for (const auto& candidate : modes) {
        if (found) break;
        if (candidate.parameters.refreshRate < 119000) {   // millihertz: the 60 Hz mode
            mode = candidate;
            break;
        }
    }
    std::fprintf(stderr, "[n2den] PS5 display: %zu mode(s), using %ux%u at %.2f Hz\n", modes.size(),
                 mode.parameters.visibleRegion.width, mode.parameters.visibleRegion.height,
                 mode.parameters.refreshRate / 1000.0);
    const VkDisplaySurfaceCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
        .pNext = nullptr,
        .flags = 0,
        .displayMode = mode.displayMode,
        .planeIndex = 0,
        .planeStackIndex = 0,
        .transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .globalAlpha = 1.0f,
        .alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR,
        .imageExtent = mode.parameters.visibleRegion,
    };
    VkSurfaceKHR surface{};
    check(reinterpret_cast<PFN_vkCreateDisplayPlaneSurfaceKHR>(proc("vkCreateDisplayPlaneSurfaceKHR"))(
              *instance, &info, nullptr, &surface),
          "vkCreateDisplayPlaneSurfaceKHR");
    return surface;
}

}  // namespace Vulkan
