// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the subset of the Win32 API the runtime uses, on the console's FreeBSD-based
// kernel (ps5/README.md). This folder is on the include path of PS5 builds alone, so the runtime's
// `#include <windows.h>` lines stay as they are and the Windows build does not see any of it.
#pragma once
#include "win32_types.h"
#include "win32_api.h"
