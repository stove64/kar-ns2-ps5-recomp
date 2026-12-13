// SPDX-License-Identifier: GPL-3.0-or-later
// The host build's smoke test only (tools/ps5/n2den/CMakeLists.txt): n2den's smoke.cpp allocates its guest memory with
// MSVC's aligned allocator.
#pragma once
#include <cstdlib>
inline void* _aligned_malloc(size_t size, size_t alignment) { return std::aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment); }
inline void _aligned_free(void* p) { std::free(p); }
