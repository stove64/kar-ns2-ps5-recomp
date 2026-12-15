#include <sys/mman.h>
// SPDX-License-Identifier: GPL-3.0-or-later
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstring>
#include "windows.h"
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s (error %u)\n", __FILE__, __LINE__, #c, (unsigned)GetLastError()); ++fails; } } while (0)
static sigjmp_buf jb;
static void on_segv(int) { siglongjmp(jb, 1); }
static bool faults_on_write(void* p) {
  struct sigaction a{}, old{}; a.sa_handler = on_segv; sigaction(SIGSEGV, &a, &old);
  bool f = false; if (sigsetjmp(jb, 1)) f = true; else *(volatile char*)p = 1;
  sigaction(SIGSEGV, &old, nullptr); return f; }
static bool faults_on_read(void* p) {
  struct sigaction a{}, old{}; a.sa_handler = on_segv; sigaction(SIGSEGV, &a, &old);
  bool f = false; if (sigsetjmp(jb, 1)) f = true; else (void)*(volatile char*)p;
  sigaction(SIGSEGV, &old, nullptr); return f; }
int main() {
  const uint64_t kHeap = 0x7800000000ull, kAlias = 0x2400000000ull;
  // 1. memory.cpp's heap: a SEC_RESERVE section with a primary view at kHeapBase.
  HANDLE sec = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, 256u << 20, nullptr);
  CHECK(sec);
  void* v = MapViewOfFileEx(sec, FILE_MAP_ALL_ACCESS, 0, 0, 256u << 20, (void*)kHeap);
  CHECK(v == (void*)kHeap);
  MEMORY_BASIC_INFORMATION mi{};
  CHECK(VirtualQuery(v, &mi, sizeof mi) == sizeof mi && mi.State == MEM_RESERVE && mi.RegionSize == (256u << 20));
  CHECK(faults_on_read((char*)v + 0x5000));            // not committed: no access
  // 2. commit one 4 KiB page; the page reads zero and writes.
  CHECK(VirtualAlloc((char*)v + 0x5000, 0x1000, MEM_COMMIT, PAGE_READWRITE) == (char*)v + 0x5000);
  CHECK(*(volatile uint64_t*)((char*)v + 0x5000) == 0);
  *(volatile uint64_t*)((char*)v + 0x5008) = 0x1234;
  CHECK(VirtualQuery((char*)v + 0x5000, &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.RegionSize == 0x1000 && mi.Protect == PAGE_READWRITE);
  CHECK(VirtualQuery((char*)v + 0x6000, &mi, sizeof mi) && mi.State == MEM_RESERVE);
  // 3. an alias view at the alias region sees the same page; committing through it shows in the primary.
  void* a = MapViewOfFileEx(sec, FILE_MAP_ALL_ACCESS, 0, 0, 1u << 20, (void*)kAlias);
  CHECK(a == (void*)kAlias);
  CHECK(*(volatile uint64_t*)((char*)a + 0x5008) == 0x1234);
  CHECK(VirtualAlloc((char*)a + 0x20000, 0x1000, MEM_COMMIT, PAGE_READWRITE));
  *(volatile uint64_t*)((char*)a + 0x20000) = 77;
  CHECK(*(volatile uint64_t*)((char*)v + 0x20000) == 77);
  // 4. protection: read-only through the primary view faults on write, reads still work.
  DWORD old = 0;
  CHECK(VirtualProtect((char*)v + 0x5000, 0x1000, PAGE_READONLY, &old) && old == PAGE_READWRITE);
  CHECK(faults_on_write((char*)v + 0x5000));
  CHECK(!faults_on_read((char*)v + 0x5000));
  CHECK(VirtualProtect((char*)v + 0x5000, 0x1000, PAGE_READWRITE, &old) && old == PAGE_READONLY);
  CHECK(!faults_on_write((char*)v + 0x5000));
  // 4b. a 16 KiB console page holding read-only and writable 4 KiB pages (a module's data starting 4 KiB-aligned) takes
  //     the most permissive access: writes to the writable part must not fault. The bookkeeping keeps each page's own.
  CHECK(VirtualAlloc((char*)v + 0x40000, 0x4000, MEM_COMMIT, PAGE_READWRITE));
  CHECK(VirtualProtect((char*)v + 0x40000, 0x1000, PAGE_READONLY, &old) && old == PAGE_READWRITE);
  CHECK(!faults_on_write((char*)v + 0x41000));
  CHECK(VirtualQuery((char*)v + 0x40000, &mi, sizeof mi) && mi.Protect == PAGE_READONLY && mi.RegionSize == 0x1000);
  // 5. a big commit in one go (64 MiB), then query it as one run.
  CHECK(VirtualAlloc((char*)v + (128u << 20), 64u << 20, MEM_COMMIT, PAGE_READWRITE));
  CHECK(VirtualQuery((char*)v + (128u << 20), &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.RegionSize == (64u << 20));
  // 6. unmap the alias, the primary keeps working; unmap the primary and close.
  CHECK(UnmapViewOfFile(a));
  CHECK(*(volatile uint64_t*)((char*)v + 0x20000) == 77);
  CHECK(UnmapViewOfFile(v));
  CHECK(CloseHandle(sec));
  // 7. private memory: reserve at a fixed address, commit, decommit (zeroed again), release.
  const uint64_t kStack = 0x7C00000000ull;
  void* p = VirtualAlloc((void*)kStack, 16u << 20, MEM_RESERVE, PAGE_NOACCESS);
  CHECK(p == (void*)kStack);
  CHECK(!VirtualAlloc((void*)kStack, 1u << 20, MEM_RESERVE, PAGE_NOACCESS));   // taken
  CHECK(VirtualAlloc((char*)p + 0x10000, 0x20000, MEM_COMMIT, PAGE_READWRITE));
  std::memset((char*)p + 0x10000, 0xAB, 0x20000);
  CHECK(VirtualFree((char*)p + 0x10000, 0x10000, MEM_DECOMMIT));
  CHECK(VirtualQuery((char*)p + 0x10000, &mi, sizeof mi) && mi.State == MEM_RESERVE && mi.RegionSize >= 0x10000);
  CHECK(faults_on_read((char*)p + 0x10000));
  CHECK(*(volatile uint8_t*)((char*)p + 0x20000) == 0xAB);
  CHECK(VirtualAlloc((char*)p + 0x10000, 0x1000, MEM_COMMIT, PAGE_READWRITE));
  CHECK(*(volatile uint8_t*)((char*)p + 0x10000) == 0);   // fresh memory reads zero
  CHECK(VirtualFree(p, 0, MEM_RELEASE));
  CHECK(VirtualQuery(p, &mi, sizeof mi) && mi.State == MEM_FREE);
  // 8. reserve + commit at once, anywhere.
  void* q = VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  CHECK(q); if (q) { *(volatile int*)q = 5; CHECK(VirtualFree(q, 0, MEM_RELEASE)); }
  // 9. foreign memory: our own stack is committed, an unused range is free.
  int local = 0;
  CHECK(VirtualQuery(&local, &mi, sizeof mi) && mi.State == MEM_COMMIT);
  CHECK(VirtualQuery((void*)0x5000000000ull, &mi, sizeof mi) && mi.State == MEM_FREE && mi.RegionSize > 0);
  CHECK(!IsBadReadPtr(&local, 4));
  CHECK(IsBadReadPtr((void*)0x5000000000ull, 4));
  // 10. a hold (the guest's alias window on the console): free to VirtualQuery, closed to the console's own choices, open to
  //     a fixed-address reservation or view, and back in the hold once that is released.
  {
    const uint64_t kHold = 0x5000000000ull, kHoldSize = 1ull << 30;
    CHECK(nxrt_ps5_hold_free_range(kHold, kHoldSize));
    CHECK(!nxrt_ps5_hold_free_range(kHold, kHoldSize));                       // not free any more: refused
    CHECK(VirtualQuery((void*)(kHold + 0x123000), &mi, sizeof mi) && mi.State == MEM_FREE &&
          (uint64_t)mi.BaseAddress + mi.RegionSize == kHold + kHoldSize);
    bool landed_inside = false;                                               // anywhere: never inside the hold
    void* many[64];
    for (auto& m : many) {
      m = VirtualAlloc(nullptr, 64u << 20, MEM_RESERVE, PAGE_READWRITE);
      CHECK(m);
      if ((uint64_t)m < kHold + kHoldSize && (uint64_t)m + (64u << 20) > kHold) landed_inside = true;
    }
    CHECK(!landed_inside);
    for (auto m : many) CHECK(VirtualFree(m, 0, MEM_RELEASE));
    void* in = VirtualAlloc((void*)(kHold + 0x4000000), 0x20000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);   // fixed: taken
    CHECK(in == (void*)(kHold + 0x4000000));
    *(volatile uint64_t*)in = 99;
    CHECK(VirtualQuery(in, &mi, sizeof mi) && mi.State == MEM_COMMIT);
    CHECK(VirtualQuery((void*)(kHold + 0x1000), &mi, sizeof mi) && mi.State == MEM_FREE &&
          (uint64_t)mi.BaseAddress + mi.RegionSize == kHold + 0x4000000);       // free up to the region of ours
    CHECK(!VirtualAlloc((void*)(kHold + 0x4010000), 0x20000, MEM_RESERVE, PAGE_READWRITE));   // overlaps ours: refused
    CHECK(VirtualFree(in, 0, MEM_RELEASE));
    CHECK(VirtualQuery(in, &mi, sizeof mi) && mi.State == MEM_FREE);
    void* again = VirtualAlloc((void*)(kHold + 0x4000000), 0x10000, MEM_RESERVE, PAGE_READWRITE);   // back in the hold: takeable
    CHECK(again == (void*)(kHold + 0x4000000));
    CHECK(VirtualFree(again, 0, MEM_RELEASE));
    HANDLE hs = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, 1u << 20, nullptr);
    void* view = MapViewOfFileEx(hs, FILE_MAP_ALL_ACCESS, 0, 0, 1u << 20, (void*)(kHold + 0x8000000));   // a view inside
    CHECK(view == (void*)(kHold + 0x8000000));
    CHECK(UnmapViewOfFile(view));
    CHECK(VirtualQuery(view, &mi, sizeof mi) && mi.State == MEM_FREE);
    CloseHandle(hs);
    // 11. someone else's mapping inside a region of ours (RADV's device memory over the alias window): committing there is
    // refused, and the stranger's memory is left as it was.
    void* region = VirtualAlloc((void*)(kHold + 0xC000000), 0x40000, MEM_RESERVE, PAGE_READWRITE);
    CHECK(region == (void*)(kHold + 0xC000000));
    void* stranger = mmap((char*)region + 0x10000, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    CHECK(stranger == (char*)region + 0x10000);
    *(volatile uint64_t*)stranger = 0x5eed;
    CHECK(!VirtualAlloc((char*)region + 0x10000, 0x10000, MEM_COMMIT, PAGE_READWRITE));
    CHECK(*(volatile uint64_t*)stranger == 0x5eed);
    CHECK(VirtualAlloc(region, 0x10000, MEM_COMMIT, PAGE_READWRITE) == region);   // the chunk before it is still ours to use
    *(volatile uint64_t*)region = 1;
    CHECK(VirtualFree(region, 0, MEM_RELEASE));
    // 12. a granule given back is covered by the scratch block for a moment: late reads and writes land, and the granule
    // can be taken again once it is uncovered.
    void* g = VirtualAlloc((void*)(kHold + 0xD000000), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(g == (void*)(kHold + 0xD000000));
    *(volatile uint64_t*)g = 7;
    CHECK(VirtualFree(g, 0, MEM_RELEASE));
    CHECK(nxrt_ps5_scratch_cover((uint64_t)g, 0x10000));
    (void)*(volatile uint64_t*)((char*)g + 0x8000);   // no fault
    *(volatile uint64_t*)g = 9;                       // no fault
    nxrt_ps5_scratch_uncover((uint64_t)g, 0x10000);
    void* again2 = VirtualAlloc(g, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(again2 == g);
    CHECK(*(volatile uint64_t*)again2 == 0);   // fresh memory reads zero
    CHECK(VirtualFree(again2, 0, MEM_RELEASE));
  }
  std::printf("%s (%d failed)\n", fails ? "FAILED" : "all passed", fails);
  return fails != 0;
}
