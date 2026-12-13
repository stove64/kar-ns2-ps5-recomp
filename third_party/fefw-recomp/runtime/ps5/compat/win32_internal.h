// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: what the win32_*.cpp files share. Not included by the runtime.
#pragma once
#include <atomic>
#include <string>

#include "windows.h"

namespace win32 {

// Every handle the layer gives out points to one of these (CloseHandle releases a reference).
struct Object {
    std::atomic<int> refs{1};
    virtual ~Object() = default;
};

inline void release(Object* object) {
    if (object && object->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete object;
}

template <class T>
T* as(HANDLE handle) {
    if (!handle || handle == INVALID_HANDLE_VALUE || reinterpret_cast<intptr_t>(handle) < 0) return nullptr;
    return dynamic_cast<T*>(static_cast<Object*>(handle));
}

// Ends the title the console's way: the shell is asked to close it, and the caller waits for that (never returns).
[[noreturn]] void shell_exit(int code);

// errno to a Win32 error code, set as the thread's last error.
void set_error_from_errno(int error);

std::string utf8(const wchar_t* text, int length = -1);
std::wstring wide(const char* text, int length = -1);

// The working folder getcwd and realpath answer with (ps5_cwd.cpp): SetCurrentDirectoryA reports each change here.
void note_cwd(const char* path);
}  // namespace win32
