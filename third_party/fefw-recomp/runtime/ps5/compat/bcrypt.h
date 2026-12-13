// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the system random generator (bcrypt.h), on arc4random_buf.
#pragma once
#include <stdlib.h>
#include "windows.h"
typedef LONG NTSTATUS;
typedef void* BCRYPT_ALG_HANDLE;
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002
#define BCRYPT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
inline NTSTATUS BCryptGenRandom(BCRYPT_ALG_HANDLE, unsigned char* buffer, ULONG size, ULONG) {
    arc4random_buf(buffer, size);
    return 0;
}
