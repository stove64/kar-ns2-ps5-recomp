// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: Win32 virtual memory and sections (win32_api.h) on the console's direct memory.
//
// What the console gives (docs/PS5-PORT.md, measured on firmware 13.60):
//   - address ranges reserve at fixed addresses with sceKernelReserveVirtualRange (anonymous mmap is
//     charged to the title's ~1 GiB of flexible memory, so it is not used for guest memory);
//   - direct memory (the title's ~11.4 GiB) is allocated in 64 KiB units and maps at fixed addresses,
//     the same physical memory at any number of them;
//   - pages are 16 KiB.
//
// The model, kept in one table under one lock:
//   Region   a VirtualAlloc reservation (private) or a MapViewOfFileEx view of a section. Its range is
//            reserved; committed 64 KiB chunks are direct memory mapped over the reservation.
//   Chunk    per 64 KiB of a private region: its physical memory and which of its 16 pages of 4 KiB are
//            committed. Per 64 KiB of any region: the protection of each 4 KiB page.
//   Section  the physical memory of each of its 64 KiB chunks and which of its pages are committed;
//            committing through one view maps the chunk into every view of the section, as on Windows.
// Commit state and protection are kept per 4 KiB page, as the runtime sees them. The console applies a
// protection per 16 KiB page: the most restrictive of the committed 4 KiB pages inside it (a page that
// is not committed inside a backed chunk keeps no access only when all four are uncommitted).
#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#include <ps5platform/kernel.h>

#include "win32_internal.h"
#include "nxrt/log.h"

using win32::as;
using win32::Object;

namespace {

constexpr uint64_t kPage = 0x1000;      // the runtime's page (Windows', Horizon's)
constexpr uint64_t kHostPage = 0x4000;  // the console's
constexpr uint64_t kChunk = 0x10000;    // direct memory's allocation unit, and Windows' allocation granularity
constexpr int kPagesPerChunk = int(kChunk / kPage);
constexpr int kMapNoOverwrite = 0x80;   // fail instead of replacing a mapping (with PS5_KERNEL_MAP_FIXED)

enum Access : uint8_t { kNone = 0, kRead = 1, kReadWrite = 2 };

Access access_of(DWORD protect) {
    switch (protect & 0xFF) {
        case PAGE_READONLY: case PAGE_EXECUTE: case PAGE_EXECUTE_READ: return kRead;
        case PAGE_READWRITE: case PAGE_WRITECOPY: case PAGE_EXECUTE_READWRITE: case PAGE_EXECUTE_WRITECOPY:
            return protect & PAGE_GUARD ? kNone : kReadWrite;
        default: return kNone;
    }
}

DWORD protect_of(Access a) { return a == kReadWrite ? PAGE_READWRITE : a == kRead ? PAGE_READONLY : PAGE_NOACCESS; }

// The console's protection: the CPU's, and the GPU's the same (Vulkan may import guest memory).
int console_protection(Access a) {
    switch (a) {
        case kReadWrite:
            return PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_KERNEL_PROT_GPU_READ | PS5_KERNEL_PROT_GPU_WRITE;
        case kRead: return PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_GPU_READ;
        default: return 0;
    }
}

uint64_t align_down(uint64_t v, uint64_t a) { return v & ~(a - 1); }
uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

struct Section final : Object {
    uint64_t size = 0;
    std::map<uint64_t, int64_t> physical;   // chunk offset -> direct memory
    std::vector<uint64_t> committed;        // one bit per 4 KiB page
    std::vector<uint64_t> views;            // base addresses of its views
    bool test(uint64_t page) const { return committed[page >> 6] >> (page & 63) & 1; }
    void set(uint64_t page) { committed[page >> 6] |= 1ull << (page & 63); }
    ~Section() override;
};

struct Region {
    uint64_t base = 0, size = 0;
    Access allocation = kNone;      // the protection it was made with
    Section* section = nullptr;     // a view: the section and the view's offset into it
    uint64_t offset = 0;
};

struct Chunk {
    int64_t physical = -1;          // private regions: the direct memory behind it, or -1
    uint16_t committed = 0;         // private regions: one bit per 4 KiB page
    Access access[kPagesPerChunk] = {};
};

std::mutex g_mutex;
std::atomic<uint64_t> g_direct_bytes{0};   // direct memory allocated by this file
std::map<uint64_t, Region> g_regions;   // by base
std::map<uint64_t, Chunk> g_chunks;     // by chunk address

Region* region_at(uint64_t address) {
    auto it = g_regions.upper_bound(address);
    if (it == g_regions.begin()) return nullptr;
    --it;
    return address < it->second.base + it->second.size ? &it->second : nullptr;
}

// ---- the console's calls --------------------------------------------------------------------------
bool reserve_exactly(uint64_t address, uint64_t size) {
    void* where = reinterpret_cast<void*>(address);
    return sceKernelReserveVirtualRange(&where, size, PS5_KERNEL_MAP_FIXED | kMapNoOverwrite, 0) == 0 &&
           where == reinterpret_cast<void*>(address);
}

// ---- holds ----------------------------------------------------------------------------------------
// Address space the runtime means to leave free for the guest (its alias region, where MapPhysicalMemory lands) but that
// the console would hand out: Windows gives memory from low addresses up and never reaches 0x4000000000, the console's
// kernel does not (Kirby's first n2den run found a 64 MiB block of the platform's heap at 0x4110c00000 inside the alias
// region and stopped, 2026-12-14). A hold is a reservation of ours with no Region: VirtualQuery calls it free, a
// reservation or view at a fixed address inside it takes its range out of the hold, and releasing that range gives it back.
std::map<uint64_t, uint64_t> g_holds;   // base -> end

bool held(uint64_t address, uint64_t size) {
    auto it = g_holds.upper_bound(address);
    if (it == g_holds.begin()) return false;
    --it;
    return address >= it->first && address + size <= it->second;
}
uint64_t hold_end(uint64_t address) {   // the end of the hold `address` is in (held(address, 1) first)
    auto it = std::prev(g_holds.upper_bound(address));
    return it->second;
}
bool overlaps_region(uint64_t address, uint64_t size) {
    auto it = g_regions.lower_bound(address);
    if (it != g_regions.end() && it->first < address + size) return true;
    if (it == g_regions.begin()) return false;
    --it;
    return it->second.base + it->second.size > address;
}
// A fixed-address reservation: inside a hold, the hold's placeholder for the range is let go first.
bool reserve_fixed(uint64_t address, uint64_t size) {
    if (held(address, size)) {
        if (overlaps_region(address, size)) return false;
        munmap(reinterpret_cast<void*>(address), size);
    }
    if (reserve_exactly(address, size)) return true;
    if (held(address, size)) reserve_exactly(address, size);   // put the hold back
    return false;
}
// A range of ours is let go: inside a hold it goes back to the hold.
void give_back(uint64_t address, uint64_t size) {
    munmap(reinterpret_cast<void*>(address), size);
    if (held(address, size)) reserve_exactly(address, size);
}

void release_direct(int64_t physical, uint64_t size) {
    if (sceKernelReleaseDirectMemory(physical, size) == 0) g_direct_bytes.fetch_sub(size, std::memory_order_relaxed);
}

// A reservation anywhere, 64 KiB aligned (chunks are mapped at 64 KiB boundaries): over-reserve by a
// chunk and give back what lies outside the aligned range, should the kernel not align it itself.
uint64_t reserve_anywhere(uint64_t size) {
    void* where = nullptr;
    if (sceKernelReserveVirtualRange(&where, size + kChunk, 0, kChunk) != 0 || !where) return 0;
    const uint64_t got = reinterpret_cast<uint64_t>(where), at = align_up(got, kChunk);
    if (at > got) munmap(where, at - got);
    if (got + size + kChunk > at + size) munmap(reinterpret_cast<void*>(at + size), got + size + kChunk - (at + size));
    return at;
}

// Physical memory for `count` chunks in one allocation; -1 when there is not enough.
int64_t allocate_direct(uint64_t count) {
    int64_t physical = -1;
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), count * kChunk, kChunk,
                                      PS5_KERNEL_DIRECT_TYPE_CPU, &physical) != 0)
        return -1;
    g_direct_bytes.fetch_add(count * kChunk, std::memory_order_relaxed);
    return physical;
}

// Put physical memory where a reservation was: the reservation is taken away for the range and the
// memory mapped there, without replacing anything (only this file maps inside its reservations).
// kar-ns2-ps5-recomp: a range this file is about to map over must be its own reservation, which the kernel reports with no
// access. Anything mapped there is someone else's (RADV places VkDeviceMemory from 0x40_0000_0000, where the guest's alias
// window lies) and munmap would pull it from under its owner, whose GPU then writes into the guest's new memory: Kirby's
// allocator list at guest 0x4000001500 held pixels twice (PS5-PORT.md). Such a range is refused and logged instead.
bool foreign_mapping(uint64_t address, uint64_t size) {
    uint64_t at = address;
    const uint64_t end = address + size;
    while (at < end) {
        void *start = nullptr, *stop = nullptr;
        uint32_t protection = 0;
        if (sceKernelQueryMemoryProtection(reinterpret_cast<void*>(at), &start, &stop, &protection) != 0 || !stop) {
            at = align_down(at, kChunk) + kChunk;   // nothing mapped here (a reservation): the next chunk
            continue;
        }
        if (protection != 0 && reinterpret_cast<uint64_t>(start) < end) {
            static std::atomic<int> logged{0};
            if (logged.fetch_add(1) < 50)
                NXLOG_E("ps5.memory", "refusing to map over %llx+%llx: %p-%p is mapped by someone else (protection 0x%x)",
                        static_cast<unsigned long long>(address), static_cast<unsigned long long>(size), start, stop,
                        static_cast<unsigned>(protection));
            return true;
        }
        const uint64_t next = reinterpret_cast<uint64_t>(stop);
        if (next <= at) return false;
        at = next;
    }
    return false;
}

std::atomic<uint64_t> g_mo_foreign_us{0}, g_mo_munmap_us{0}, g_mo_map_us{0};   // time inside map_over's steps (diagnostic)
bool map_over(uint64_t address, int64_t physical, uint64_t size, Access a) {
    const auto m0 = std::chrono::steady_clock::now();
    if (foreign_mapping(address, size)) return false;
    const auto m1 = std::chrono::steady_clock::now();
    munmap(reinterpret_cast<void*>(address), size);
    const auto m2 = std::chrono::steady_clock::now();
    void* where = reinterpret_cast<void*>(address);
    const int result = sceKernelMapDirectMemory(&where, size, console_protection(a == kNone ? kReadWrite : a),
                                                PS5_KERNEL_MAP_FIXED | kMapNoOverwrite, physical, kChunk);
    const auto m3 = std::chrono::steady_clock::now();
    const auto us = [](auto x, auto y) { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(y - x).count()); };
    g_mo_foreign_us += us(m0, m1);
    g_mo_munmap_us += us(m1, m2);
    g_mo_map_us += us(m2, m3);
    if (result == 0 && where == reinterpret_cast<void*>(address)) return true;
    reserve_exactly(address, size);   // keep the range ours
    return false;
}

// The reverse: the range goes back to being reserved, its memory unmapped.
void unmap_to_reserved(uint64_t address, uint64_t size) {
    munmap(reinterpret_cast<void*>(address), size);
    reserve_exactly(address, size);
}

// ---- per-page state -------------------------------------------------------------------------------
bool page_committed(const Region& r, uint64_t address) {
    if (r.section) return r.section->test((r.offset + address - r.base) / kPage);
    auto it = g_chunks.find(align_down(address, kChunk));
    return it != g_chunks.end() && (it->second.committed >> ((address % kChunk) / kPage) & 1);
}

Access page_access(const Region& r, uint64_t address) {
    auto it = g_chunks.find(align_down(address, kChunk));
    return it == g_chunks.end() ? r.allocation : it->second.access[(address % kChunk) / kPage];
}

bool chunk_backed(const Region& r, uint64_t chunk) {
    if (r.section) return r.section->physical.count(r.offset + chunk - r.base) != 0;
    auto it = g_chunks.find(chunk);
    return it != g_chunks.end() && it->second.physical >= 0;
}

Chunk& chunk_of(const Region& r, uint64_t chunk) {
    auto [it, made] = g_chunks.try_emplace(chunk);
    if (made) std::fill(std::begin(it->second.access), std::end(it->second.access), r.allocation);
    return it->second;
}

// Apply the console protection of every 16 KiB page of [start, end) in a region, from the 4 KiB state.
void apply(const Region& r, uint64_t start, uint64_t end) {
    for (uint64_t host = align_down(start, kHostPage); host < end; host += kHostPage) {
        if (!chunk_backed(r, align_down(host, kChunk))) continue;
        // The most permissive access of the committed 4 KiB pages in it: a module's read-only data and its writable data
        // share a 16 KiB page when the boundary is only 4 KiB aligned (Kirby's sdk at +0xda9000), and the strictest access
        // there faulted the guest's dynamic linker on its first write (2026-12-13). A wider page only loses a fault
        // that the guest would not have taken on Horizon's own boundaries anyway.
        Access a = kNone;
        bool any = false;
        for (uint64_t p = host; p < host + kHostPage; p += kPage) {
            if (!page_committed(r, p)) continue;
            any = true;
            a = std::max(a, page_access(r, p));
        }
        sceKernelMprotect(reinterpret_cast<void*>(host), kHostPage, console_protection(any ? a : kNone));
    }
}

// ---- commit and decommit --------------------------------------------------------------------------
// Back every chunk of [start, end) that has no memory yet, in runs of adjacent chunks (one allocation
// each). Fresh memory is zeroed, as committed memory is on Windows. Under the lock.
bool back_private(const Region& r, uint64_t start, uint64_t end) {
    uint64_t chunk = align_down(start, kChunk);
    while (chunk < end) {
        if (chunk_backed(r, chunk)) {
            chunk += kChunk;
            continue;
        }
        uint64_t run_end = chunk + kChunk;
        while (run_end < end && !chunk_backed(r, run_end)) run_end += kChunk;
        const uint64_t count = (run_end - chunk) / kChunk;
        const auto t0 = std::chrono::steady_clock::now();
        const int64_t physical = allocate_direct(count);
        const auto t1 = std::chrono::steady_clock::now();
        if (physical < 0) {
            SetLastError(ERROR_COMMITMENT_LIMIT);
            return false;
        }
        if (!map_over(chunk, physical, run_end - chunk, kReadWrite)) {
            release_direct(physical, count * kChunk);
            SetLastError(ERROR_INVALID_ADDRESS);
            return false;
        }
        const auto t2 = std::chrono::steady_clock::now();
        std::memset(reinterpret_cast<void*>(chunk), 0, run_end - chunk);
        {
            // kar-ns2-ps5-recomp: committing costs ~150 us per 64 KiB granule (the menu movie swap maps ~256 MiB per selection and the
            // game stops for 0.75 s): totals per step, a line for every 1024 runs (80 lines at most). map_over's own steps are in g_mo_*.
            const auto t3 = std::chrono::steady_clock::now();
            const auto us = [](auto a, auto b) { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(b - a).count()); };
            static std::atomic<uint64_t> n{0}, mb{0}, alloc_us{0}, map_us{0}, zero_us{0};
            static std::atomic<int> logged{0};
            mb += (run_end - chunk) >> 20;
            alloc_us += us(t0, t1);
            map_us += us(t1, t2);
            zero_us += us(t2, t3);
            if ((n.fetch_add(1) + 1) % 1024 == 0 && logged.fetch_add(1) < 80)
                NXLOG_W("ps5.memory",
                        "commit totals after %llu runs, %llu MiB: allocate direct %llu us, map over %llu us (foreign check %llu, munmap %llu, map direct %llu), zero %llu us",
                        static_cast<unsigned long long>(n.load()), static_cast<unsigned long long>(mb.load()), static_cast<unsigned long long>(alloc_us.load()),
                        static_cast<unsigned long long>(map_us.load()), static_cast<unsigned long long>(g_mo_foreign_us.load()),
                        static_cast<unsigned long long>(g_mo_munmap_us.load()), static_cast<unsigned long long>(g_mo_map_us.load()),
                        static_cast<unsigned long long>(zero_us.load()));
        }
        for (uint64_t i = 0; i < count; ++i) {
            Chunk& c = chunk_of(r, chunk + i * kChunk);
            c.physical = physical + int64_t(i * kChunk);
            c.committed = 0;
        }
        chunk = run_end;
    }
    return true;
}

// The same for a section: new chunks are mapped into every view that covers them.
bool back_section(Section* s, uint64_t offset_start, uint64_t offset_end) {
    uint64_t chunk = align_down(offset_start, kChunk);
    while (chunk < offset_end) {
        if (s->physical.count(chunk)) {
            chunk += kChunk;
            continue;
        }
        uint64_t run_end = chunk + kChunk;
        while (run_end < offset_end && !s->physical.count(run_end)) run_end += kChunk;
        const uint64_t count = (run_end - chunk) / kChunk;
        const int64_t physical = allocate_direct(count);
        if (physical < 0) {
            SetLastError(ERROR_COMMITMENT_LIMIT);
            return false;
        }
        bool zeroed = false;
        for (uint64_t view : s->views) {
            const Region& v = g_regions.at(view);
            // The part of the run this view shows.
            const uint64_t lo = std::max(chunk, v.offset), hi = std::min(run_end, v.offset + v.size);
            if (lo >= hi) continue;
            const uint64_t at = v.base + (lo - v.offset);
            if (!map_over(at, physical + int64_t(lo - chunk), hi - lo, kReadWrite)) continue;
            if (!zeroed && lo == chunk && hi == run_end) {
                std::memset(reinterpret_cast<void*>(at), 0, hi - lo);
                zeroed = true;
            }
        }
        if (!zeroed) {
            // No view shows the whole run: zero it through a mapping of its own.
            void* temp = nullptr;
            if (sceKernelMapDirectMemory(&temp, run_end - chunk, console_protection(kReadWrite), 0, physical, kChunk) == 0) {
                std::memset(temp, 0, run_end - chunk);
                munmap(temp, run_end - chunk);
            }
        }
        for (uint64_t i = 0; i < count; ++i) s->physical[chunk + i * kChunk] = physical + int64_t(i * kChunk);
        chunk = run_end;
    }
    return true;
}

bool commit(Region& r, uint64_t start, uint64_t end, Access a) {
    if (r.section) {
        const uint64_t off0 = r.offset + (start - r.base), off1 = r.offset + (end - r.base);
        if (!back_section(r.section, off0, off1)) return false;
        for (uint64_t p = off0 / kPage; p < off1 / kPage; ++p) r.section->set(p);
        for (uint64_t p = start; p < end; p += kPage) chunk_of(r, align_down(p, kChunk)).access[(p % kChunk) / kPage] = a;
        for (uint64_t view : r.section->views) {
            const Region& v = g_regions.at(view);
            const uint64_t lo = std::max(off0, v.offset), hi = std::min(off1, v.offset + v.size);
            if (lo < hi) apply(v, v.base + (lo - v.offset), v.base + (hi - v.offset));
        }
        return true;
    }
    if (!back_private(r, start, end)) return false;
    for (uint64_t p = start; p < end; p += kPage) {
        Chunk& c = chunk_of(r, align_down(p, kChunk));
        const int i = int((p % kChunk) / kPage);
        c.committed |= uint16_t(1u << i);
        c.access[i] = a;
    }
    apply(r, start, end);
    return true;
}

// Private regions only (a view's pages are the section's). Contents are discarded: a chunk with no
// committed page left gives its memory back; pages decommitted inside a chunk that stays are zeroed.
void decommit(Region& r, uint64_t start, uint64_t end) {
    for (uint64_t chunk = align_down(start, kChunk); chunk < end; chunk += kChunk) {
        auto it = g_chunks.find(chunk);
        if (it == g_chunks.end()) continue;
        Chunk& c = it->second;
        for (uint64_t p = std::max(start, chunk); p < std::min(end, chunk + kChunk); p += kPage)
            c.committed &= uint16_t(~(1u << ((p % kChunk) / kPage)));
        if (c.physical < 0) continue;
        if (!c.committed) {
            unmap_to_reserved(chunk, kChunk);
            release_direct(c.physical, kChunk);
            c.physical = -1;
            continue;
        }
        const uint64_t lo = std::max(start, chunk), hi = std::min(end, chunk + kChunk);
        sceKernelMprotect(reinterpret_cast<void*>(align_down(lo, kHostPage)), align_up(hi, kHostPage) - align_down(lo, kHostPage),
                          console_protection(kReadWrite));
        std::memset(reinterpret_cast<void*>(lo), 0, hi - lo);
        apply(r, lo, hi);
    }
}

void release_private(Region& r) {
    for (auto it = g_chunks.lower_bound(r.base); it != g_chunks.end() && it->first < r.base + r.size;) {
        if (it->second.physical >= 0) release_direct(it->second.physical, kChunk);
        it = g_chunks.erase(it);
    }
    give_back(r.base, r.size);
}

// ---- queries --------------------------------------------------------------------------------------
// A run of pages from `address` in a region that share commit state and protection.
void describe(const Region& r, uint64_t address, MEMORY_BASIC_INFORMATION* info) {
    const uint64_t page = align_down(address, kPage), end = r.base + r.size;
    const bool committed = page_committed(r, page);
    const Access a = committed ? page_access(r, page) : kNone;
    uint64_t next = page + kPage;
    while (next < end) {
        // Whole chunks with no record are uncommitted with the region's protection: skip them at once.
        if (!r.section && !committed && next % kChunk == 0 && !g_chunks.count(next)) {
            auto it = g_chunks.lower_bound(next);
            next = it == g_chunks.end() ? end : std::min(end, it->first);
            continue;
        }
        // The same in a view, 64 pages of the section's commit bits at a time.
        if (r.section) {
            const uint64_t sp = (r.offset + next - r.base) / kPage;
            const uint64_t word = r.section->committed[sp >> 6];
            if (sp % 64 == 0 && next + 64 * kPage <= end && (committed ? word == ~0ull : word == 0) &&
                (!committed || !g_chunks.count(align_down(next, kChunk)))) {
                if (!committed) {
                    next += 64 * kPage;
                    continue;
                }
            }
        }
        if (page_committed(r, next) != committed || (committed && page_access(r, next) != a)) break;
        next += kPage;
    }
    info->BaseAddress = reinterpret_cast<PVOID>(page);
    info->AllocationBase = reinterpret_cast<PVOID>(r.base);
    info->AllocationProtect = protect_of(r.allocation);
    info->RegionSize = next - page;
    info->State = committed ? MEM_COMMIT : MEM_RESERVE;
    info->Protect = committed ? protect_of(a) : 0;
    info->Type = r.section ? MEM_MAPPED : MEM_PRIVATE;
}

// Memory this file did not make: a mapping the console reports, else free address space up to the
// next 1 GiB boundary or the next region of ours if the console would let it be reserved, else
// "reserved" (taken by something that cannot be seen from here, or not available to titles).
void describe_foreign(uint64_t address, MEMORY_BASIC_INFORMATION* info) {
    std::memset(info, 0, sizeof(*info));
    if (held(address, 1)) {   // free to the runtime, up to the hold's end or the next region of ours
        const uint64_t base = align_down(address, kPage);
        uint64_t limit = hold_end(address);
        auto next = g_regions.upper_bound(base);
        if (next != g_regions.end()) limit = std::min(limit, next->second.base);
        info->BaseAddress = reinterpret_cast<PVOID>(base);
        info->RegionSize = limit - base;
        info->State = MEM_FREE;
        info->Protect = PAGE_NOACCESS;
        return;
    }
    void *start = nullptr, *end = nullptr;
    uint32_t protection = 0;
    if (sceKernelQueryMemoryProtection(reinterpret_cast<void*>(address), &start, &end, &protection) == 0 && start &&
        end > start) {
        const Access a = (protection & PS5_KERNEL_PROT_CPU_WRITE) ? kReadWrite
                       : (protection & PS5_KERNEL_PROT_CPU_READ) ? kRead : kNone;
        info->BaseAddress = info->AllocationBase = start;
        info->RegionSize = reinterpret_cast<uint64_t>(end) - reinterpret_cast<uint64_t>(start);
        info->State = MEM_COMMIT;
        info->Protect = info->AllocationProtect = protect_of(a);
        info->Type = MEM_PRIVATE;
        return;
    }
    const uint64_t base = align_down(address, kChunk);
    uint64_t limit = align_down(base, 1ull << 30) + (1ull << 30);
    auto next = g_regions.upper_bound(base);
    if (next != g_regions.end()) limit = std::min(limit, next->second.base);
    for (uint64_t size : {limit - base, kChunk}) {
        if (size == 0 || size > limit - base) continue;
        if (reserve_exactly(base, size)) {
            munmap(reinterpret_cast<void*>(base), size);
            info->BaseAddress = reinterpret_cast<PVOID>(base);
            info->RegionSize = size;
            info->State = MEM_FREE;
            info->Protect = PAGE_NOACCESS;
            return;
        }
    }
    info->BaseAddress = info->AllocationBase = reinterpret_cast<PVOID>(base);
    info->RegionSize = kChunk;
    info->State = MEM_RESERVE;
    info->Type = MEM_PRIVATE;
}

Section::~Section() {
    for (auto& [offset, physical] : this->physical) release_direct(physical, kChunk);
}

}  // namespace

// ---- holds (win32_api.h) ---------------------------------------------------------------------------
bool nxrt_ps5_hold_free_range(uint64_t base, uint64_t size) {
    std::lock_guard lock(g_mutex);
    if (base % kChunk || size % kChunk || size == 0) return false;
    if (!reserve_exactly(base, size)) return false;   // the range must be free now
    g_holds[base] = base + size;
    return true;
}

// ---- the Win32 functions --------------------------------------------------------------------------
LPVOID VirtualAlloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect) {
    std::lock_guard lock(g_mutex);
    const Access a = access_of(protect);
    if (type & MEM_RESERVE) {
        const uint64_t base = align_down(reinterpret_cast<uint64_t>(address), kChunk);
        const uint64_t length = align_up(reinterpret_cast<uint64_t>(address) + size, kChunk) - base;
        uint64_t at = base;
        if (base) {
            if (!reserve_fixed(base, length)) {
                SetLastError(ERROR_INVALID_ADDRESS);
                return nullptr;
            }
        } else if (!(at = reserve_anywhere(length))) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return nullptr;
        }
        Region& r = g_regions[at];
        r = Region{at, length, a, nullptr, 0};
        if ((type & MEM_COMMIT) && !commit(r, at, at + length, a)) {
            release_private(r);
            g_regions.erase(at);
            return nullptr;
        }
        return reinterpret_cast<LPVOID>(at);
    }
    if (type & MEM_COMMIT) {
        const uint64_t start = align_down(reinterpret_cast<uint64_t>(address), kPage);
        const uint64_t end = align_up(reinterpret_cast<uint64_t>(address) + size, kPage);
        Region* r = region_at(start);
        if (!r || end > r->base + r->size) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return nullptr;
        }
        return commit(*r, start, end, a) ? reinterpret_cast<LPVOID>(start) : nullptr;
    }
    if (type & MEM_RESET) return address;   // a hint that the contents are not needed: nothing to do
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
}

BOOL VirtualFree(LPVOID address, SIZE_T size, DWORD type) {
    std::lock_guard lock(g_mutex);
    const uint64_t at = reinterpret_cast<uint64_t>(address);
    if (type & MEM_RELEASE) {
        auto it = g_regions.find(at);
        if (it == g_regions.end() || it->second.section || size != 0) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        release_private(it->second);
        g_regions.erase(it);
        return TRUE;
    }
    if (type & MEM_DECOMMIT) {
        Region* r = region_at(at);
        if (!r || r->section) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return FALSE;
        }
        const uint64_t start = align_down(at, kPage);
        const uint64_t end = size ? align_up(at + size, kPage) : r->base + r->size;
        decommit(*r, start, std::min(end, r->base + r->size));
        return TRUE;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

BOOL VirtualProtect(LPVOID address, SIZE_T size, DWORD protect, PDWORD old_protect) {
    std::lock_guard lock(g_mutex);
    const uint64_t start = align_down(reinterpret_cast<uint64_t>(address), kPage);
    const uint64_t end = align_up(reinterpret_cast<uint64_t>(address) + size, kPage);
    const Access a = access_of(protect);
    Region* r = region_at(start);
    if (!r) {
        // Memory of the program itself (its data, a host stack): the console's call, rounded out.
        MEMORY_BASIC_INFORMATION info{};
        describe_foreign(start, &info);
        if (old_protect) *old_protect = info.State == MEM_COMMIT ? info.Protect : PAGE_NOACCESS;
        if (sceKernelMprotect(reinterpret_cast<void*>(align_down(start, kHostPage)),
                              align_up(end, kHostPage) - align_down(start, kHostPage), console_protection(a)) != 0) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return FALSE;
        }
        return TRUE;
    }
    if (end > r->base + r->size) {
        SetLastError(ERROR_INVALID_ADDRESS);
        return FALSE;
    }
    for (uint64_t p = start; p < end; p += kPage) {
        if (!page_committed(*r, p)) {   // as on Windows: every page has to be committed
            SetLastError(ERROR_INVALID_ADDRESS);
            return FALSE;
        }
    }
    if (old_protect) *old_protect = protect_of(page_access(*r, start));
    for (uint64_t p = start; p < end; p += kPage) chunk_of(*r, align_down(p, kChunk)).access[(p % kChunk) / kPage] = a;
    apply(*r, start, end);
    return TRUE;
}

SIZE_T VirtualQuery(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length) {
    if (!info || length < sizeof(*info)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    std::lock_guard lock(g_mutex);
    const uint64_t at = reinterpret_cast<uint64_t>(address);
    if (const Region* r = region_at(at)) describe(*r, at, info);
    else describe_foreign(at, info);
    return sizeof(*info);
}

HANDLE CreateFileMappingW(HANDLE file, LPSECURITY_ATTRIBUTES, DWORD protect, DWORD size_high, DWORD size_low, LPCWSTR) {
    if (file != INVALID_HANDLE_VALUE) {   // only memory sections: the runtime maps no files
        SetLastError(ERROR_NOT_SUPPORTED);
        return nullptr;
    }
    const uint64_t size = align_up(uint64_t(size_high) << 32 | size_low, kChunk);
    if (!size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    auto* s = new Section;
    s->size = size;
    s->committed.assign(size / kPage / 64 + 1, 0);
    if (!(protect & SEC_RESERVE)) {   // SEC_COMMIT, the default: every page is committed now
        std::lock_guard lock(g_mutex);
        if (!back_section(s, 0, size)) {
            delete s;
            return nullptr;
        }
        for (uint64_t p = 0; p < size / kPage; ++p) s->set(p);
    }
    SetLastError(ERROR_SUCCESS);
    return s;
}

HANDLE CreateFileMappingA(HANDLE file, LPSECURITY_ATTRIBUTES a, DWORD protect, DWORD size_high, DWORD size_low, LPCSTR) {
    return CreateFileMappingW(file, a, protect, size_high, size_low, nullptr);
}

LPVOID MapViewOfFileEx(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address) {
    auto* s = as<Section>(mapping);
    const uint64_t offset = uint64_t(offset_high) << 32 | offset_low;
    if (!s || offset % kChunk || offset >= s->size) {
        SetLastError(s ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
        return nullptr;
    }
    const uint64_t length = align_up(size ? size : s->size - offset, kChunk);
    if (offset + length > s->size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    std::lock_guard lock(g_mutex);
    uint64_t at = reinterpret_cast<uint64_t>(address);
    if (at) {
        if (at % kChunk || !reserve_fixed(at, length)) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return nullptr;
        }
    } else if (!(at = reserve_anywhere(length))) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    const Access a = (access & FILE_MAP_WRITE) ? kReadWrite : kRead;
    Region& r = g_regions[at];
    r = Region{at, length, a, s, offset};
    s->refs.fetch_add(1);
    s->views.push_back(at);
    // Show what the section already has.
    for (auto it = s->physical.lower_bound(offset); it != s->physical.end() && it->first < offset + length; ++it)
        map_over(at + (it->first - offset), it->second, kChunk, a);
    apply(r, at, at + length);
    return reinterpret_cast<LPVOID>(at);
}

LPVOID MapViewOfFile(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size) {
    return MapViewOfFileEx(mapping, access, offset_high, offset_low, size, nullptr);
}

BOOL UnmapViewOfFile(LPCVOID address) {
    Section* s = nullptr;
    {
        std::lock_guard lock(g_mutex);
        auto it = g_regions.find(reinterpret_cast<uint64_t>(address));
        if (it == g_regions.end() || !it->second.section) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return FALSE;
        }
        const Region r = it->second;
        g_regions.erase(it);
        for (auto c = g_chunks.lower_bound(r.base); c != g_chunks.end() && c->first < r.base + r.size;) c = g_chunks.erase(c);
        give_back(r.base, r.size);
        s = r.section;
        s->views.erase(std::remove(s->views.begin(), s->views.end(), r.base), s->views.end());
    }
    win32::release(s);   // outside the lock: the last reference frees the section's memory
    return TRUE;
}

UINT GetWriteWatch(DWORD, PVOID, SIZE_T, PVOID*, ULONG_PTR* count, LPDWORD) {
    if (count) *count = 0;
    SetLastError(ERROR_NOT_SUPPORTED);
    return 1;
}

UINT ResetWriteWatch(LPVOID, SIZE_T) {
    SetLastError(ERROR_NOT_SUPPORTED);
    return 1;
}

BOOL IsBadReadPtr(const void* address, UINT_PTR size) {
    uint64_t at = reinterpret_cast<uint64_t>(address);
    const uint64_t end = at + (size ? size : 1);
    while (at < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(at), &info, sizeof info) || info.State != MEM_COMMIT ||
            info.Protect == PAGE_NOACCESS)
            return TRUE;
        const uint64_t next = reinterpret_cast<uint64_t>(info.BaseAddress) + info.RegionSize;
        if (next <= at) return TRUE;
        at = next;
    }
    return FALSE;
}

BOOL ReadProcessMemory(HANDLE, LPCVOID address, LPVOID buffer, SIZE_T size, SIZE_T* read) {
    if (read) *read = 0;
    if (IsBadReadPtr(address, size)) {
        SetLastError(299);   // ERROR_PARTIAL_COPY
        return FALSE;
    }
    std::memcpy(buffer, address, size);
    if (read) *read = size;
    return TRUE;
}

BOOL FlushInstructionCache(HANDLE, LPCVOID, SIZE_T) { return TRUE; }

#include "psapi.h"

BOOL GetProcessMemoryInfo(HANDLE, PPROCESS_MEMORY_COUNTERS counters, DWORD size) {
    if (!counters || size < sizeof(PROCESS_MEMORY_COUNTERS)) return FALSE;
    const DWORD cb = size;
    std::memset(counters, 0, size);
    counters->cb = cb;
    const uint64_t direct = g_direct_bytes.load(std::memory_order_relaxed);
    counters->WorkingSetSize = counters->PeakWorkingSetSize = direct;
    counters->PagefileUsage = counters->PeakPagefileUsage = direct;
    if (size >= sizeof(PROCESS_MEMORY_COUNTERS_EX)) reinterpret_cast<PROCESS_MEMORY_COUNTERS_EX*>(counters)->PrivateUsage = direct;
    return TRUE;
}

// kar-ns2-ps5-recomp: scratch cover for guest memory just given back (svc_memory.cpp's quarantine). The renderer reads and
// the GPU writes guest pages a little after the guest unmapped them (n2den replays behind the guest): a released granule is
// covered for a moment by one shared 64 KiB block of direct memory, CPU and GPU read-write, so a late read finds bytes and
// a late write lands nowhere that matters, instead of a page fault (runs 1797299893 and 1797309725: HashGuestBytes).
// Only inside a hold (the guest's window), only over the hold's reservation.
namespace {
int64_t g_scratch = -1;
}
namespace {
bool scratch_cover_locked(uint64_t address, uint64_t size);
}

bool nxrt_ps5_scratch_cover(uint64_t address, uint64_t size) {
    std::lock_guard lock(g_mutex);
    return scratch_cover_locked(address, size);
}

// The same from a fault handler: never waits (the faulting thread may hold the lock), false when it is taken.
bool nxrt_ps5_scratch_cover_try(uint64_t address, uint64_t size) {
    std::unique_lock lock(g_mutex, std::try_to_lock);
    return lock.owns_lock() && scratch_cover_locked(address, size);
}

namespace {
bool scratch_cover_locked(uint64_t address, uint64_t size) {
    if (address % kChunk || size % kChunk || !held(address, size)) return false;
    for (uint64_t at = address; at < address + size; at += kChunk)
        if (region_at(at)) return false;   // taken again already
    if (g_scratch < 0) {
        g_scratch = allocate_direct(1);
        if (g_scratch < 0) return false;
        void* temp = nullptr;
        if (sceKernelMapDirectMemory(&temp, kChunk, console_protection(kReadWrite), 0, g_scratch, kChunk) == 0) {
            std::memset(temp, 0, kChunk);
            munmap(temp, kChunk);
        }
    }
    munmap(reinterpret_cast<void*>(address), size);   // our own reservation: as map_over does, then never over anything
    for (uint64_t at = address; at < address + size; at += kChunk) {
        void* where = reinterpret_cast<void*>(at);
        if (sceKernelMapDirectMemory(&where, kChunk, console_protection(kReadWrite), PS5_KERNEL_MAP_FIXED | kMapNoOverwrite,
                                     g_scratch, kChunk) != 0 ||
            where != reinterpret_cast<void*>(at)) {
            munmap(reinterpret_cast<void*>(address), size);
            reserve_exactly(address, size);   // back to the plain reservation
            return false;
        }
    }
    return true;
}
}  // namespace

void nxrt_ps5_scratch_uncover(uint64_t address, uint64_t size) {
    std::lock_guard lock(g_mutex);
    if (!held(address, size)) return;
    // A path that maps there without the quarantine's knowledge replaced the cover already: never unmap its memory.
    for (uint64_t at = address; at < address + size; at += kChunk)
        if (region_at(at)) return;
    munmap(reinterpret_cast<void*>(address), size);
    reserve_exactly(address, size);
}

// kar-ns2-ps5-recomp: what the console's memory looks like (memguard's PS5 line). `ours`: direct memory this file holds;
// `largest_free`: the largest free run of direct memory left; `flexible_free`: free flexible memory (pthread stacks, libc).
void nxrt_ps5_memory_report(uint64_t* ours, uint64_t* largest_free, uint64_t* total, uint64_t* flexible_free) {
    *ours = g_direct_bytes.load(std::memory_order_relaxed);
    *total = uint64_t(sceKernelGetDirectMemorySize());
    int64_t start = 0;
    size_t available = 0;
    if (sceKernelAvailableDirectMemorySize(0, int64_t(*total), 0x10000, &start, &available) != 0) available = 0;
    *largest_free = available;
    size_t flex = 0;
    if (sceKernelAvailableFlexibleMemorySize(&flex) != 0) flex = 0;
    *flexible_free = flex;
}

#if __has_include(<ps5platform/heap.h>) && !defined(NXRT_PS5_HOST_TEST)
#include <ps5platform/heap.h>
// The platform's heap (malloc, operator new: n2den's and RADV's host allocations), in direct memory of its own.
void nxrt_ps5_heap_report(uint64_t* mapped, uint64_t* peak, uint64_t* fallbacks) {
    struct ps5_heap_stats stats{};
    ps5_heap_stats(&stats);
    *mapped = stats.mapped_bytes;
    *peak = stats.peak_bytes;
    *fallbacks = stats.libc_fallbacks;
}
// kar-ns2-ps5-recomp: gives back the heap's free tops and empty segments (an SDK with PS5_HEAP_TRIM: the platform
// layer's commit 55a2de0, made for exactly this, a recompiled game's renderer bursting and leaving its heap mapped).
bool nxrt_ps5_heap_trim(uint64_t* in_use, uint64_t* before, uint64_t* after) {
#if defined(PS5_HEAP_TRIM)
    struct ps5_heap_stats stats{};
    ps5_heap_stats(&stats);
    *before = stats.mapped_bytes;
    *in_use = stats.in_use_bytes;
    ps5_heap_trim();
    ps5_heap_stats(&stats);
    *after = stats.mapped_bytes;
    return true;
#else
    *in_use = *before = *after = 0;
    return false;
#endif
}
#else
void nxrt_ps5_heap_report(uint64_t* mapped, uint64_t* peak, uint64_t* fallbacks) { *mapped = *peak = *fallbacks = 0; }
bool nxrt_ps5_heap_trim(uint64_t* in_use, uint64_t* before, uint64_t* after) { *in_use = *before = *after = 0; return false; }
#endif

// kar-ns2-ps5-recomp: where at start the malloc heap and the compat layer's direct memory grow (memory diagnostics).
void nxrt_ps5_heap_mark(const char* what) {
    static std::atomic<uint64_t> last_heap{0}, last_direct{0};
    uint64_t mapped = 0, peak = 0, fallbacks = 0;
    nxrt_ps5_heap_report(&mapped, &peak, &fallbacks);
    const uint64_t direct = g_direct_bytes.load(std::memory_order_relaxed);
    const uint64_t h0 = last_heap.exchange(mapped), d0 = last_direct.exchange(direct);
    NXLOG_I("memory", "mark %s: malloc heap %.0f MB (%+.0f), runtime direct %.0f MB (%+.0f)", what, mapped / 1048576.0,
            (double(mapped) - double(h0)) / 1048576.0, direct / 1048576.0, (double(direct) - double(d0)) / 1048576.0);
}
