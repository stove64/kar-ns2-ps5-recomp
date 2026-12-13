// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: tlhelp32.h. There is no system-wide thread list for a title: the snapshot fails.
#pragma once
#include "windows.h"
inline HANDLE CreateToolhelp32Snapshot(DWORD, DWORD) { return INVALID_HANDLE_VALUE; }
inline BOOL Thread32First(HANDLE, LPTHREADENTRY32) { return FALSE; }
inline BOOL Thread32Next(HANDLE, LPTHREADENTRY32) { return FALSE; }
