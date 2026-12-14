// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the platform layer (include/nxrt/platform.h) on the console, in place of src/gfx/platform.cpp (SDL3).
// The "window" is the TV: create_window succeeds without making anything, and its size is the display's one mode,
// 3840x2160. n2den presents on the display plane itself (tools/ps5/n2den/ps5_display_surface.cpp), so there is no
// window handle and no surface here. Stage 1 ran with --gfx headless and never asked for a window.
// The pad: the signed-in user's DualSense, opened at init with scePad and listed in the runtime's gamepad table as pad 1;
// gamepad_poll turns its latest reading into SDL's gamepad layout, which the PC's input code maps from (pad_map.cpp,
// xc2_boot.cpp's LiveInput). Sample layout and button bits as PS5_VulkanTemplate's ps5/src/platform.c reads them.
#include "nxrt/platform.h"

#include <time.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "nxrt/input.h"

extern "C" {
int sceUserServiceInitialize(const void* params);
int sceUserServiceGetInitialUser(int32_t* user_id);
int scePadInit(void);
int scePadOpen(int32_t user_id, int32_t port_type, int32_t index, const void* params);
int scePadGetHandle(int32_t user_id, int32_t port_type, int32_t index);
int scePadRead(int32_t handle, void* samples, int32_t capacity);
int scePadSetVibrationMode(int32_t handle, int32_t mode);
int scePadSetVibration(int32_t handle, const void* vibration);
}

namespace nxrt::platform {
namespace {
std::atomic<bool> g_init{false}, g_quit{false}, g_window{false};
constexpr int kDisplayWidth = 3840, kDisplayHeight = 2160;

// ---- the pad --------------------------------------------------------------------------------------------------------
struct PadSample {   // one reading as the console writes it (120 bytes)
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y, l2, r2;
    uint8_t reserved[66];
    int32_t connected;
    uint64_t timestamp_us;
    uint8_t extension[16];
    uint8_t connected_count;
    uint8_t remaining[15];
};
static_assert(sizeof(PadSample) == 120, "the console's pad samples are 120 bytes");
static_assert(offsetof(PadSample, connected) == 0x4c, "connection state sits at 0x4c");
enum : uint32_t {
    kL3 = 0x000002, kR3 = 0x000004, kOptions = 0x000008, kUp = 0x000010, kRight = 0x000020, kDown = 0x000040,
    kLeft = 0x000080, kL2 = 0x000100, kR2 = 0x000200, kL1 = 0x000400, kR1 = 0x000800, kTriangle = 0x001000,
    kCircle = 0x002000, kCross = 0x004000, kSquare = 0x008000, kTouchPad = 0x100000,
    kIntercepted = 0x80000000u,   // the shell has the pad (home screen, a system dialog): not input for the title
};
constexpr uint32_t kPadId = 1;
std::mutex g_pad_mu;
int32_t g_pad = -1;
PadSample g_last{};   // the latest reading that was input for the title
bool g_pad_connected = false;

void pad_open() {
    sceUserServiceInitialize(nullptr);
    int32_t user = -1;
    if (sceUserServiceGetInitialUser(&user) < 0 || scePadInit() < 0) {
        std::fprintf(stderr, "[KAR] pad: no user or no pad service\n");
        return;
    }
    int32_t handle = scePadOpen(user, 0, 0, nullptr);
    if (handle < 0) handle = scePadGetHandle(user, 0, 0);   // already open in this process
    if (handle < 0) {
        std::fprintf(stderr, "[KAR] pad: scePadOpen failed for the initial user (0x%x)\n", static_cast<unsigned>(handle));
        return;
    }
    scePadSetVibrationMode(handle, 2);   // the two-motor rumble
    g_pad = handle;
    g_last.left_x = g_last.left_y = g_last.right_x = g_last.right_y = 128;
    input::GamepadInfo info;
    info.id = kPadId;
    std::snprintf(info.name, sizeof info.name, "DualSense");
    info.rumble = true;
    info.kind = input::PadKind::PlayStation;
    input::gamepad_set_info(info);
    std::fprintf(stderr, "[KAR] pad: DualSense of the initial user opened (handle %d)\n", handle);
}

int16_t stick_axis(uint8_t v) {   // 0..255, 128 at rest -> SDL's -32768..32767 (y down positive on both)
    const int a = (static_cast<int>(v) - 128) * 256;
    return static_cast<int16_t>(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
}
}  // namespace

bool init(const InitOptions&) {
    if (!g_init.exchange(true)) pad_open();
    return true;
}
void shutdown() { g_init.store(false); }
bool initialised() { return g_init.load(); }

bool create_window(const WindowDesc&) {
    g_window.store(true);
    return true;
}
void destroy_window() { g_window.store(false); }
bool has_window() { return g_window.load(); }
void* native_window() { return nullptr; }
void* native_hinstance() { return nullptr; }
void* native_hwnd() { return nullptr; }
void set_window_title(const char*) {}
void pixel_size(int* w, int* h) {
    if (w) *w = g_window.load() ? kDisplayWidth : 0;
    if (h) *h = g_window.load() ? kDisplayHeight : 0;
}
bool set_window_size(int, int) { return false; }
bool minimized() { return false; }
bool focused() { return true; }
bool visible() { return g_window.load(); }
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
bool gamepad_poll(uint32_t id, GamepadRaw* out) {
    std::lock_guard<std::mutex> lk(g_pad_mu);
    if (id != kPadId || g_pad < 0 || !out) return false;
    PadSample samples[16];
    const int n = scePadRead(g_pad, samples, 16);
    for (int i = 0; i < n && i < 16; ++i) {
        g_pad_connected = samples[i].connected != 0;
        if (g_pad_connected && !(samples[i].buttons & kIntercepted)) g_last = samples[i];
    }
    if (n < 0) g_pad_connected = false;
    const uint32_t b = g_pad_connected ? g_last.buttons : 0;
    // SDL_GamepadButton bits (platform.h): SOUTH 0, EAST 1, WEST 2, NORTH 3, BACK 4, GUIDE 5, START 6, LEFT_STICK 7,
    // RIGHT_STICK 8, LEFT_SHOULDER 9, RIGHT_SHOULDER 10, DPAD_UP 11, DOWN 12, LEFT 13, RIGHT 14.
    uint32_t sdl = 0;
    const auto map = [&](uint32_t ps, int bit) { if (b & ps) sdl |= 1u << bit; };
    // Cross confirms and Circle goes back, as on the console: SDL's EAST is the Switch's A (its right button), SOUTH its B.
    // NXRT_PS5_PAD_LAYOUT=position keeps the buttons where they sit (Cross = B). Square and Triangle stay Y and X either way.
    static const bool by_position = [] {
        const char* v = std::getenv("NXRT_PS5_PAD_LAYOUT");
        return v && std::strcmp(v, "position") == 0;
    }();
    if (by_position) { map(kCross, 0); map(kCircle, 1); }
    else { map(kCross, 1); map(kCircle, 0); }
    map(kSquare, 2); map(kTriangle, 3); map(kTouchPad, 4); map(kOptions, 6);
    map(kL3, 7); map(kR3, 8); map(kL1, 9); map(kR1, 10); map(kUp, 11); map(kDown, 12); map(kLeft, 13); map(kRight, 14);
    *out = GamepadRaw{};
    out->buttons = sdl;
    out->raw_buttons = sdl;
    if (g_pad_connected) {
        out->axes[0] = stick_axis(g_last.left_x);
        out->axes[1] = stick_axis(g_last.left_y);
        out->axes[2] = stick_axis(g_last.right_x);
        out->axes[3] = stick_axis(g_last.right_y);
        out->axes[4] = static_cast<int16_t>(g_last.l2 * 32767 / 255);
        out->axes[5] = static_cast<int16_t>(g_last.r2 * 32767 / 255);
    }
    return true;
}
bool gamepad_sensors(uint32_t, float[3], float[3]) { return false; }
bool gamepad_rumble(uint32_t id, uint16_t low, uint16_t high, uint32_t) {
    std::lock_guard<std::mutex> lk(g_pad_mu);
    if (id != kPadId || g_pad < 0) return false;
    const uint8_t motors[2] = {static_cast<uint8_t>(low >> 8), static_cast<uint8_t>(high >> 8)};   // large, small
    return scePadSetVibration(g_pad, motors) >= 0;
}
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
