// SPDX-License-Identifier: GPL-3.0-or-later
// kar-ns2-ps5-recomp: global operator new/delete that count the live bytes of every call site (memory diagnostics).
//
// The console's malloc heap (the platform's, in direct memory) held 2.0-2.5 GB in a race, over 1 GB of it before the
// game had drawn a frame, and the heap's own statistics have only totals. Every C++ allocation goes through here: a
// 16-byte header ahead of the block records its size and the call site's slot; the site is the return address into the
// code that called operator new (std::allocator and make_shared are inlined into their user, so that is usually the
// function that wanted the memory). nxrt_ps5_new_report() logs the sites holding the most, as eboot.bin offsets for
// symbolize.sh. C code's malloc (RADV, Mesa) is not seen here.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#include "win32_api.h"
#include "nxrt/log.h"

namespace {

constexpr size_t kSlots = 8192;
struct Site {
    std::atomic<uintptr_t> pc{0};
    std::atomic<int64_t> bytes{0};
    std::atomic<int64_t> blocks{0};
};
Site g_sites[kSlots];
std::atomic<int64_t> g_total{0};
std::atomic<int64_t> g_unsited{0};   // the table was full

constexpr size_t kHeader = 16;   // keeps the block 16-byte aligned, as malloc's is
struct Header {
    uint64_t size;
    uint32_t slot;   // kSlots: none
    uint32_t magic;
};
constexpr uint32_t kMagic = 0x6e657721u;

uint32_t slot_of(uintptr_t pc) {
    size_t i = (pc * 0x9E3779B97F4A7C15ull) >> 51;   // 13 bits
    for (size_t n = 0; n < 64; ++n, i = (i + 1) & (kSlots - 1)) {
        uintptr_t seen = g_sites[i].pc.load(std::memory_order_relaxed);
        if (seen == pc) return uint32_t(i);
        if (seen == 0 && g_sites[i].pc.compare_exchange_strong(seen, pc)) return uint32_t(i);
        if (seen == pc) return uint32_t(i);
    }
    return uint32_t(kSlots);
}

void* allocate(size_t size, uintptr_t pc) {
    void* raw = std::malloc(size + kHeader);
    if (!raw) return nullptr;
    auto* h = static_cast<Header*>(raw);
    h->size = size;
    h->slot = slot_of(pc);
    h->magic = kMagic;
    if (h->slot < kSlots) {
        g_sites[h->slot].bytes.fetch_add(int64_t(size), std::memory_order_relaxed);
        g_sites[h->slot].blocks.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_unsited.fetch_add(int64_t(size), std::memory_order_relaxed);
    }
    g_total.fetch_add(int64_t(size), std::memory_order_relaxed);
    return static_cast<char*>(raw) + kHeader;
}

void release(void* p) {
    if (!p) return;
    auto* h = reinterpret_cast<Header*>(static_cast<char*>(p) - kHeader);
    if (h->magic != kMagic) {   // not ours (never expected): leave it rather than free the wrong pointer
        return;
    }
    h->magic = 0;
    if (h->slot < kSlots) {
        g_sites[h->slot].bytes.fetch_sub(int64_t(h->size), std::memory_order_relaxed);
        g_sites[h->slot].blocks.fetch_sub(1, std::memory_order_relaxed);
    } else {
        g_unsited.fetch_sub(int64_t(h->size), std::memory_order_relaxed);
    }
    g_total.fetch_sub(int64_t(h->size), std::memory_order_relaxed);
    std::free(h);
}

// Aligned blocks: over-allocate, keep the raw pointer and size just ahead of the aligned block.
struct AlignedHeader {
    void* raw;
    uint64_t size;
    uint32_t slot;
    uint32_t magic;
};
constexpr uint32_t kAlignedMagic = 0x616c6e21u;

void* allocate_aligned(size_t size, size_t align, uintptr_t pc) {
    if (align < 16) align = 16;
    const size_t extra = align + sizeof(AlignedHeader);
    void* raw = std::malloc(size + extra);
    if (!raw) return nullptr;
    uintptr_t at = (reinterpret_cast<uintptr_t>(raw) + sizeof(AlignedHeader) + align - 1) & ~uintptr_t(align - 1);
    auto* h = reinterpret_cast<AlignedHeader*>(at - sizeof(AlignedHeader));
    h->raw = raw;
    h->size = size;
    h->slot = slot_of(pc);
    h->magic = kAlignedMagic;
    if (h->slot < kSlots) {
        g_sites[h->slot].bytes.fetch_add(int64_t(size), std::memory_order_relaxed);
        g_sites[h->slot].blocks.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_unsited.fetch_add(int64_t(size), std::memory_order_relaxed);
    }
    g_total.fetch_add(int64_t(size), std::memory_order_relaxed);
    return reinterpret_cast<void*>(at);
}

void release_aligned(void* p) {
    if (!p) return;
    auto* h = reinterpret_cast<AlignedHeader*>(static_cast<char*>(p) - sizeof(AlignedHeader));
    if (h->magic != kAlignedMagic) return;
    h->magic = 0;
    if (h->slot < kSlots) {
        g_sites[h->slot].bytes.fetch_sub(int64_t(h->size), std::memory_order_relaxed);
        g_sites[h->slot].blocks.fetch_sub(1, std::memory_order_relaxed);
    } else {
        g_unsited.fetch_sub(int64_t(h->size), std::memory_order_relaxed);
    }
    g_total.fetch_sub(int64_t(h->size), std::memory_order_relaxed);
    std::free(h->raw);
}

#define CALLER reinterpret_cast<uintptr_t>(__builtin_return_address(0))

}  // namespace

void* operator new(size_t size) {
    void* p = allocate(size, CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](size_t size) {
    void* p = allocate(size, CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new(size_t size, const std::nothrow_t&) noexcept { return allocate(size, CALLER); }
void* operator new[](size_t size, const std::nothrow_t&) noexcept { return allocate(size, CALLER); }
void operator delete(void* p) noexcept { release(p); }
void operator delete[](void* p) noexcept { release(p); }
void operator delete(void* p, size_t) noexcept { release(p); }
void operator delete[](void* p, size_t) noexcept { release(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { release(p); }

void* operator new(size_t size, std::align_val_t a) {
    void* p = allocate_aligned(size, size_t(a), CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](size_t size, std::align_val_t a) {
    void* p = allocate_aligned(size, size_t(a), CALLER);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new(size_t size, std::align_val_t a, const std::nothrow_t&) noexcept {
    return allocate_aligned(size, size_t(a), CALLER);
}
void* operator new[](size_t size, std::align_val_t a, const std::nothrow_t&) noexcept {
    return allocate_aligned(size, size_t(a), CALLER);
}
void operator delete(void* p, std::align_val_t) noexcept { release_aligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { release_aligned(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { release_aligned(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { release_aligned(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { release_aligned(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { release_aligned(p); }

// The sites holding the most now, the largest first.
void nxrt_ps5_new_report(int top) {
    if (top > 40) top = 40;
    int best[40];
    int64_t best_bytes[40];
    int n = 0;
    for (size_t i = 0; i < kSlots; ++i) {
        const int64_t b = g_sites[i].bytes.load(std::memory_order_relaxed);
        if (b <= 0 || !g_sites[i].pc.load(std::memory_order_relaxed)) continue;
        int at = n < top ? n++ : top;
        if (at == top) {
            if (b <= best_bytes[top - 1]) continue;
            at = top - 1;
        }
        while (at > 0 && best_bytes[at - 1] < b) {
            best[at] = best[at - 1];
            best_bytes[at] = best_bytes[at - 1];
            --at;
        }
        best[at] = int(i);
        best_bytes[at] = b;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    NXLOG_I("memory", "operator new: %.0f MB live in all (%.0f MB from sites past the table); the largest sites:",
            g_total.load() / 1048576.0, g_unsited.load() / 1048576.0);
    for (int k = 0; k < n; ++k) {
        const Site& s = g_sites[best[k]];
        NXLOG_I("memory", "  new %7.1f MB in %8lld blocks at eboot.bin+0x%llx", best_bytes[k] / 1048576.0,
                static_cast<long long>(s.blocks.load()), static_cast<unsigned long long>(s.pc.load() - base));
    }
}
