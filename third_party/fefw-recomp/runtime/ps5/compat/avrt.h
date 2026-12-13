// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the multimedia class scheduler (avrt.h). The console has none: registering a thread fails, and the
// audio threads run at the priority they have.
#pragma once
#include "windows.h"
typedef enum _AVRT_PRIORITY { AVRT_PRIORITY_LOW = -1, AVRT_PRIORITY_NORMAL, AVRT_PRIORITY_HIGH, AVRT_PRIORITY_CRITICAL } AVRT_PRIORITY;
inline HANDLE AvSetMmThreadCharacteristicsW(LPCWSTR, LPDWORD index) {
    if (index) *index = 0;
    SetLastError(ERROR_NOT_SUPPORTED);
    return nullptr;
}
inline HANDLE AvSetMmThreadCharacteristicsA(LPCSTR, LPDWORD index) { return AvSetMmThreadCharacteristicsW(nullptr, index); }
inline BOOL AvSetMmThreadPriority(HANDLE, AVRT_PRIORITY) { return FALSE; }
inline BOOL AvRevertMmThreadCharacteristics(HANDLE) { return TRUE; }
#define AvSetMmThreadCharacteristics AvSetMmThreadCharacteristicsW
