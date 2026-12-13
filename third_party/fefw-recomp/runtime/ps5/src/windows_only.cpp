// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: what the sources left out of the PS5 build (ps5/CMakeLists.txt) defined, answered the way a PC
// without the feature is answered: no XAudio2 device, no Media Foundation, no DLSS or frame generation (Streamline),
// no Windows HDR query, no album encoder. Two answers are the console's own: streamline_preinit hands vk_device.cpp
// RADV's loader function (the title links RADV; there is no Vulkan loader to find), and the album service is a stub.
#include <memory>
#include <string>
#include <vector>

#include "extras/framegen.h"
#include "extras/temporal.h"
#include "extras/win_display.h"
#include "nxrt/audio_sink.h"
#include "nxrt/ipc.h"
#include "nxrt/movie.h"

// RADV, linked into the title: the instance-level entry point of the driver (PS5_Vulkan's link recipe).
extern "C" PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char* name);

namespace nxrt::audio {
// make_xaudio2_sink: ps5/src/audio_ps5.cpp (the console's audio out).
std::vector<OutputDevice> list_output_devices() { return {}; }
}  // namespace nxrt::audio

namespace nxrt::media {
bool install_movie_hle() { return false; }
MovieStats movie_stats() { return {}; }
}  // namespace nxrt::media

namespace nxrt::services {
std::shared_ptr<ipc::Service> make_screenshot_app() { return std::make_shared<ipc::StubService>("caps:su"); }
}  // namespace nxrt::services

namespace nxrt::extras {
// Frame generation (framegen.cpp): never requested, never running.
int framegen_mode() { return 0; }
bool framegen_requested() { return false; }
bool framegen_dlss() { return false; }
bool framegen_running() { return false; }
FramegenTelemetry framegen_telemetry() { return {}; }
void framegen_inputs(void*, VkCommandBuffer, const FramegenInputs&) {}
void framegen_hudless(VkCommandBuffer, VkImage, VkImageView, VkFormat, VkExtent2D) {}
void framegen_present_begin(VkCommandBuffer, VkExtent2D, VkExtent2D, const int32_t[4], bool, bool) {}
void framegen_present_end() {}
void framegen_swapchain_reset() {}
void framegen_shutdown(void*) {}
void* streamline_proc(const char*) { return nullptr; }

// DLSS through Streamline (temporal_dlss.cpp): unavailable.
TemporalBackend* temporal_dlss(void*, bool) { return nullptr; }
bool temporal_dlss_available() { return false; }
bool temporal_dlss_started() { return false; }
void set_dlss_preset_live(const char*) {}
std::string dlss_preset_current() { return {}; }
PFN_vkGetInstanceProcAddr streamline_preinit() {
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(&vk_icdGetInstanceProcAddr);
}
bool streamline_framegen_available() { return false; }
void streamline_check_framegen(VkPhysicalDevice) {}
void streamline_shutdown() {}

// The Windows HDR query (win_display.cpp).
bool query_display_hdr(void*, DisplayHdrInfo* out) {
    if (out) *out = DisplayHdrInfo{};
    return false;
}
}  // namespace nxrt::extras
