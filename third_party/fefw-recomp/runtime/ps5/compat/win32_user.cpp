// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the desktop calls (user32, gdi32), the environment and the working folder (win32_api.h).
// The console has one display and no desktop: no window is found, the display is 3840x2160 at 60 Hz, no
// key is down, a message box is a log line.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "win32_internal.h"

extern char** environ;

namespace {
constexpr int kDisplayWidth = 3840, kDisplayHeight = 2160, kDisplayHz = 60;
HMONITOR kMonitor = reinterpret_cast<HMONITOR>(0x10);   // the one display
}  // namespace

BOOL EnumWindows(WNDENUMPROC, LPARAM) { return TRUE; }
DWORD GetWindowThreadProcessId(HWND, LPDWORD process) {
    if (process) *process = 0;
    return 0;
}
BOOL IsWindowVisible(HWND) { return FALSE; }
HWND GetWindow(HWND, UINT) { return nullptr; }
HWND GetForegroundWindow() { return nullptr; }
HWND GetConsoleWindow() { return nullptr; }
DWORD GetConsoleProcessList(LPDWORD, DWORD) { return 0; }
BOOL ShowWindow(HWND, int) { return FALSE; }
HMONITOR MonitorFromWindow(HWND, DWORD) { return kMonitor; }
HMONITOR MonitorFromPoint(POINT, DWORD) { return kMonitor; }

BOOL GetMonitorInfoW(HMONITOR monitor, LPMONITORINFO info) {
    if (monitor != kMonitor || !info) return FALSE;
    info->rcMonitor = info->rcWork = RECT{0, 0, kDisplayWidth, kDisplayHeight};
    info->dwFlags = 1;   // MONITORINFOF_PRIMARY
    return TRUE;
}
BOOL GetMonitorInfoA(HMONITOR monitor, LPMONITORINFO info) { return GetMonitorInfoW(monitor, info); }

BOOL EnumDisplaySettingsA(LPCSTR, DWORD, DEVMODEA* settings) {
    if (!settings) return FALSE;
    settings->dmPelsWidth = kDisplayWidth;
    settings->dmPelsHeight = kDisplayHeight;
    settings->dmBitsPerPel = 32;
    settings->dmDisplayFrequency = kDisplayHz;
    return TRUE;
}

int GetSystemMetrics(int index) {
    switch (index) {
        case SM_CXSCREEN: return kDisplayWidth;
        case SM_CYSCREEN: return kDisplayHeight;
        case SM_CXICON: case SM_CYICON: return 32;
        case SM_CXSMICON: case SM_CYSMICON: return 16;
        default: return 0;
    }
}

BOOL GetClientRect(HWND, LPRECT rect) {
    if (rect) *rect = RECT{0, 0, kDisplayWidth, kDisplayHeight};
    return TRUE;
}
BOOL GetCursorPos(LPPOINT point) {
    if (point) *point = POINT{0, 0};
    return FALSE;
}
BOOL ScreenToClient(HWND, LPPOINT) { return FALSE; }
SHORT_ GetAsyncKeyState(int) { return 0; }
HANDLE LoadImageA(HINSTANCE, LPCSTR, UINT, int, int, UINT) { return nullptr; }
HANDLE LoadImageW(HINSTANCE, LPCWSTR, UINT, int, int, UINT) { return nullptr; }
LRESULT SendMessageW(HWND, UINT, WPARAM, LPARAM) { return 0; }
ULONG_PTR SetClassLongPtrW(HWND, int, LONG_PTR) { return 0; }
HGDIOBJ GetStockObject(int) { return nullptr; }
HDC GetDC(HWND) { return nullptr; }
int ReleaseDC(HWND, HDC) { return 0; }
int FillRect(HDC, const RECT*, HBRUSH) { return 0; }

int MessageBoxA(HWND, LPCSTR text, LPCSTR caption, UINT) {
    std::fprintf(stderr, "[nxrt] %s: %s\n", caption ? caption : "message", text ? text : "");
    std::fflush(stderr);
    return 1;   // IDOK
}

// ---- environment ----------------------------------------------------------------------------------
BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value) {
    if (!name || !*name) return FALSE;
    return (value ? setenv(name, value, 1) : unsetenv(name)) == 0;
}

BOOL SetEnvironmentVariableW(LPCWSTR name, LPCWSTR value) {
    const std::string n = win32::utf8(name);
    if (!value) return SetEnvironmentVariableA(n.c_str(), nullptr);
    const std::string v = win32::utf8(value);
    return SetEnvironmentVariableA(n.c_str(), v.c_str());
}

// "NAME=value\0NAME=value\0\0", as Windows hands it out.
LPCH GetEnvironmentStringsA() {
    std::string block;
    for (char** e = environ; e && *e; ++e) {
        block += *e;
        block += '\0';
    }
    block += '\0';
    auto* out = static_cast<char*>(std::malloc(block.size()));
    if (out) std::memcpy(out, block.data(), block.size());
    return out;
}

BOOL FreeEnvironmentStringsA(LPCH block) {
    std::free(block);
    return TRUE;
}

BOOL SetCurrentDirectoryA(LPCSTR path) {
    if (!path) return FALSE;
    std::string p = path;
    for (char& c : p)
        if (c == '\\') c = '/';
    if (chdir(p.c_str()) != 0) {
        win32::set_error_from_errno(errno);
        return FALSE;
    }
    win32::note_cwd(p.c_str());
    return TRUE;
}
BOOL SetCurrentDirectoryW(LPCWSTR path) { return SetCurrentDirectoryA(win32::utf8(path).c_str()); }
BOOL SetCurrentDirectoryW(const char* path) { return SetCurrentDirectoryA(path); }
