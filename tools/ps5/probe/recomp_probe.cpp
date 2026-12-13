// kar-ps5 probe: what the Kirby recomp's runtime needs from the console.
// SPDX-License-Identifier: MIT
//
// The recomp (kar-ns2-recomp, on the fefw-recomp runtime) runs the game's lifted code
// against guest addresses used directly as host addresses. On Windows it reserves and
// commits these with VirtualAlloc, aliases the heap with a file mapping, and tracks GPU
// writes with MEM_WRITE_WATCH. Each check below asks whether the PS5 gives the same thing:
//
//   reserve   the fixed regions of nxrt/memory.h free and reservable at their addresses
//   direct    direct memory mapped at the heap's address (the heap needs several GiB)
//   alias     the same memory seen at two addresses (the 128 GiB alias region)
//   shm       the same through a shared memory object, the way Eden's PS5 port aliases
//   fault     a write to a read-only page caught, the page opened, the write repeated
//             (how write watch has to be done here)
//   threads   many threads with their own stacks (the game starts dozens)
//   file      reading a large file from the title folder (romfs streaming)
//   clock     the timers the runtime paces frames with
//
// Every check logs PASS, FAIL or INFO with numbers, and undoes what it did. The checks that
// could take the title down (big allocations, the fault handler) run last, after their
// "starting" line, so a crash still says where it happened.
#include "recomp_probe.h"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <x86intrin.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "log_sink.h"

extern "C" {
int64_t sceKernelGetDirectMemorySize();
int sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                  size_t alignment, int memory_type, int64_t* physical);
int sceKernelMapDirectMemory(void** address, size_t length, int protection, int flags,
                             int64_t physical, size_t alignment);
int sceKernelReleaseDirectMemory(int64_t physical, size_t length);
int sceKernelReserveVirtualRange(void** address, size_t length, int flags, size_t alignment);
}

namespace {
// The guest layout, from third_party/fefw-recomp/runtime/include/nxrt/memory.h.
constexpr uint64_t kMainBase = 0x7100000000ull;   // the game's main module, identity mapped
constexpr uint64_t kHeapBase = 0x7800000000ull;   // the heap's primary view
constexpr uint64_t kAliasBase = 0x2000000000ull;  // the alias region...
constexpr uint64_t kAliasSize = 0x2000000000ull;  // ...128 GiB
constexpr uint64_t kStackBase = 0x7C00000000ull;  // guest thread stacks

constexpr uint64_t GiB = 1ull << 30, MiB = 1ull << 20;

// As the PS5 Vulkan stack uses them: write-back memory the GPU can read, CPU and GPU
// read/write. The fixed-placement flags are the PS4 SDK's (MAP_FIXED, MAP_NO_OVERWRITE),
// which this check is also finding out about.
constexpr int kDirectMemoryType = 12;
constexpr int kProtection = 0x33;
constexpr int kMapFixed = 0x10;
constexpr int kMapNoOverwrite = 0x80;

int g_pass = 0, g_fail = 0;

void pass(const char* check, const char* what) { ++g_pass; plog("kar-probe PASS %-8s %s", check, what); }
void fail(const char* check, const char* what) { ++g_fail; plog("kar-probe FAIL %-8s %s", check, what); }
#define RESULT(ok, check, ...)                              \
    do {                                                    \
        char what_[512];                                    \
        std::snprintf(what_, sizeof(what_), __VA_ARGS__);   \
        (ok) ? pass(check, what_) : fail(check, what_);     \
    } while (0)

double now() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

// ---- reserve ---------------------------------------------------------------------------
// Reserve [base, base+size) at exactly that address with the console's own call. (A
// PROT_NONE anonymous mmap is refused here even at 1 GiB: on the PS5 it seems to count
// against the title's small flexible-memory budget.) Released again at once.
bool reserve_at(uint64_t base, uint64_t size, const char* name) {
    void* where = reinterpret_cast<void*>(base);
    const int result = sceKernelReserveVirtualRange(&where, size, kMapFixed | kMapNoOverwrite, 0);
    const bool ok = result == 0 && where == reinterpret_cast<void*>(base);
    if (result == 0 && where) munmap(where, size);
    RESULT(ok, "reserve", "%-6s %#llx +%llu MiB: result %#x%s", name, (unsigned long long)base,
           (unsigned long long)(size / MiB), result,
           result != 0 ? "" : ok ? ", at its address" : ", placed elsewhere");
    return ok;
}

void check_reserve() {
    reserve_at(kMainBase, 1 * GiB, "main");
    reserve_at(kHeapBase, 16 * GiB, "heap");
    reserve_at(kStackBase, 1 * GiB, "stacks");
    // The whole alias region, then smaller pieces of it: how much address space the
    // console lets one title reserve is part of the answer.
    reserve_at(kAliasBase, kAliasSize, "alias");
}

// The alias region does not have to be at kAliasBase: the guest asks the runtime where it
// is, and the runtime already searches for a free place on Windows. Find the largest region
// the console reserves below the main module, scanning in 4 GiB steps. Quiet while scanning.
uint64_t g_alias_found = 0;

bool reserve_quiet(uint64_t base, uint64_t size) {
    void* where = reinterpret_cast<void*>(base);
    if (sceKernelReserveVirtualRange(&where, size, kMapFixed | kMapNoOverwrite, 0) != 0) return false;
    munmap(where, size);
    return where == reinterpret_cast<void*>(base);
}

void check_alias_placement() {
    for (uint64_t size = 128 * GiB; size >= 4 * GiB; size /= 2) {
        for (uint64_t base = 4 * GiB; base + size <= kMainBase; base += 4 * GiB) {
            if (!reserve_quiet(base, size)) continue;
            g_alias_found = base;
            RESULT(size >= 32 * GiB, "aliasat", "largest free region below main: %llu GiB at %#llx",
                   (unsigned long long)(size / GiB), (unsigned long long)base);
            return;
        }
    }
    fail("aliasat", "no region of 4 GiB or more below the main module");
}

// ---- direct memory ---------------------------------------------------------------------
struct Direct {
    int64_t physical = -1;
    size_t size = 0;
    void* address = nullptr;
};

bool direct_alloc(Direct& d, size_t size) {
    d.size = size;
    const int result = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), size, 2 * MiB,
                                                     kDirectMemoryType, &d.physical);
    if (result != 0) {
        plog("kar-probe INFO direct   allocate %llu MiB: error %#x", (unsigned long long)(size / MiB), result);
        d.physical = -1;
        return false;
    }
    return true;
}

// Map at a fixed address; returns the console's result code.
int direct_map_at(Direct& d, uint64_t address) {
    void* where = reinterpret_cast<void*>(address);
    const int result = sceKernelMapDirectMemory(&where, d.size, kProtection, kMapFixed | kMapNoOverwrite,
                                                d.physical, 2 * MiB);
    if (result == 0) d.address = where;
    return result;
}

void direct_free(Direct& d) {
    if (d.address) munmap(d.address, d.size);
    if (d.physical >= 0) sceKernelReleaseDirectMemory(d.physical, d.size);
    d = Direct{};
}

void check_direct_and_alias() {
    Direct d;
    if (!direct_alloc(d, 256 * MiB)) {
        fail("direct", "could not allocate 256 MiB of direct memory");
        return;
    }
    const int result = direct_map_at(d, kHeapBase);
    RESULT(result == 0 && d.address == reinterpret_cast<void*>(kHeapBase), "direct",
           "256 MiB mapped at the heap's address %#llx: result %#x, at %p", (unsigned long long)kHeapBase,
           result, d.address);
    if (result != 0) {
        direct_free(d);
        return;
    }
    // The same physical memory a second time: 4 GiB above the heap's start (an address the
    // console has already let us reserve), then at the alias region the scan found.
    const uint64_t second_base = kHeapBase + 4 * GiB;
    void* alias = reinterpret_cast<void*>(second_base);
    const int alias_result = sceKernelMapDirectMemory(&alias, d.size, kProtection, kMapFixed | kMapNoOverwrite,
                                                      d.physical, 2 * MiB);
    bool same = false;
    if (alias_result == 0) {
        auto* primary = static_cast<volatile uint64_t*>(d.address);
        auto* second = static_cast<volatile uint64_t*>(alias);
        primary[0] = 0x4B4952425921ull;                  // written through one view...
        primary[d.size / 8 - 1] = 0x414952524944ull;
        same = second[0] == 0x4B4952425921ull && second[d.size / 8 - 1] == 0x414952524944ull;  // ...read through the other
        munmap(alias, d.size);
    }
    RESULT(alias_result == 0 && same, "alias", "same direct memory at %#llx and %#llx: map %#x, %s",
           (unsigned long long)kHeapBase, (unsigned long long)second_base, alias_result,
           alias_result != 0 ? "second map refused" : same ? "views agree" : "views differ");
    if (g_alias_found) {
        void* far = reinterpret_cast<void*>(g_alias_found);
        const int far_result = sceKernelMapDirectMemory(&far, d.size, kProtection, kMapFixed | kMapNoOverwrite,
                                                        d.physical, 2 * MiB);
        bool far_same = false;
        if (far_result == 0) {
            static_cast<volatile uint64_t*>(d.address)[99] = 0x464152ull;
            far_same = static_cast<volatile uint64_t*>(far)[99] == 0x464152ull;
            munmap(far, d.size);
        }
        RESULT(far_result == 0 && far_same, "alias", "same direct memory at %#llx and the free region %#llx: map %#x, %s",
               (unsigned long long)kHeapBase, (unsigned long long)g_alias_found, far_result,
               far_result != 0 ? "second map refused" : far_same ? "views agree" : "views differ");
    }
    direct_free(d);
}

// How much of the heap the console will back with direct memory, in 512 MiB pieces placed
// one after another from kHeapBase, up to 8 GiB. Released at the end.
void check_heap_capacity() {
    plog("kar-probe INFO heap     starting: up to 8 GiB of direct memory at the heap's address");
    const int64_t total = sceKernelGetDirectMemorySize();
    plog("kar-probe INFO heap     the title's direct memory: %lld MiB", (long long)(total / (int64_t)MiB));
    std::vector<Direct> pieces;
    const double start = now();
    uint64_t mapped = 0;
    while (mapped < 8 * GiB) {
        Direct d;
        if (!direct_alloc(d, 512 * MiB)) break;
        if (const int r = direct_map_at(d, kHeapBase + mapped); r != 0) {
            plog("kar-probe INFO heap     map at +%llu MiB: error %#x", (unsigned long long)(mapped / MiB), r);
            direct_free(d);
            break;
        }
        // Touch one word a page: the memory is real and writable.
        auto* bytes = static_cast<volatile uint8_t*>(d.address);
        for (size_t i = 0; i < d.size; i += 4096) bytes[i] = 1;
        pieces.push_back(d);
        mapped += d.size;
    }
    const double seconds = now() - start;
    for (auto& d : pieces) direct_free(d);
    // Kirby's heap is several GiB; 6 GiB beside RADV's own needs is the working target.
    RESULT(mapped >= 6 * GiB, "heap", "%llu MiB mapped contiguously at %#llx in %.2f s (target 6144 MiB)",
           (unsigned long long)(mapped / MiB), (unsigned long long)kHeapBase, seconds);
}

// ---- shared memory alias ---------------------------------------------------------------
#ifdef SHM_ANON
// Map fd at exactly address (a hint, no MAP_FIXED); the mapping or MAP_FAILED.
void* map_shared_at(int fd, uint64_t address, size_t size) {
    void* want = reinterpret_cast<void*>(address);
    void* got = mmap(want, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (got != MAP_FAILED && got != want) {
        munmap(got, size);
        return MAP_FAILED;
    }
    return got;
}
#endif

void check_shm_alias() {
#ifdef SHM_ANON
    // 1. Two views of one object, wherever the kernel puts them, at growing sizes: how
    //    big an aliased heap can be built this way. One write a MiB, so little is touched.
    uint64_t biggest = 0;
    for (uint64_t size : {64 * MiB, 256 * MiB, 1 * GiB, 4 * GiB}) {
        const int fd = shm_open(SHM_ANON, O_RDWR, 0600);
        if (fd < 0) {
            plog("kar-probe INFO shm      shm_open: %s", std::strerror(errno));
            break;
        }
        bool ok = false;
        const char* why = "ftruncate";
        if (ftruncate(fd, off_t(size)) == 0) {
            why = "mmap";
            void* a = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            void* b = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (a != MAP_FAILED && b != MAP_FAILED && a != b) {
                why = "views differ";
                ok = true;
                for (uint64_t at = 0; at < size; at += MiB) static_cast<volatile uint8_t*>(a)[at] = uint8_t(at >> 20 | 1);
                for (uint64_t at = 0; at < size; at += MiB) ok &= static_cast<volatile uint8_t*>(b)[at] == uint8_t(at >> 20 | 1);
            }
            if (a != MAP_FAILED) munmap(a, size);
            if (b != MAP_FAILED) munmap(b, size);
        }
        close(fd);
        plog("kar-probe INFO shm      %llu MiB object, two views: %s", (unsigned long long)(size / MiB),
             ok ? "agree" : why);
        if (!ok) break;
        biggest = size;
    }
    RESULT(biggest >= 1 * GiB, "shm", "largest aliased shared memory object: %llu MiB",
           (unsigned long long)(biggest / MiB));

    // 2. The same object placed at the game's own addresses: the heap and the alias region.
    const size_t size = 64 * MiB;
    const int fd = shm_open(SHM_ANON, O_RDWR, 0600);
    bool placed = false, same = false;
    if (fd >= 0 && ftruncate(fd, off_t(size)) == 0) {
        void* heap = map_shared_at(fd, kHeapBase, size);
        void* alias = map_shared_at(fd, kAliasBase, size);
        placed = heap != MAP_FAILED && alias != MAP_FAILED;
        if (placed) {
            static_cast<volatile uint64_t*>(heap)[7] = 0x4B4152ull;
            same = static_cast<volatile uint64_t*>(alias)[7] == 0x4B4152ull;
        }
        plog("kar-probe INFO shm      at the heap %s, at the alias region %s",
             heap != MAP_FAILED ? "yes" : "no", alias != MAP_FAILED ? "yes" : "no");
        if (heap != MAP_FAILED) munmap(heap, size);
        if (alias != MAP_FAILED) munmap(alias, size);
    }
    if (fd >= 0) close(fd);
    RESULT(placed && same, "shm", "64 MiB object at %#llx and %#llx: %s", (unsigned long long)kHeapBase,
           (unsigned long long)kAliasBase, !placed ? "not placed there" : same ? "views agree" : "views differ");
#else
    fail("shm", "SHM_ANON is not in the SDK's headers");
#endif
}

// ---- write faults ----------------------------------------------------------------------
std::atomic<int> g_faults{0};
uintptr_t g_watch_begin = 0, g_watch_end = 0;
struct sigaction g_previous_segv{}, g_previous_bus{};

void on_fault(int signal, siginfo_t* info, void* context) {
    const auto address = reinterpret_cast<uintptr_t>(info ? info->si_addr : nullptr);
    if (address >= g_watch_begin && address < g_watch_end) {
        // What write watch does: note the page, open it, and let the write repeat.
        g_faults.fetch_add(1, std::memory_order_relaxed);
        mprotect(reinterpret_cast<void*>(address & ~uintptr_t(4095)), 4096, PROT_READ | PROT_WRITE);
        return;
    }
    const struct sigaction& previous = signal == SIGSEGV ? g_previous_segv : g_previous_bus;
    if (previous.sa_flags & SA_SIGINFO) {
        previous.sa_sigaction(signal, info, context);
    } else if (previous.sa_handler != SIG_IGN && previous.sa_handler != SIG_DFL) {
        previous.sa_handler(signal);
    } else {
        sigaction(signal, &previous, nullptr);  // the fault repeats and ends the title as before
    }
}

void check_write_faults() {
    plog("kar-probe INFO fault    starting: 16 writes to read-only pages");
    constexpr size_t kPages = 16, kPage = 4096;
    void* memory = mmap(nullptr, kPages * kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (memory == MAP_FAILED) {
        fail("fault", "mmap failed");
        return;
    }
    g_watch_begin = reinterpret_cast<uintptr_t>(memory);
    g_watch_end = g_watch_begin + kPages * kPage;
    struct sigaction action{};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, &g_previous_segv);
    sigaction(SIGBUS, &action, &g_previous_bus);
    mprotect(memory, kPages * kPage, PROT_READ);
    const double start = now();
    for (size_t i = 0; i < kPages; ++i) static_cast<volatile uint8_t*>(memory)[i * kPage + 8] = uint8_t(i + 1);
    const double seconds = now() - start;
    sigaction(SIGSEGV, &g_previous_segv, nullptr);
    sigaction(SIGBUS, &g_previous_bus, nullptr);
    bool written = true;
    for (size_t i = 0; i < kPages; ++i) written &= static_cast<uint8_t*>(memory)[i * kPage + 8] == uint8_t(i + 1);
    munmap(memory, kPages * kPage);
    // Opening one console page opens every 4 KiB page inside it: one fault per console page.
    const long page = sysconf(_SC_PAGESIZE);
    const int expected = int(kPages * kPage / size_t(page > 0 ? page : 4096));
    RESULT(g_faults.load() == expected && written, "fault",
           "%d faults caught for %zu pages of 4 KiB (%d expected with %ld-byte pages), writes %s, %.1f us each",
           g_faults.load(), kPages, expected, page, written ? "kept" : "lost",
           g_faults.load() ? seconds * 1e6 / g_faults.load() : 0.0);
}

// ---- threads ---------------------------------------------------------------------------
std::atomic<int> g_thread_work{0};

void* thread_body(void*) {
    for (int i = 0; i < 100000; ++i) g_thread_work.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
}

void check_threads() {
    constexpr int kThreads = 64;
    const long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    plog("kar-probe INFO threads  %ld processors online", cpus);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 1 * MiB);
    std::vector<pthread_t> threads;
    const double start = now();
    for (int i = 0; i < kThreads; ++i) {
        pthread_t thread;
        if (pthread_create(&thread, &attributes, thread_body, nullptr) != 0) break;
        threads.push_back(thread);
    }
    for (auto thread : threads) pthread_join(thread, nullptr);
    pthread_attr_destroy(&attributes);
    RESULT(int(threads.size()) == kThreads && g_thread_work.load() == kThreads * 100000, "threads",
           "%zu of %d threads with 1 MiB stacks ran and joined in %.1f ms", threads.size(), kThreads,
           (now() - start) * 1e3);
}

// ---- file reads ------------------------------------------------------------------------
// Reads /app0/probe-data.bin if you put one in the title folder (any large file will do:
// one of the game's romfs files is the honest test).
void check_file() {
    const char* path = "/app0/probe-data.bin";
    const int fd = open(path, O_RDONLY);
    if (fd < 0) {
        plog("kar-probe INFO file     no %s: skipped (copy a large file there to measure reads)", path);
        return;
    }
    struct stat st{};
    fstat(fd, &st);
    const size_t chunk = 4 * MiB;
    std::vector<char> buffer(chunk);
    size_t total = 0;
    double start = now();
    for (ssize_t n; (n = read(fd, buffer.data(), chunk)) > 0;) total += size_t(n);
    const double sequential = now() - start;
    // Small reads at scattered offsets, the way a game pulls single assets.
    const size_t small = 64 * 1024;
    int reads = 0;
    start = now();
    if (st.st_size > off_t(small)) {
        uint64_t x = 0x9E3779B97F4A7C15ull;
        for (; reads < 2000; ++reads) {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            if (pread(fd, buffer.data(), small, off_t(x % uint64_t(st.st_size - small))) <= 0) break;
        }
    }
    const double scattered = now() - start;
    close(fd);
    RESULT(total == size_t(st.st_size), "file", "%llu MiB at %.0f MiB/s; %d reads of 64 KiB at %.0f us each",
           (unsigned long long)(total / MiB), sequential > 0 ? total / MiB / sequential : 0.0, reads,
           reads ? scattered * 1e6 / reads : 0.0);
}

// ---- clocks ----------------------------------------------------------------------------
void check_clock() {
    timespec resolution{};
    clock_getres(CLOCK_MONOTONIC, &resolution);
    const double start = now();
    const uint64_t tsc0 = __rdtsc();
    usleep(100000);
    const uint64_t tsc1 = __rdtsc();
    const double seconds = now() - start;
    plog("kar-probe INFO clock    CLOCK_MONOTONIC resolution %ld ns; TSC %.1f MHz; a 100 ms sleep took %.2f ms",
         resolution.tv_nsec, (tsc1 - tsc0) / seconds / 1e6, seconds * 1e3);
    pass("clock", "monotonic clock and TSC readable");
}
}  // namespace

extern "C" void recomp_probe_run(void) {
#if defined(PS5_HOST_REFERENCE)
    return;  // the template's PC build of the same code: nothing to probe there
#endif
    log_sink_open();
    plog("kar-probe INFO start    kar-ps5 recomp probe");
    plog("kar-probe INFO memory   page size %ld; direct memory %lld MiB", sysconf(_SC_PAGESIZE),
         (long long)(sceKernelGetDirectMemorySize() / int64_t(MiB)));
    check_clock();
    check_threads();
    check_file();
    check_reserve();
    check_alias_placement();
    check_shm_alias();
    check_direct_and_alias();
    check_heap_capacity();
    check_write_faults();
    plog("kar-probe DONE %d passed, %d failed; the starter scene draws next (RADV)", g_pass, g_fail);
    log_sink_close();
}
