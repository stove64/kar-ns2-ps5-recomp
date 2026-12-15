// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-ins for the console's memory calls: reservations are PROT_NONE mappings, direct memory is
// a sparse memfd, a direct mapping maps the memfd at the physical offset.
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <map>
static int g_fd = -1; static int64_t g_next = 0; static std::mutex g_mu; static std::map<int64_t,size_t> g_live;
static void init() { if (g_fd < 0) { g_fd = memfd_create("direct", 0); ftruncate(g_fd, 64ll << 30); } }
static int prot_of(int p) { int r = 0; if (p & 0x11) r |= PROT_READ; if (p & 0x22) r |= PROT_WRITE|PROT_READ; return r; }
extern "C" {
int64_t sceKernelGetDirectMemorySize() { return 12ll << 30; }
int32_t sceKernelAvailableDirectMemorySize(int64_t, int64_t, size_t, int64_t* start, size_t* size) {
  std::lock_guard l(g_mu); init(); *start = g_next; *size = size_t((12ll << 30) - g_next); return 0; }
int32_t sceKernelAvailableFlexibleMemorySize(size_t* size) { *size = 512u << 20; return 0; }
int32_t sceKernelAllocateDirectMemory(int64_t, int64_t, size_t len, size_t align, int, int64_t* out) {
  std::lock_guard l(g_mu); init(); g_next = (g_next + align - 1) & ~int64_t(align - 1);
  if (g_next + int64_t(len) > (12ll << 30)) return int32_t(0x8002000c);
  *out = g_next; g_live[g_next] = len; g_next += len; return 0; }
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t len) { std::lock_guard l(g_mu); init(); fallocate(g_fd, 3 /*PUNCH|KEEP*/, start, len); return 0; }
int32_t sceKernelMapDirectMemory(void** addr, size_t len, int prot, int flags, int64_t phys, size_t) {
  init(); int f = MAP_SHARED; if (flags & 0x10) f |= (flags & 0x80) ? MAP_FIXED_NOREPLACE : MAP_FIXED;
  void* p = mmap(*addr, len, prot_of(prot), f, g_fd, phys); if (p == MAP_FAILED) return int32_t(0x8002000c);
  *addr = p; return 0; }
int32_t sceKernelMprotect(const void* a, size_t len, int prot) { return mprotect((void*)a, len, prot_of(prot)) ? -1 : 0; }
int32_t sceKernelReserveVirtualRange(void** addr, size_t len, int flags, size_t) {
  int f = MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE; if (flags & 0x10) f |= MAP_FIXED_NOREPLACE;
  void* p = mmap(*addr, len, PROT_NONE, f, -1, 0); if (p == MAP_FAILED) return int32_t(0x8002000c); *addr = p; return 0; }
int32_t sceKernelQueryMemoryProtection(void* a, void** s, void** e, uint32_t* prot) {
  FILE* m = fopen("/proc/self/maps", "r"); char line[512]; uint64_t x = (uint64_t)a;
  while (fgets(line, sizeof line, m)) { unsigned long lo, hi; char perm[5];
    if (sscanf(line, "%lx-%lx %4s", &lo, &hi, perm) == 3 && x >= lo && x < hi) {
      if (perm[0] == '-' && perm[1] == '-') break;   // reservations are not "mappings" on the console
      *s = (void*)lo; *e = (void*)hi; *prot = (perm[0]=='r'?1:0) | (perm[1]=='w'?2:0); fclose(m); return 0; } }
  fclose(m); return -1; }
}
// What win32_memory.cpp needs from win32_core.cpp.
#include "windows.h"
#include "win32_internal.h"
static thread_local DWORD e; DWORD GetLastError() { return e; } void SetLastError(DWORD v) { e = v; }
BOOL CloseHandle(HANDLE h) { win32::release(static_cast<win32::Object*>(h)); return TRUE; }

// The runtime's logger, for compat files that log (win32_memory.cpp's foreign-mapping refusal): to stderr here.
#include <cstdarg>
#include <cstdio>
#include "nxrt/log.h"
namespace nxrt {
void logf(LogLevel, const char* tag, const char* fmt, ...) {
  std::va_list ap; va_start(ap, fmt); std::fprintf(stderr, "[%s] ", tag); std::vfprintf(stderr, fmt, ap); std::fputc('\n', stderr); va_end(ap);
}
}  // namespace nxrt
