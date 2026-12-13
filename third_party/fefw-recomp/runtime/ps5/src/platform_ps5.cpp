// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the platform layer (include/nxrt/platform.h) on the console, in place of src/gfx/platform.cpp (SDL3).
// Stage 1 of docs/PS5-PORT.md: no window (the boot runs with --gfx headless), no pad. The display, the pad and the
// Vulkan surface on the display plane come with stage 2.
#include "nxrt/platform.h"

#include <time.h>

#include <atomic>

namespace nxrt::platform {
namespace {
std::atomic<bool> g_init{false}, g_quit{false};
}  // namespace

bool init(const InitOptions&) {
    g_init.store(true);
    return true;
}
void shutdown() { g_init.store(false); }
bool initialised() { return g_init.load(); }

bool create_window(const WindowDesc&) { return false; }
void destroy_window() {}
bool has_window() { return false; }
void* native_window() { return nullptr; }
void* native_hinstance() { return nullptr; }
void* native_hwnd() { return nullptr; }
void set_window_title(const char*) {}
void pixel_size(int* w, int* h) {
    if (w) *w = 0;
    if (h) *h = 0;
}
bool set_window_size(int, int) { return false; }
bool minimized() { return false; }
bool focused() { return true; }
bool visible() { return false; }
bool set_fullscreen(FullscreenMode, int, int, float) { return false; }
FullscreenMode fullscreen_mode() { return FullscreenMode::Exclusive; }
float display_refresh_hz() { return 60.0f; }
int display_count() { return 1; }
bool display_name(int number, char* out, int cap) {
    if (number != 0 || !out || cap < 4) return false;
    const char name[] = "PS5";
    for (int i = 0; i < 4; ++i) out[i] = name[i];
    return true;
}
int window_display() { return 0; }
bool move_to_display(int) { return false; }
bool center_window() { return false; }
bool set_relative_mouse(bool) { return false; }
bool relative_mouse() { return false; }
void set_cursor_visible(bool) {}
void set_text_input(bool) {}
bool relative_mouse_is_raw() { return false; }
bool gamepad_poll(uint32_t, GamepadRaw*) { return false; }
bool gamepad_sensors(uint32_t, float[3], float[3]) { return false; }
bool gamepad_rumble(uint32_t, uint16_t, uint16_t, uint32_t) { return false; }
int pump_events(bool, int) { return 0; }
bool quit_requested() { return g_quit.load(); }
void clear_quit() { g_quit.store(false); }
void request_quit() { g_quit.store(true); }
uint64_t ticks_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}
const char* const* vulkan_instance_extensions(uint32_t* count) {
    if (count) *count = 0;
    return nullptr;
}
bool create_vulkan_surface(void*, uint64_t*) { return false; }
void destroy_vulkan_surface(void*, uint64_t) {}
}  // namespace nxrt::platform
