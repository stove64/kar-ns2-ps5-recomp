// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the SDL3 functions the runtime calls outside the platform layer (which ps5/src/platform_ps5.cpp
// replaces), with SDL3's own declarations, so the title needs no SDL port. There is no keyboard, clipboard or
// virtual joystick on the console: those calls report nothing or fail, as SDL does without the subsystem. Surfaces
// are plain memory; PNG files are not read or written here.
#include <SDL3/SDL.h>

#include <time.h>

#include <cstdlib>
#include <cstring>

namespace {
const char* g_error = "not available on the PS5";

Uint64 now_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return Uint64(t.tv_sec) * 1000000000ull + Uint64(t.tv_nsec);
}
const Uint64 g_start = now_ns();
}  // namespace

extern "C" {

const char* SDL_GetError(void) { return g_error; }
void SDL_free(void* p) { std::free(p); }
Uint64 SDL_GetTicksNS(void) { return now_ns() - g_start; }
Uint64 SDL_GetTicks(void) { return SDL_GetTicksNS() / 1000000ull; }

// ---- keyboard: none ----
const char* SDL_GetScancodeName(SDL_Scancode) { return ""; }
SDL_Scancode SDL_GetScancodeFromName(const char*) { return SDL_SCANCODE_UNKNOWN; }
SDL_Keycode SDL_GetKeyFromScancode(SDL_Scancode, SDL_Keymod, bool) { return SDLK_UNKNOWN; }
char* SDL_GetClipboardText(void) {
    char* empty = static_cast<char*>(std::malloc(1));
    if (empty) *empty = '\0';
    return empty;
}
bool SDL_PushEvent(SDL_Event*) { return false; }

// ---- virtual joysticks: none ----
SDL_JoystickID SDL_AttachVirtualJoystick(const SDL_VirtualJoystickDesc*) { return 0; }
bool SDL_DetachVirtualJoystick(SDL_JoystickID) { return false; }
SDL_Joystick* SDL_OpenJoystick(SDL_JoystickID) { return nullptr; }
void SDL_CloseJoystick(SDL_Joystick*) {}
void SDL_UpdateJoysticks(void) {}
bool SDL_SetJoystickVirtualAxis(SDL_Joystick*, int, Sint16) { return false; }
bool SDL_SetJoystickVirtualButton(SDL_Joystick*, int, bool) { return false; }
bool SDL_SendJoystickVirtualSensorData(SDL_Joystick*, SDL_SensorType, Uint64, const float*, int) { return false; }

// ---- surfaces: memory only, no PNG ----
SDL_Surface* SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat format, void* pixels, int pitch) {
    auto* s = static_cast<SDL_Surface*>(std::calloc(1, sizeof(SDL_Surface)));
    if (!s) return nullptr;
    s->w = width;
    s->h = height;
    s->format = format;
    s->pixels = pixels;
    s->pitch = pitch;
    s->flags = SDL_SURFACE_PREALLOCATED;
    return s;
}
SDL_Surface* SDL_ConvertSurface(SDL_Surface*, SDL_PixelFormat) { return nullptr; }
void SDL_DestroySurface(SDL_Surface* surface) { std::free(surface); }
SDL_Surface* SDL_LoadPNG(const char*) { return nullptr; }
bool SDL_SavePNG(SDL_Surface*, const char*) { return false; }

}  // extern "C"
