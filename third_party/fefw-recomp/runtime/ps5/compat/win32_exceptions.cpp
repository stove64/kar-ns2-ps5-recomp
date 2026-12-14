// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: Win32 structured exceptions (win32_api.h) on POSIX signals.
//
// One signal handler for SIGSEGV, SIGBUS, SIGILL and SIGFPE, installed when the first vectored handler,
// unhandled-exception filter or __try needs it. It builds the EXCEPTION_RECORD and CONTEXT Windows would
// give, and asks, in order: the vectored handlers (first-added first, as AddVectoredExceptionHandler(1)
// puts them), the thread's innermost __try, the unhandled-exception filter. EXCEPTION_CONTINUE_EXECUTION
// writes the CONTEXT back and returns, so the instruction runs again; nobody taking the fault puts the
// default action back and returns, so it happens again and ends the title as it would have.
//
// The handler list is a fixed table read without locks: the handler runs on whichever thread faulted,
// possibly while that thread holds any lock.
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include <ps5platform/context.h>

#include "win32_internal.h"

namespace {

constexpr int kMaxHandlers = 32;
std::atomic<PVECTORED_EXCEPTION_HANDLER> g_handlers[kMaxHandlers];
std::atomic<int> g_order[kMaxHandlers];   // position: lower runs first
std::atomic<int> g_next_first{-1}, g_next_last{1};
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_filter{nullptr};
std::once_flag g_installed;
struct sigaction g_previous[32];
thread_local win32::TryFrame* tl_try = nullptr;
thread_local int tl_depth = 0;   // a fault inside a handler is not dispatched again

constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE};

DWORD code_of(int signal, const siginfo_t* info) {
    switch (signal) {
        case SIGSEGV: case SIGBUS: return EXCEPTION_ACCESS_VIOLATION;
        case SIGILL: return EXCEPTION_ILLEGAL_INSTRUCTION;
        case SIGFPE: return info && info->si_code == FPE_INTDIV ? EXCEPTION_INT_DIVIDE_BY_ZERO : 0xC0000090u;
        default: return 0xC0000025u;   // EXCEPTION_NONCONTINUABLE_EXCEPTION
    }
}

void to_context(const mcontext_t& m, CONTEXT* c) {
    std::memset(c, 0, sizeof(*c));
    c->ContextFlags = CONTEXT_FULL;
    c->Rax = m.mc_rax; c->Rcx = m.mc_rcx; c->Rdx = m.mc_rdx; c->Rbx = m.mc_rbx;
    c->Rsp = m.mc_rsp; c->Rbp = m.mc_rbp; c->Rsi = m.mc_rsi; c->Rdi = m.mc_rdi;
    c->R8 = m.mc_r8; c->R9 = m.mc_r9; c->R10 = m.mc_r10; c->R11 = m.mc_r11;
    c->R12 = m.mc_r12; c->R13 = m.mc_r13; c->R14 = m.mc_r14; c->R15 = m.mc_r15;
    c->Rip = m.mc_rip;
    c->EFlags = DWORD(m.mc_rflags);
    c->SegCs = WORD(m.mc_cs);
    c->SegSs = WORD(m.mc_ss);
    // The FXSAVE area: MXCSR at byte 24, XMM0..15 from byte 160.
    const auto* fx = reinterpret_cast<const uint8_t*>(m.mc_fpstate);
    std::memcpy(&c->MxCsr, fx + 24, 4);
    std::memcpy(&c->Xmm0, fx + 160, 16 * sizeof(M128A));
}

void from_context(const CONTEXT& c, mcontext_t* m) {
    m->mc_rax = c.Rax; m->mc_rcx = c.Rcx; m->mc_rdx = c.Rdx; m->mc_rbx = c.Rbx;
    m->mc_rsp = c.Rsp; m->mc_rbp = c.Rbp; m->mc_rsi = c.Rsi; m->mc_rdi = c.Rdi;
    m->mc_r8 = c.R8; m->mc_r9 = c.R9; m->mc_r10 = c.R10; m->mc_r11 = c.R11;
    m->mc_r12 = c.R12; m->mc_r13 = c.R13; m->mc_r14 = c.R14; m->mc_r15 = c.R15;
    m->mc_rip = c.Rip;
    m->mc_rflags = (m->mc_rflags & ~0xFFFull) | (c.EFlags & 0xFFF);   // the arithmetic and control flags only
    auto* fx = reinterpret_cast<uint8_t*>(m->mc_fpstate);
    std::memcpy(fx + 24, &c.MxCsr, 4);
    std::memcpy(fx + 160, &c.Xmm0, 16 * sizeof(M128A));
}

// The vectored handlers in their order; EXCEPTION_CONTINUE_EXECUTION or EXCEPTION_CONTINUE_SEARCH.
LONG run_handlers(EXCEPTION_POINTERS* pointers) {
    PVECTORED_EXCEPTION_HANDLER order[kMaxHandlers];
    int keys[kMaxHandlers], n = 0;
    for (int i = 0; i < kMaxHandlers; ++i) {
        if (auto h = g_handlers[i].load(std::memory_order_acquire)) {
            const int key = g_order[i].load(std::memory_order_relaxed);
            int j = n++;
            while (j > 0 && keys[j - 1] > key) {
                keys[j] = keys[j - 1];
                order[j] = order[j - 1];
                --j;
            }
            keys[j] = key;
            order[j] = h;
        }
    }
    for (int i = 0; i < n; ++i)
        if (order[i](pointers) == EXCEPTION_CONTINUE_EXECUTION) return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}

// What every exception goes through: true when it was taken and execution goes on.
bool dispatch(EXCEPTION_RECORD* record, CONTEXT* context) {
    EXCEPTION_POINTERS pointers{record, context};
    if (tl_depth > 2) return false;
    ++tl_depth;
    const LONG result = run_handlers(&pointers);
    --tl_depth;
    if (result == EXCEPTION_CONTINUE_EXECUTION) return true;
    if (win32::TryFrame* frame = tl_try) {
        tl_try = frame->outer;   // the __except block runs outside its own __try
        siglongjmp(frame->jump, 1);
    }
    if (auto filter = g_filter.load(std::memory_order_acquire)) {
        ++tl_depth;
        const LONG f = filter(&pointers);
        --tl_depth;
        if (f == EXCEPTION_CONTINUE_EXECUTION) return true;
        if (f == EXCEPTION_EXECUTE_HANDLER) win32::shell_exit(int(record->ExceptionCode));
    }
    return false;
}

void on_signal(int signal, siginfo_t* info, void* raw) {
    auto* uc = static_cast<ucontext_t*>(raw);
    EXCEPTION_RECORD record{};
    record.ExceptionCode = code_of(signal, info);
    record.ExceptionAddress = reinterpret_cast<PVOID>(uc->uc_mcontext.mc_rip);
    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        // The page-fault error code: bit 1 a write, bit 4 an instruction fetch.
        const uint64_t err = uc->uc_mcontext.mc_err;
        record.NumberParameters = 4;
        record.ExceptionInformation[0] = (err & 0x10) ? 8 : (err & 0x2) ? 1 : 0;
        record.ExceptionInformation[1] = reinterpret_cast<ULONG_PTR>(info ? info->si_addr : nullptr);
        // Beyond Windows' two: the trap number and error code (kar-ns2-ps5-recomp). A protection fault (trap 9: a
        // non-canonical address, a misaligned aligned-SSE access) also lands here as SIGSEGV/SIGBUS, and FreeBSD then
        // reports the instruction's own address in si_addr, so the report needs these to tell it from a page fault (12).
        record.ExceptionInformation[2] = uc->uc_mcontext.mc_trapno;
        record.ExceptionInformation[3] = err;
    }
    CONTEXT context;
    to_context(uc->uc_mcontext, &context);
    if (dispatch(&record, &context)) {
        from_context(context, &uc->uc_mcontext);
        return;
    }
    // Nobody took it: as before any of this was installed.
    sigaction(signal, &g_previous[signal], nullptr);
}

void install() {
    std::call_once(g_installed, [] {
        struct sigaction action{};
        action.sa_sigaction = on_signal;
        action.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
        sigemptyset(&action.sa_mask);
        for (int s : kSignals) sigaction(s, &action, &g_previous[s]);
    });
}

}  // namespace

win32::TryFrame::TryFrame() : outer(tl_try) {
    install();
    tl_try = this;
}

win32::TryFrame::~TryFrame() {
    if (tl_try == this) tl_try = outer;
}

PVOID AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler) {
    install();
    for (int i = 0; i < kMaxHandlers; ++i) {
        PVECTORED_EXCEPTION_HANDLER empty = nullptr;
        if (g_handlers[i].load() == nullptr) {
            g_order[i].store(first ? g_next_first.fetch_sub(1) : g_next_last.fetch_add(1));
            if (g_handlers[i].compare_exchange_strong(empty, handler)) return &g_handlers[i];
        }
    }
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
}

ULONG RemoveVectoredExceptionHandler(PVOID handle) {
    auto* slot = static_cast<std::atomic<PVECTORED_EXCEPTION_HANDLER>*>(handle);
    if (slot < g_handlers || slot >= g_handlers + kMaxHandlers) return 0;
    slot->store(nullptr, std::memory_order_release);
    return 1;
}

LPTOP_LEVEL_EXCEPTION_FILTER SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter) {
    install();
    return g_filter.exchange(filter);
}

void RtlCaptureContext(PCONTEXT context) {
    ucontext_t uc;
    getcontext(&uc);
    to_context(uc.uc_mcontext, context);
}

void RaiseException(DWORD code, DWORD flags, DWORD count, const ULONG_PTR* arguments) {
    EXCEPTION_RECORD record{};
    record.ExceptionCode = code;
    record.ExceptionFlags = flags;
    record.ExceptionAddress = __builtin_return_address(0);
    record.NumberParameters = count < EXCEPTION_MAXIMUM_PARAMETERS ? count : EXCEPTION_MAXIMUM_PARAMETERS;
    for (DWORD i = 0; i < record.NumberParameters && arguments; ++i) record.ExceptionInformation[i] = arguments[i];
    CONTEXT context;
    RtlCaptureContext(&context);
    if (dispatch(&record, &context) && !(flags & EXCEPTION_NONCONTINUABLE)) {
        // A handler took a continuable exception: Windows returns to the caller here. The runtime raises
        // only non-continuable ones, so this is never reached.
    }
    std::fprintf(stderr, "[nxrt] unhandled exception 0x%08x\n", static_cast<unsigned>(code));
    win32::shell_exit(int(code));
}

// ---- unwinding by frame pointers ------------------------------------------------------------------
namespace {
RUNTIME_FUNCTION g_frame_entry{};
}  // namespace

PRUNTIME_FUNCTION RtlLookupFunctionEntry(DWORD64, PDWORD64 image_base, PUNWIND_HISTORY_TABLE) {
    if (image_base) *image_base = 0;
    return &g_frame_entry;
}

PEXCEPTION_ROUTINE RtlVirtualUnwind(DWORD, DWORD64, DWORD64, PRUNTIME_FUNCTION, PCONTEXT c, PVOID* handler_data,
                                    PDWORD64 establisher, PKNONVOLATILE_CONTEXT_POINTERS) {
    if (handler_data) *handler_data = nullptr;
    if (establisher) *establisher = c->Rbp;
    const uint64_t frame = c->Rbp;
    if (!frame || frame % 8 || IsBadReadPtr(reinterpret_cast<const void*>(frame), 16)) {
        c->Rip = 0;
        return nullptr;
    }
    const auto* saved = reinterpret_cast<const uint64_t*>(frame);
    c->Rbp = saved[0];
    c->Rip = saved[1];
    c->Rsp = frame + 16;
    return nullptr;
}
