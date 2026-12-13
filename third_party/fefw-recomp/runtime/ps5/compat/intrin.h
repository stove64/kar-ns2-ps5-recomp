// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: MSVC's intrinsics header, for the ones the runtime uses.
#pragma once
#include <cpuid.h>
#include <x86intrin.h>
// MSVC's form: __cpuid(int info[4], int leaf). <cpuid.h>'s __cpuid is a macro with five arguments.
#undef __cpuid
inline void __cpuid(int info[4], int leaf) {
    unsigned a, b, c, d;
    __cpuid_count(static_cast<unsigned>(leaf), 0, a, b, c, d);
    info[0] = int(a); info[1] = int(b); info[2] = int(c); info[3] = int(d);
}
