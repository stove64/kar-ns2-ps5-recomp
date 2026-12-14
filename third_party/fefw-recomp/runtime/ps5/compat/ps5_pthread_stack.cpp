// SPDX-License-Identifier: GPL-3.0-or-later
// kar-ns2-ps5-recomp: a floor under the stack size of every thread made with pthread_create (std::thread, n2den's
// workers, RADV's), through the linker's --wrap=pthread_create (tools/ps5/scripts/link-kar.sh).
//
// The console's default pthread stack is far smaller than the 1 MiB a Windows thread gets, and n2den's shader recompiler
// recurses deeply: run 1797292819 (2026-12-14) died at 142 s in Shader::Optimization::DeadCodeEliminationPass on a
// first-start compute compile worker, reading an instruction-list link whose upper bits were garbage. Threads that bring
// their own stack (CreateThread's, win32_core.cpp) are left alone. NXRT_PS5_PTHREAD_STACK_MB (default 2) sets the floor;
// the stacks come from flexible memory (about 400 MB free).
#include <pthread.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>

extern "C" int __real_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg);

namespace {

size_t floor_bytes() {
    static const size_t bytes = [] {
        const char* v = std::getenv("NXRT_PS5_PTHREAD_STACK_MB");
        const unsigned long mb = v && *v ? std::strtoul(v, nullptr, 10) : 2ul;
        return size_t(mb) << 20;
    }();
    return bytes;
}

std::atomic<bool> g_reported{false};

}  // namespace

extern "C" int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* arg) {
    const size_t want = floor_bytes();
    if (want == 0) return __real_pthread_create(thread, attr, start, arg);
    if (attr) {
        void* address = nullptr;
        size_t size = 0;
        if (pthread_attr_getstack(attr, &address, &size) == 0 && address) return __real_pthread_create(thread, attr, start, arg);
        size = 0;
        if (pthread_attr_getstacksize(attr, &size) == 0 && size >= want) return __real_pthread_create(thread, attr, start, arg);
        auto* writable = const_cast<pthread_attr_t*>(attr);   // raised for this call, then put back
        pthread_attr_setstacksize(writable, want);
        const int result = __real_pthread_create(thread, attr, start, arg);
        if (size) pthread_attr_setstacksize(writable, size);
        return result;
    }
    pthread_attr_t own;
    pthread_attr_init(&own);
    if (!g_reported.exchange(true)) {
        size_t size = 0;
        pthread_attr_getstacksize(&own, &size);
        std::fprintf(stderr, "[ps5] pthread stacks: default %zu KiB, raised to %zu KiB (NXRT_PS5_PTHREAD_STACK_MB)\n", size >> 10,
                     want >> 10);
    }
    pthread_attr_setstacksize(&own, want);
    const int result = __real_pthread_create(thread, &own, start, arg);
    pthread_attr_destroy(&own);
    return result;
}
