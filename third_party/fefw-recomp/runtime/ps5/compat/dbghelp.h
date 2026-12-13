// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: dbghelp.h. MSVC names are not undecorated here (the console runs clang-built code, whose
// symbol map the runtime reads as it is).
#pragma once
#include "windows.h"
#define UNDNAME_COMPLETE 0x0000
#define UNDNAME_NO_ACCESS_SPECIFIERS 0x0080
#define UNDNAME_NO_MEMBER_TYPE 0x0200
#define UNDNAME_NO_ALLOCATION_LANGUAGE 0x0008
inline DWORD UnDecorateSymbolName(PCSTR, PSTR, DWORD, DWORD) { return 0; }
