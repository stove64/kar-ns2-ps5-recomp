// SPDX-License-Identifier: GPL-3.0-or-later
// kar-ns2-ps5-recomp: a write watch on one guest address, to find what overwrites it (diagnostic).
//
// Kirby's nn::os address-region manager keeps a list node at guest 0x4000001500. On the console, runs 1797283570 and
// 1797288336 died when that node's link held pixels (ff000000ff000000, then ffdfe4eaffdfe5ea); the PC build never does.
// NXRT_PS5_WATCH=<hex address> (default 0x4000001500; 0 = off) starts two things once the address is committed:
//   - a thread that reads the 16 bytes there every 0.5 ms and logs each change (a link is a 0x40........ pointer; anything
//     else is marked);
//   - a CPU trap: the 16 KiB console page holding it is made read-only for the CPU (the GPU keeps its access), and every
//     CPU write to that page is logged once per writing instruction (eboot.bin+offset, for symbolize.sh) before the page
//     is made writable again; the thread arms it again 2 ms later.
// A change the thread sees with no trapped write before it came from the GPU (or a second mapping of the same memory).
#include <sys/mman.h>
#include <pthread.h>
#include <time.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <ps5platform/kernel.h>

#include "win32_api.h"
#include "nxrt/log.h"

namespace {

constexpr const char* kTag = "ps5.watch";
constexpr uint64_t kHostPage = 0x4000;
constexpr int kRw = PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_KERNEL_PROT_GPU_READ | PS5_KERNEL_PROT_GPU_WRITE;
constexpr int kCpuRead = PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_GPU_READ | PS5_KERNEL_PROT_GPU_WRITE;

uint64_t g_addr = 0, g_page = 0;
std::atomic<bool> g_armed{false};
std::atomic<uint64_t> g_traps{0};
constexpr int kRips = 256;
std::atomic<uint64_t> g_rips[kRips];   // writing instructions seen (logged once each)

bool committed(uint64_t a) {
    MEMORY_BASIC_INFORMATION mbi{};
    return VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi) == sizeof mbi && mbi.State == MEM_COMMIT &&
           (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_READ)) != 0;
}

uint64_t now_us() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000u + uint64_t(ts.tv_nsec) / 1000u;
}

LONG CALLBACK on_fault(PEXCEPTION_POINTERS p) {
    const EXCEPTION_RECORD* r = p->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t at = r->ExceptionInformation[1];
    // Any write fault on the page is ours, armed flag or not: two threads that fault together see the flag the first one
    // already cleared, and the second must not be passed on as a crash (run 1797289193 died of exactly that at 44 s).
    if (at < g_page || at >= g_page + kHostPage || r->ExceptionInformation[0] != 1) return EXCEPTION_CONTINUE_SEARCH;
    sceKernelMprotect(reinterpret_cast<void*>(g_page), kHostPage, kRw);
    g_armed.store(false, std::memory_order_release);
    g_traps.fetch_add(1, std::memory_order_relaxed);
    const uint64_t rip = reinterpret_cast<uint64_t>(r->ExceptionAddress);
    for (int i = 0; i < kRips; ++i) {
        uint64_t seen = g_rips[i].load(std::memory_order_relaxed);
        if (seen == rip) return EXCEPTION_CONTINUE_EXECUTION;
        if (seen == 0 && g_rips[i].compare_exchange_strong(seen, rip)) {
            const uint64_t base = reinterpret_cast<uint64_t>(GetModuleHandleA(nullptr));
            NXLOG_W(kTag, "CPU write to %llx (watched page) by eboot.bin+0x%llx, thread %lu",
                    static_cast<unsigned long long>(at), static_cast<unsigned long long>(rip - base),
                    static_cast<unsigned long>(GetCurrentThreadId()));
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (seen == rip) return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void* watch_thread(void*) {
    while (!committed(g_addr)) {
        timespec ts{0, 50 * 1000 * 1000};
        nanosleep(&ts, nullptr);
    }
    NXLOG_I(kTag, "watching %llx (page %llx): the guest mapped it", static_cast<unsigned long long>(g_addr),
            static_cast<unsigned long long>(g_page));
    AddVectoredExceptionHandler(1, &on_fault);
    uint64_t last[2] = {~0ull, ~0ull};
    uint64_t logged = 0, last_arm = 0;
    for (;;) {
        if (!committed(g_addr)) {   // the guest let it go: wait for it to come back
            NXLOG_I(kTag, "%llx is no longer committed", static_cast<unsigned long long>(g_addr));
            g_armed.store(false);
            while (!committed(g_addr)) {
                timespec ts{0, 5 * 1000 * 1000};
                nanosleep(&ts, nullptr);
            }
            NXLOG_I(kTag, "%llx is committed again", static_cast<unsigned long long>(g_addr));
        }
        uint64_t v[2];
        std::memcpy(v, reinterpret_cast<const void*>(g_addr), sizeof v);
        if ((v[0] != last[0] || v[1] != last[1]) && logged < 4000) {
            const bool odd = (v[0] != 0 && (v[0] >> 32) != 0x40) || (v[1] != 0 && (v[1] >> 32) != 0x40);
            NXLOG_I(kTag, "%llx: %016llx %016llx%s (traps so far %llu)", static_cast<unsigned long long>(g_addr),
                    static_cast<unsigned long long>(v[0]), static_cast<unsigned long long>(v[1]),
                    odd ? "   <<< not a link" : "", static_cast<unsigned long long>(g_traps.load()));
            last[0] = v[0];
            last[1] = v[1];
            ++logged;
        }
        const uint64_t t = now_us();
        // Every 2 ms, armed or not: the compat layer re-applies its own protection to the page whenever the guest maps or
        // protects pages next to it, which would disarm the trap without a word.
        if (t - last_arm >= 2000) {
            g_armed.store(true, std::memory_order_release);
            if (sceKernelMprotect(reinterpret_cast<void*>(g_page), kHostPage, kCpuRead) != 0) g_armed.store(false);
            last_arm = t;
        }
        timespec ts{0, 500 * 1000};
        nanosleep(&ts, nullptr);
    }
    return nullptr;
}

}  // namespace

void nxrt_ps5_watch_start() {
    const char* v = std::getenv("NXRT_PS5_WATCH");
    // Off unless asked: the overwrites came from RADV's device memory sharing the window's addresses (PS5-PORT.md).
    g_addr = v && *v ? std::strtoull(v, nullptr, 16) : 0;
    if (!g_addr) return;
    g_addr &= ~uint64_t{7};
    g_page = g_addr & ~(kHostPage - 1);
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    if (pthread_create(&t, &attr, &watch_thread, nullptr) == 0) pthread_detach(t);
    pthread_attr_destroy(&attr);
    NXLOG_I(kTag, "write watch on %llx armed once the guest maps it (NXRT_PS5_WATCH)", static_cast<unsigned long long>(g_addr));
}
