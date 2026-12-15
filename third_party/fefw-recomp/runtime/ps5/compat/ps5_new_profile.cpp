// SPDX-License-Identifier: GPL-3.0-or-later
// kar-ns2-ps5-recomp: global operator new/delete that say which call sites hold the malloc heap (memory diagnostics).
//
// The console's malloc heap held 2.0-2.5 GB in a race and the heap's statistics have only totals. The blocks are
// exactly what malloc returns (no header: a first version with one broke the start, run 1797302131, as something
// mixes new and malloc). Two counts per call site, the site being the return address into the code that called
// operator new (std::allocator and make_shared are inlined into their user):
//   - large blocks (64 KiB and more): live bytes, through a table of the live large blocks that operator delete
//     consults only for blocks the heap says are that large (ps5_heap_usable_size);
//   - every block: bytes allocated in all since start (churn included).
// nxrt_ps5_new_report() logs the sites, as eboot.bin offsets for symbolize.sh. C code's malloc (RADV, Mesa) is not
// seen here: it is the heap's total less these.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

#include <ps5platform/heap.h>

#include "win32_api.h"
#include "nxrt/log.h"

namespace {

constexpr size_t kLarge = 64 * 1024;

// Call sites.
constexpr size_t kSites = 8192;
struct Site {
    std::atomic<uintptr_t> pc{0};
    std::atomic<int64_t> live_large{0};
    std::atomic<int64_t> blocks_large{0};
    std::atomic<int64_t> total{0};
};
Site g_sites[kSites];

uint32_t site_of(uintptr_t pc) {
    size_t i = (pc * 0x9E3779B97F4A7C15ull) >> 51;
    for (size_t n = 0; n < 128; ++n, i = (i + 1) & (kSites - 1)) {
        uintptr_t seen = g_sites[i].pc.load(std::memory_order_relaxed);
        if (seen == pc) return uint32_t(i);
        if (seen == 0) {
            if (g_sites[i].pc.compare_exchange_strong(seen, pc)) return uint32_t(i);
            if (seen == pc) return uint32_t(i);
        }
    }
    return uint32_t(kSites);
}

// Live large blocks: pointer -> size and site, open addressing under a spinlock (large blocks are few).
constexpr size_t kBlocks = 1 << 17;
constexpr uintptr_t kTomb = 1;
struct Block {
    uintptr_t ptr;
    uint64_t size;
    uint32_t site;
};
Block g_blocks[kBlocks];
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
std::atomic<int64_t> g_large_live{0}, g_large_untracked{0};

struct Lock {
    Lock() { while (g_lock.test_and_set(std::memory_order_acquire)) {} }
    ~Lock() { g_lock.clear(std::memory_order_release); }
};

size_t slot_for(uintptr_t p) { return (p * 0x9E3779B97F4A7C15ull) >> (64 - 17); }

void note_large(void* p, size_t size, uint32_t site) {
    const uintptr_t key = reinterpret_cast<uintptr_t>(p);
    Lock lock;
    size_t i = slot_for(key);
    for (size_t n = 0; n < kBlocks; ++n, i = (i + 1) & (kBlocks - 1)) {
        if (g_blocks[i].ptr == 0 || g_blocks[i].ptr == kTomb) {
            g_blocks[i] = {key, size, site};
            g_large_live.fetch_add(int64_t(size), std::memory_order_relaxed);
            if (site < kSites) {
                g_sites[site].live_large.fetch_add(int64_t(size), std::memory_order_relaxed);
                g_sites[site].blocks_large.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
    }
    g_large_untracked.fetch_add(int64_t(size), std::memory_order_relaxed);
}

void forget_large(void* p) {
    const uintptr_t key = reinterpret_cast<uintptr_t>(p);
    Lock lock;
    size_t i = slot_for(key);
    for (size_t n = 0; n < kBlocks; ++n, i = (i + 1) & (kBlocks - 1)) {
        if (g_blocks[i].ptr == 0) return;   // not one of ours (malloc's, or before the table knew it)
        if (g_blocks[i].ptr != key) continue;
        const Block b = g_blocks[i];
        g_blocks[i].ptr = kTomb;
        g_large_live.fetch_sub(int64_t(b.size), std::memory_order_relaxed);
        if (b.site < kSites) {
            g_sites[b.site].live_large.fetch_sub(int64_t(b.size), std::memory_order_relaxed);
            g_sites[b.site].blocks_large.fetch_sub(1, std::memory_order_relaxed);
        }
        return;
    }
}

void* note(void* p, size_t size, uintptr_t pc) {
    if (!p) return p;
    const uint32_t site = site_of(pc);
    if (site < kSites) g_sites[site].total.fetch_add(int64_t(size), std::memory_order_relaxed);
    if (size >= kLarge) note_large(p, size, site);
    return p;
}

void release(void* p) {
    if (!p) return;
    if (ps5_heap_owns(p) && ps5_heap_usable_size(p) >= kLarge) forget_large(p);
    std::free(p);
}

void* aligned(size_t size, size_t align) {
    if (align < sizeof(void*)) align = sizeof(void*);
    void* p = nullptr;
    if (posix_memalign(&p, align, size ? size : 1) != 0) return nullptr;
    return p;
}

#define CALLER reinterpret_cast<uintptr_t>(__builtin_return_address(0))

}  // namespace

void* operator new(size_t size) {
    void* p = note(std::malloc(size ? size : 1), size, CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](size_t size) {
    void* p = note(std::malloc(size ? size : 1), size, CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new(size_t size, const std::nothrow_t&) noexcept { return note(std::malloc(size ? size : 1), size, CALLER); }
void* operator new[](size_t size, const std::nothrow_t&) noexcept { return note(std::malloc(size ? size : 1), size, CALLER); }
void* operator new(size_t size, std::align_val_t a) {
    void* p = note(aligned(size, size_t(a)), size, CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](size_t size, std::align_val_t a) {
    void* p = note(aligned(size, size_t(a)), size, CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new(size_t size, std::align_val_t a, const std::nothrow_t&) noexcept {
    return note(aligned(size, size_t(a)), size, CALLER);
}
void* operator new[](size_t size, std::align_val_t a, const std::nothrow_t&) noexcept {
    return note(aligned(size, size_t(a)), size, CALLER);
}
void operator delete(void* p) noexcept { release(p); }
void operator delete[](void* p) noexcept { release(p); }
void operator delete(void* p, size_t) noexcept { release(p); }
void operator delete[](void* p, size_t) noexcept { release(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete(void* p, std::align_val_t) noexcept { release(p); }
void operator delete[](void* p, std::align_val_t) noexcept { release(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { release(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { release(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { release(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { release(p); }

namespace {
// The `top` sites by `value`, the largest first.
template <typename Value>
int rank(int top, int* best, int64_t* best_value, Value value) {
    int n = 0;
    for (size_t i = 0; i < kSites; ++i) {
        if (!g_sites[i].pc.load(std::memory_order_relaxed)) continue;
        const int64_t v = value(g_sites[i]);
        if (v <= 0) continue;
        int at = n < top ? n++ : top;
        if (at == top) {
            if (v <= best_value[top - 1]) continue;
            at = top - 1;
        }
        while (at > 0 && best_value[at - 1] < v) {
            best[at] = best[at - 1];
            best_value[at] = best_value[at - 1];
            --at;
        }
        best[at] = int(i);
        best_value[at] = v;
    }
    return n;
}
}  // namespace

void nxrt_ps5_new_report(int top) {
    if (top > 30) top = 30;
    int best[30];
    int64_t value[30];
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    int n = rank(top, best, value, [](const Site& s) { return s.live_large.load(std::memory_order_relaxed); });
    NXLOG_I("memory", "operator new: large blocks (64 KiB and more) live %.0f MB (%.0f MB past the table); by site:",
            g_large_live.load() / 1048576.0, g_large_untracked.load() / 1048576.0);
    for (int k = 0; k < n; ++k)
        NXLOG_I("memory", "  live %7.1f MB in %6lld large blocks at eboot.bin+0x%llx", value[k] / 1048576.0,
                static_cast<long long>(g_sites[best[k]].blocks_large.load()),
                static_cast<unsigned long long>(g_sites[best[k]].pc.load() - base));
    n = rank(top, best, value, [](const Site& s) { return s.total.load(std::memory_order_relaxed); });
    NXLOG_I("memory", "operator new: allocated since start (all sizes, freed or not), by site:");
    for (int k = 0; k < n; ++k)
        NXLOG_I("memory", "  sum  %7.1f MB at eboot.bin+0x%llx", value[k] / 1048576.0,
                static_cast<unsigned long long>(g_sites[best[k]].pc.load() - base));
}
