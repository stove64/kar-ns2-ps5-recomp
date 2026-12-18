// SPDX-License-Identifier: GPL-3.0-or-later
// Idea adapted from SuperMarioWonderRecomp runtime/src/kernel_watch.cpp (MIT, Copyright (c) 2026 BelmanteGu); see THIRD_PARTY_NOTICES.md.
// Freeze watchdog (declared in nxrt/diag.h): a thread that notices when diag_frame_tick() stops advancing and then dumps
// every registered thread's host stack and guest registers to the log and a report file. It also honours a
// "dump_threads" request file next to the exe.
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#if defined(NXRT_PS5)
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <ucontext.h>
#endif

#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/gauge.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/symbols.h"
#include "stackwalk.h"

namespace nxrt {
namespace {

constexpr size_t kMaxFrames = 48;
using Clock = std::chrono::steady_clock;

std::atomic<uint64_t> g_frames{0};
std::atomic<uint64_t> g_progress{0};   // heartbeats that are not frames (diag_progress)
std::atomic<uint32_t> g_fires{0};
std::atomic<bool> g_running{false};
std::atomic<bool> g_exiting{false};   // set by diag_set_exiting: the frames are meant to stop, so a still tick is not a freeze

enum class Status : uint8_t { NoSuspend, NoContext, Ok };

// One registered thread as read by the dump. Phase one (suspend, read, resume) only writes into storage that was sized
// before the first SuspendThread; formatting happens after every thread is running again.
struct ThreadDump {
    ThreadRecord rec;                    // copied from the registry before any suspension
    Status status = Status::NoSuspend;
    bool have_guest = false;
    uint64_t guest_lr = 0, guest_sp = 0, guest_fp = 0;
    uint64_t cpu_user_ms = 0, cpu_kernel_ms = 0;   // CPU time the thread has used so far: two dumps tell a busy thread from a waiting one
    size_t nframes = 0;
    uint64_t frames[kMaxFrames] = {};
};

// Appends a formatted number (never a string argument: the buffer is fixed size).
void appendf(std::string& out, const char* fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n > 0) out.append(b, static_cast<size_t>(n) < sizeof b ? static_cast<size_t>(n) : sizeof b - 1);
}

// Phase one. The registry snapshot and every allocation happen before the first thread is suspended. While a thread is
// suspended nothing allocates and nothing logs, because the suspended thread may hold the heap or the log lock.
void collect_threads(std::vector<ThreadDump>& out) {
    // Private handle duplicates (made under the registry lock): a thread unregistering mid-dump cannot close or recycle ours.
    std::vector<ThreadRecord> recs = diag_threads_dup();
    struct Release {
        std::vector<ThreadRecord>& v;
        ~Release() { diag_threads_release(v); }   // runs on every path; CloseHandle does not allocate, and all threads are resumed by then
    } release{recs};
    const DWORD self = GetCurrentThreadId();
    out.clear();
    out.reserve(recs.size());
    for (ThreadRecord& r : recs) {
        if (r.host_tid == self) continue;  // the calling thread is not dumped
        out.emplace_back();
        out.back().rec = r;                // copy: recs keeps the handle so the release above closes it
    }
    for (ThreadDump& d : out) {
        HANDLE h = static_cast<HANDLE>(d.rec.host_handle);
        if (h) {
            FILETIME created, exited, kernel_t, user_t;
            if (GetThreadTimes(h, &created, &exited, &kernel_t, &user_t)) {
                d.cpu_kernel_ms = ((static_cast<uint64_t>(kernel_t.dwHighDateTime) << 32) | kernel_t.dwLowDateTime) / 10000;
                d.cpu_user_ms = ((static_cast<uint64_t>(user_t.dwHighDateTime) << 32) | user_t.dwLowDateTime) / 10000;
            }
        }
        if (h == nullptr || SuspendThread(h) == static_cast<DWORD>(-1)) {
            d.status = Status::NoSuspend;
            continue;  // not suspended, nothing to resume
        }
        CONTEXT tc{};
        tc.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        uint64_t frames[kMaxFrames];
        size_t n = 0;
        const bool got = GetThreadContext(h, &tc) != 0;
        if (got) n = detail::capture_stack(&tc, frames, kMaxFrames);
        bool have_guest = false;
        uint64_t glr = 0, gsp = 0, gfp = 0;
        if (got && d.rec.ctx) {
            ::Ctx* c = d.rec.ctx;
            glr = lr(c);
            gsp = sp(c);
            gfp = fp(c);
            have_guest = true;
        }
        ResumeThread(h);  // resumed before anything else touches the thread's data
        if (!got) {
            d.status = Status::NoContext;
            continue;
        }
        d.status = Status::Ok;
        d.nframes = n;
        std::memcpy(d.frames, frames, n * sizeof(uint64_t));
        d.have_guest = have_guest;
        d.guest_lr = glr;
        d.guest_sp = gsp;
        d.guest_fp = gfp;
    }
    for (ThreadDump& d : out) d.rec.host_handle = nullptr;   // the copies are about to dangle; phase two never needs them
}

// Phase two: text for the collected threads. Runs with every thread resumed.
std::string format_threads(const std::vector<ThreadDump>& threads) {
    std::string out;
    for (const ThreadDump& d : threads) {
        out += "thread ";
        out += d.rec.name;
        out += " tid=";
        appendf(out, "%lu", static_cast<unsigned long>(d.rec.host_tid));
        out += " guest_tid=";
        appendf(out, "%llu", static_cast<unsigned long long>(d.rec.guest_tid));
        out += '\n';
        appendf(out, "  cpu: user %llu ms, kernel %llu ms\n", static_cast<unsigned long long>(d.cpu_user_ms), static_cast<unsigned long long>(d.cpu_kernel_ms));
        if (d.status == Status::NoSuspend) {
            out += "  (could not suspend)\n";
            continue;
        }
        if (d.status == Status::NoContext) {
            out += "  (could not read thread context)\n";
            continue;
        }
        if (d.have_guest) {
            appendf(out, "  guest: lr=%016llx sp=%016llx fp=%016llx\n", static_cast<unsigned long long>(d.guest_lr),
                    static_cast<unsigned long long>(d.guest_sp), static_cast<unsigned long long>(d.guest_fp));
        } else {
            out += "  guest: (no guest context)\n";
        }
        std::string chain;
        uint64_t last = 0;
        for (size_t i = 0; i < d.nframes; i++) {
            const uint64_t g = guest_function_of(d.frames[i]);
            if (!g || g == last) continue;
            if (!chain.empty()) chain += " <- ";
            chain += symbols_describe_guest(g);   // "subsdk0!movie::MediaDecoder::Stop+0x12", or f_<VA>
            last = g;
        }
        if (!chain.empty()) {
            out += "  guest call stack: ";
            out += chain;
            out += '\n';
        }
        for (size_t i = 0; i < d.nframes; i++) {
            out += "  #";
            appendf(out, "%zu ", i);
            out += symbols_describe(d.frames[i]);
            out += '\n';
        }
    }
    return out;
}

std::string dump_text() {
    std::vector<ThreadDump> threads;
    collect_threads(threads);
    std::string out = format_threads(threads);
    out += "last files opened (oldest first):\n";
    const std::vector<std::string> files = diag_recent_files();
    if (files.empty()) out += "  (none)\n";
    for (const std::string& f : files) {
        out += "  ";
        out += f;
        out += '\n';
    }
    return out;
}

// Writes each line of the text to the log at Error level (tag "watchdog").
void log_lines(const std::string& text) {
    size_t s = 0;
    while (s < text.size()) {
        size_t e = text.find('\n', s);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(s, e - s);
        NXLOG_E("watchdog", "%s", line.c_str());
        s = e + 1;
    }
}

void write_report(const std::string& path, const std::string& text) {
    if (path.empty()) return;
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        NXLOG_W("watchdog", "cannot write report file %s", path.c_str());
        return;
    }
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
}

std::mutex g_report_mu;
std::vector<std::string (*)()> g_reports;

std::string extra_reports() {
    return diag_extra_reports();
}

}  // namespace

std::string diag_extra_reports() {
    static thread_local bool in_extra = false;
    if (in_extra) return {};
    in_extra = true;
    struct Guard { bool& f; ~Guard() { f = false; } } guard{in_extra};
    std::vector<std::string (*)()> fns;
    {
        std::unique_lock<std::mutex> lk(g_report_mu, std::try_to_lock);
        if (!lk.owns_lock()) return {};
        fns = g_reports;
    }
    std::string out;
    for (auto fn : fns) out += fn();
    return out;
}

namespace {

// Header line, then the thread dump. Goes to the log and the report file; returns the full text for on_fire.
std::string emit_dump(const std::string& report_path, const std::string& header) {
    std::string text = header;
    text += '\n';
    text += dump_text();
    text += kernel::sync_wait_report();
    text += extra_reports();
    log_lines(text);
    write_report(report_path, text);
    return text;
}

std::string exe_path() {
    char b[4096];
    const DWORD n = GetModuleFileNameA(nullptr, b, sizeof b);
    return std::string(b, n);
}

std::string exe_dir(const std::string& path) {
    const size_t s = path.find_last_of("\\/");
    return s == std::string::npos ? std::string() : path.substr(0, s);
}

// The exe path with its extension replaced by _freeze.txt.
std::string default_report_path(const std::string& path) {
    std::string base = path;
    const size_t dot = path.find_last_of('.');
    const size_t sl = path.find_last_of("\\/");
    if (dot != std::string::npos && (sl == std::string::npos || dot > sl)) base.erase(dot);
    return base + "_freeze.txt";
}

struct Control {
    std::mutex ctl;  // serialises watchdog_start / watchdog_stop
    std::mutex m;    // guards `stop`; the thread sleeps on `cv`
    std::condition_variable cv;
    bool stop = false;
    std::thread th;
    // Parameters, written by watchdog_start before the thread is created.
    double threshold_s = 0;
    uint32_t poll_ms = 250;
    std::string report_path;   // "" = no file
    std::string request_path;  // <exe dir>\dump_threads
    void (*on_fire)(const char* dump, void* user) = nullptr;
    void* user = nullptr;
};

// Intentionally never destroyed: a joinable std::thread must not die during static destruction.
Control& control() {
    static Control* c = new Control;
    return *c;
}

void run_loop(Control* c) {
    log_set_thread_name("watchdog");
    Clock::time_point last_change = Clock::now();  // idle time counts from the start, then from the last tick
    uint64_t last_seen = g_frames.load(std::memory_order_relaxed);
    uint64_t last_progress = g_progress.load(std::memory_order_relaxed);
    bool fired = false;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(c->m);
            if (c->cv.wait_for(lk, std::chrono::milliseconds(c->poll_ms), [c] { return c->stop; })) break;
        }
        const Clock::time_point now = Clock::now();
        const uint64_t frames = g_frames.load(std::memory_order_relaxed);
        const uint64_t progress = g_progress.load(std::memory_order_relaxed);
        if (frames != last_seen || progress != last_progress) {
            last_seen = frames;
            last_progress = progress;
            last_change = now;
            fired = false;  // a tick (or a progress heartbeat) re-arms the watchdog
        }
        // <exe dir>\dump_threads (whichever process sees it first) or <exe dir>\dump_threads.<pid> (this process only)
        const std::string own_request = c->request_path + "." + std::to_string(GetCurrentProcessId());
        const bool own = GetFileAttributesA(own_request.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (own || GetFileAttributesA(c->request_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            DeleteFileA(own ? own_request.c_str() : c->request_path.c_str());
            std::string header;
            appendf(header, "THREAD DUMP REQUESTED (frame count %llu)", static_cast<unsigned long long>(frames));
            emit_dump(c->report_path, header);
            const double resample = config_get_double("diag", "freeze_resample_s", 0.0);   // a second sample: what changed in the meantime
            if (resample > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int64_t>(resample * 1000)));
                std::string h2;
                appendf(h2, "THREAD DUMP SECOND SAMPLE %.1f s later (frame count %llu)", resample, static_cast<unsigned long long>(g_frames.load(std::memory_order_relaxed)));
                emit_dump(c->report_path, h2);
            }
        }
        const double idle_s = std::chrono::duration<double>(now - last_change).count();
        // A window closed on purpose stops the frames: measured on a laptop, closing the game wrote a FREEZE report 10 s
        // later that read exactly like a hang, and it is what a player would attach to a bug report.
        if (!fired && !g_exiting.load(std::memory_order_relaxed) && idle_s >= c->threshold_s) {
            fired = true;
            std::string header;
            appendf(header, "FREEZE: no frame tick for %.1f s (frame count %llu)", idle_s,
                    static_cast<unsigned long long>(frames));
            std::string text = emit_dump(c->report_path, header);
            // [diag] freeze_resample_s: a second dump after that many seconds, so a stalled thread (same place) can be told from a busy one
            const double resample = config_get_double("diag", "freeze_resample_s", 0.0);
            if (resample > 0 && g_frames.load(std::memory_order_relaxed) == frames) {
                std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int64_t>(resample * 1000)));
                if (g_frames.load(std::memory_order_relaxed) == frames) {
                    std::string h2;
                    appendf(h2, "FREEZE SECOND SAMPLE: still no frame tick %.1f s later (frame count %llu)", resample, static_cast<unsigned long long>(frames));
                    text += emit_dump(c->report_path, h2);
                }
            }
            if (c->on_fire) c->on_fire(text.c_str(), c->user);
            g_fires.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

}  // namespace

namespace {
// [diag] stall_sample_ms (default 0 = off): after diag_arm_stall_sample(ms) (called on a controller press), sample the main thread every 25 ms
// for that long, without suspending it (PS5: SuspendThread is refused): its last lifted function, link register and the host import it is
// inside (a wait, sleep or file read shows up by name). A line is written when any of them changed, or every 250 ms. The frame tick
// (diag_frame_tick) is not driven on the PS5 path, so the trigger is the press, not a gap in frames.
std::atomic<int64_t> g_sample_until_ms{0};
int64_t steady_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

struct SampState { const char* imp = nullptr; uint64_t from = 0, fn = 0; int64_t since = 0, logged = 0; };

void stall_sampler() {
    std::unordered_map<uint32_t, SampState> st;
    int64_t armed_at = 0;
    int lines = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        const int64_t now = steady_ms();
        const int64_t until = g_sample_until_ms.load(std::memory_order_relaxed);
        if (now >= until || lines >= 1500) continue;
        if (until != armed_at) {   // a new press: a fresh window
            armed_at = until;
            st.clear();
            NXLOG_W("stall", "press: sampling every thread for %lld ms", static_cast<long long>(until - now));
        }
        // A thread that stays inside the same host import (a wait, sleep, read), or in the same lifted function, for 150 ms is logged once
        // per 250 ms with how long it has been there. The parked process thread ("main", in WaitThread) is skipped.
        for (const ThreadRecord& t : diag_threads()) {
            if (!t.ctx) continue;
            const char* imp = t.ctx->in_import;
            const uint64_t from = t.ctx->import_from, fn = t.ctx->fn;
            if (imp && t.name == "main" && std::strstr(imp, "WaitThread")) continue;
            SampState& e = st[t.host_tid];
            const bool same = imp ? (e.imp == imp && e.from == from) : (e.imp == nullptr && e.fn == fn);
            if (!same) {
                e.imp = imp; e.from = from; e.fn = fn; e.since = now; e.logged = 0;
                continue;
            }
            const int64_t held = now - e.since;
            if (held >= 150 && now - e.logged >= 250) {
                e.logged = now;
                ++lines;
                NXLOG_W("stall", "  %lld ms to go: %s tid=%u held %lld ms: fn=0x%llx lr=0x%llx in_import=%s from=0x%llx", static_cast<long long>(until - now),
                        t.name.c_str(), static_cast<unsigned>(t.host_tid), static_cast<long long>(held), static_cast<unsigned long long>(fn),
                        static_cast<unsigned long long>(t.ctx->x[30]), imp ? imp : "-", static_cast<unsigned long long>(from));
            }
        }
    }
}
}  // namespace

void diag_arm_stall_sample(unsigned ms) { g_sample_until_ms.store(steady_ms() + static_cast<int64_t>(ms), std::memory_order_relaxed); }


// ---- sampling profiler (kar-ns2-ps5-recomp) ----------------------------------------------------------------------------------
// [diag] profile_us (NXRT_DIAG_PROFILE_US, default 0 = off): every that many microseconds a helper thread sends SIGUSR2 to the thread
// that registered through nxrt_diag_profile_register (the NVN-HLE replay thread, which records every draw); the signal handler stores the
// interrupted instruction and the two return addresses above it (frame-pointer chain, kept inside the thread's own stack). Every 15 s
// the hottest addresses of the window are logged ("prof:" interrupted instruction, "profc:" its caller, "profd:" the caller's caller);
// tools/ps5/scripts/symbolize.sh names them. The replay thread's waits (nothing to record) show up as addresses in the kernel library.
#if defined(NXRT_PS5)
namespace {
constexpr int kProfDepth = 8;   // return addresses kept above the interrupted instruction
struct ProfSample { uint64_t rip, c[kProfDepth]; int64_t cpu_ns; };   // cpu_ns: the thread's own CPU time at the sample (-1: no clock)
constexpr size_t kProfRing = 1u << 16;
ProfSample g_prof_ring[kProfRing];
std::atomic<uint64_t> g_prof_head{0};
std::atomic<uint64_t> g_prof_top{0};      // highest stack address of the sampled thread the handler may read (its registering frame)
pthread_t g_prof_thread;
std::atomic<bool> g_prof_have{false};

void prof_handler(int, siginfo_t*, void* raw) {
    auto* uc = static_cast<ucontext_t*>(raw);
    const uint64_t rip = uc->uc_mcontext.mc_rip;
    const uint64_t rsp = uc->uc_mcontext.mc_rsp;
    const uint64_t top = g_prof_top.load(std::memory_order_relaxed);
    uint64_t bp = uc->uc_mcontext.mc_rbp;
    ProfSample smp{};
    smp.rip = rip;
    {
        timespec ts;
        smp.cpu_ns = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0 ? static_cast<int64_t>(ts.tv_sec) * 1000000000ll + ts.tv_nsec : -1;
    }
    // a frame pointer is trusted only when it lies in [rsp, top) and is 8-aligned: a function that uses rbp as a general register cannot send the read elsewhere
    const auto ok = [&](uint64_t p, uint64_t lo) { return p >= lo && p + 16 <= top && (p & 7) == 0; };
    uint64_t lo = rsp;
    for (int d = 0; d < kProfDepth && ok(bp, lo); ++d) {
        smp.c[d] = reinterpret_cast<const uint64_t*>(bp)[1];
        lo = bp + 16;
        bp = reinterpret_cast<const uint64_t*>(bp)[0];
    }
    const uint64_t i = g_prof_head.fetch_add(1, std::memory_order_relaxed);
    g_prof_ring[i & (kProfRing - 1)] = smp;
}

extern "C" const char __ehdr_start[];   // the linker's start of the loaded image: symbolize.sh takes offsets from it

// An address inside the image is logged as its offset (the form symbolize.sh reads, "eboot.bin+0x..."), any other (the system libraries) as
// "lib 0x<address>". The first profile of run 1797530640 logged raw addresses and every name came out wrong.
void prof_log_top(const char* tag, std::unordered_map<uint64_t, uint32_t>& hist, size_t n) {
    const uint64_t base = reinterpret_cast<uint64_t>(__ehdr_start);
    std::vector<std::pair<uint32_t, uint64_t>> v;
    v.reserve(hist.size());
    for (auto& [a, c] : hist) if (a) v.emplace_back(c, a);
    std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.first > y.first; });
    for (size_t i = 0; i < v.size() && i < n; ++i) {
        const uint64_t a = v[i].second;
        if (a >= base && a - base < 0x40000000ull)
            NXLOG_W("watchdog", "%s eboot.bin+0x%llx %u", tag, static_cast<unsigned long long>(a - base), v[i].first);
        else
            NXLOG_W("watchdog", "%s lib 0x%llx %u", tag, static_cast<unsigned long long>(a), v[i].first);
    }
    hist.clear();
}

// The commonest whole stacks of the window, leaf first: "stack: <count> e<offset in the image> / L<address elsewhere> ..." (0 = the chain ended).
void prof_log_stacks(const std::map<std::array<uint64_t, kProfDepth + 1>, uint32_t>& stacks, size_t n) {
    const uint64_t base = reinterpret_cast<uint64_t>(__ehdr_start);
    std::vector<std::pair<uint32_t, const std::array<uint64_t, kProfDepth + 1>*>> v;
    v.reserve(stacks.size());
    for (auto& [k, c] : stacks) v.emplace_back(c, &k);
    std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.first > y.first; });
    for (size_t i = 0; i < v.size() && i < n; ++i) {
        char line[400];
        int len = snprintf(line, sizeof line, "stack: %u", v[i].first);
        for (uint64_t a : *v[i].second) {
            if (len >= static_cast<int>(sizeof line) - 24) break;
            if (!a) { len += snprintf(line + len, sizeof line - len, " 0"); break; }
            if (a >= base && a - base < 0x40000000ull) len += snprintf(line + len, sizeof line - len, " e%llx", static_cast<unsigned long long>(a - base));
            else len += snprintf(line + len, sizeof line - len, " L%llx", static_cast<unsigned long long>(a));
        }
        NXLOG_W("watchdog", "%s", line);
    }
}

void prof_sampler(int64_t period_us) {
    struct sigaction sa{};
    sa.sa_sigaction = prof_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, nullptr);
    std::unordered_map<uint64_t, uint32_t> h0, h1, h2;
    std::map<std::array<uint64_t, kProfDepth + 1>, uint32_t> stacks;   // whole stacks of the window (leaf first)
    uint64_t tail = 0;
    int windows = 0;
    int64_t cpu_first = -1, cpu_last = -1;   // the replay thread's CPU time at the first and last sample of the window
    const auto proc_ns = [] {
        timespec ts;
        return clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0 ? static_cast<int64_t>(ts.tv_sec) * 1000000000ll + ts.tv_nsec : int64_t{-1};
    };
    int64_t proc_start = proc_ns();
    auto win_start = std::chrono::steady_clock::now();
    auto next = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    for (;;) {
        if (g_prof_have.load(std::memory_order_acquire)) pthread_kill(g_prof_thread, SIGUSR2);
        std::this_thread::sleep_for(std::chrono::microseconds(period_us));
        const uint64_t head = g_prof_head.load(std::memory_order_relaxed);
        const uint64_t upto = head > 0 ? head - 1 : 0;   // the newest slot may still be being written
        if (upto > tail + kProfRing) tail = upto - kProfRing;
        for (; tail < upto; ++tail) {
            const ProfSample& s = g_prof_ring[tail & (kProfRing - 1)];
            if (s.cpu_ns >= 0) {
                if (cpu_first < 0) cpu_first = s.cpu_ns;
                cpu_last = s.cpu_ns;
            }
            ++h0[s.rip];
            if (s.c[0]) ++h1[s.c[0]];
            if (s.c[1]) ++h2[s.c[1]];
            std::array<uint64_t, kProfDepth + 1> k{};
            k[0] = s.rip;
            for (int d = 0; d < kProfDepth; ++d) k[d + 1] = s.c[d];
            ++stacks[k];
        }
        if (std::chrono::steady_clock::now() >= next) {
            next += std::chrono::seconds(15);
            if (windows++ < 80 && !h0.empty()) {
                uint64_t n = 0;
                for (auto& [a, c] : h0) n += c;
                NXLOG_W("watchdog", "prof: window %d, %llu samples", windows, static_cast<unsigned long long>(n));
                const int64_t proc_now = proc_ns();
                const long long wall_ms = static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - win_start).count());
                NXLOG_W("watchdog", "profcpu: window %d: replay thread %lld ms of CPU in %lld ms of wall time, whole process %lld ms",
                        windows, cpu_last >= 0 ? static_cast<long long>((cpu_last - cpu_first) / 1000000) : -1ll, wall_ms,
                        proc_now >= 0 && proc_start >= 0 ? static_cast<long long>((proc_now - proc_start) / 1000000) : -1ll);
                prof_log_top("prof:", h0, 48);
                prof_log_top("profc:", h1, 40);
                prof_log_top("profd:", h2, 32);
                prof_log_stacks(stacks, 30);
            }
            h0.clear(); h1.clear(); h2.clear(); stacks.clear();
            cpu_first = cpu_last = -1;
            proc_start = proc_ns();
            win_start = std::chrono::steady_clock::now();
        }
    }
}

// [diag] thread_cpu_ms (NXRT_DIAG_THREAD_CPU_MS, default 0 = off): every that many ms one log line gives the CPU use of each guest thread (and the
// replay thread) over the last period, in percent of one core, busiest first, with the thread's host import or lifted function at that moment.
// Which thread is pegged answers whether the frame rate is limited by the renderer or by the game's own threads. Uses pthread_getcpuclockid
// (no signals are sent to the threads).
#pragma weak pthread_getcpuclockid
void thread_cpu_logger(int64_t period_ms) {
    if (pthread_getcpuclockid == nullptr) {
        NXLOG_W("threadcpu", "pthread_getcpuclockid is not available: no per-thread CPU log");
        return;
    }
    std::unordered_map<uint64_t, uint64_t> prev;   // pthread id -> CPU ns at the last look
    auto last = std::chrono::steady_clock::now();
    uint64_t window = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(period_ms));
        const auto now = std::chrono::steady_clock::now();
        const double wall_ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count());
        last = now;
        struct Row { std::string name; uint32_t tid; double pct; const char* imp; uint64_t fn; };
        std::vector<Row> rows;
        double total = 0;
        static std::atomic<int> logged_fail{0};
        auto look = [&](uint64_t id, const std::string& name, uint32_t tid, const ::Ctx* ctx, uint64_t own_ns) {
            uint64_t ns = own_ns;   // the thread's own clock, stored by diag_note_cpu on its import/svc calls (no cross-thread clock needed)
            if (ns == 0) {
                clockid_t clk{};
                const int rc = id == 0 ? -1 : pthread_getcpuclockid(reinterpret_cast<pthread_t>(static_cast<uintptr_t>(id)), &clk);
                if (rc != 0) { if (id != 0 && logged_fail.fetch_add(1) == 0) NXLOG_W("threadcpu", "pthread_getcpuclockid failed: %d", rc); return; }
                timespec ts{};
                if (clock_gettime(clk, &ts) != 0) { if (logged_fail.fetch_add(1) == 0) NXLOG_W("threadcpu", "clock_gettime on a thread clock failed: errno %d", errno); return; }
                ns = static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
            }
            const uint64_t key = id ? id : tid;
            const auto it = prev.find(key);
            const bool seen = it != prev.end();
            const uint64_t d = seen && ns >= it->second ? ns - it->second : 0;   // a thread seen the first time: its history is not this period
            prev[key] = ns;
            const double pct = seen ? 100.0 * static_cast<double>(d) / wall_ns : 0.0;
            total += pct;
            if (pct >= 3.0) rows.push_back(Row{name, tid, pct, ctx ? ctx->in_import : nullptr, ctx ? ctx->fn : 0});
        };
        for (const ThreadRecord& t : diag_threads()) look(t.pthread_id, t.name, t.host_tid, t.ctx, t.cpu_ns);
        if (g_prof_have.load(std::memory_order_acquire)) look(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(g_prof_thread)), "NvnReplay", 0, nullptr, 0);
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.pct > b.pct; });
        std::string out;
        for (size_t i = 0; i < rows.size() && i < 14; ++i) {
            char b[200];
            if (rows[i].imp) std::snprintf(b, sizeof b, " | %s t%u %.0f%% in %s", rows[i].name.c_str(), rows[i].tid, rows[i].pct, rows[i].imp);
            else if (rows[i].fn) std::snprintf(b, sizeof b, " | %s t%u %.0f%% fn 0x%llx", rows[i].name.c_str(), rows[i].tid, rows[i].pct, static_cast<unsigned long long>(rows[i].fn));
            else std::snprintf(b, sizeof b, " | %s t%u %.0f%%", rows[i].name.c_str(), rows[i].tid, rows[i].pct);
            out += b;
        }
        NXLOG_W("threadcpu", "window %llu, %.1f s: total %.0f%% of one core (6 cores = 600%%)%s", static_cast<unsigned long long>(++window), wall_ns / 1e9, total, out.c_str());
    }
}
}  // namespace
#endif

extern "C" void nxrt_diag_profile_register(const char* name) {
#if defined(NXRT_PS5)
    if (g_prof_have.load(std::memory_order_acquire)) return;   // the first registration only (the replay thread)
    int local = 0;
    g_prof_top.store(reinterpret_cast<uint64_t>(&local), std::memory_order_relaxed);   // frames above this one are not read
    g_prof_thread = pthread_self();
    g_prof_have.store(true, std::memory_order_release);
    NXLOG_I("watchdog", "profiler: sampling thread %s (image starts at %p)", name ? name : "?", static_cast<const void*>(__ehdr_start));
#else
    (void)name;
#endif
}

void watchdog_start(const WatchdogOptions& opt) {
    Control& c = control();
    std::lock_guard<std::mutex> g(c.ctl);
    if (c.th.joinable()) return;  // already running: ignored
    if (opt.seconds < 0) return;  // disabled
    const double secs = opt.seconds > 0 ? opt.seconds : config_get_double("diag", "watchdog_seconds", 10.0);
    if (!(secs > 0)) return;      // disabled (also for a NaN value)
    const std::string exe = exe_path();
    c.threshold_s = secs;
    c.poll_ms = opt.poll_ms ? opt.poll_ms : 1;
    c.report_path = opt.report_path ? std::string(opt.report_path) : default_report_path(exe);
    c.request_path = exe_dir(exe) + "/dump_threads";
    c.on_fire = opt.on_fire;
    c.user = opt.user;
    {
        std::lock_guard<std::mutex> lk(c.m);
        c.stop = false;
    }
    c.th = std::thread(run_loop, &c);
    g_running.store(true);
    NXLOG_I("watchdog", "started: threshold %.1f s, poll %u ms, report file %s", secs, c.poll_ms,
            c.report_path.empty() ? "(none)" : c.report_path.c_str());
    if (const int64_t ms = config_get_int("diag", "stall_sample_ms", 0); ms > 0) {
        (void)ms;
        std::thread([] { stall_sampler(); }).detach();
        NXLOG_I("watchdog", "stall sampler on: samples every thread for 1.5 s after each controller press");
    }
#if defined(NXRT_PS5)
    if (const int64_t us = config_get_int("diag", "profile_us", 0); us >= 100) {
        std::thread([us] { prof_sampler(us); }).detach();
        NXLOG_I("watchdog", "profiler on: the replay thread is sampled every %lld us", static_cast<long long>(us));
    }
    if (const int64_t ms = config_get_int("diag", "thread_cpu_ms", 0); ms >= 1000) {
        std::thread([ms] { thread_cpu_logger(ms); }).detach();
        NXLOG_I("watchdog", "thread CPU log on: every %lld ms", static_cast<long long>(ms));
    }
#endif
}

void watchdog_stop() {
    Control& c = control();
    std::lock_guard<std::mutex> g(c.ctl);
    if (!c.th.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(c.m);
        c.stop = true;
    }
    c.cv.notify_all();
    c.th.join();
    g_running.store(false);
}

bool watchdog_running() { return g_running.load(); }

namespace {
std::atomic<void (*)()> g_frame_listener{nullptr};
}
void diag_set_frame_listener(void (*fn)()) { g_frame_listener.store(fn); }
void diag_progress() { g_progress.fetch_add(1, std::memory_order_relaxed); }
void diag_frame_tick_nolisten() { g_frames.fetch_add(1, std::memory_order_relaxed); }
void diag_frame_tick() {
    g_frames.fetch_add(1, std::memory_order_relaxed);
    soak_note_frame();
    if (auto fn = g_frame_listener.load(std::memory_order_acquire)) fn();
}

uint64_t diag_frame_count() { return g_frames.load(std::memory_order_relaxed); }

uint32_t watchdog_fire_count() { return g_fires.load(std::memory_order_relaxed); }
void diag_set_exiting() { g_exiting.store(true, std::memory_order_relaxed); }

std::string diag_thread_dump() { return dump_text(); }

void diag_add_report(std::string (*fn)()) {
    std::lock_guard<std::mutex> lk(g_report_mu);
    g_reports.push_back(fn);
}

}  // namespace nxrt
