// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: Win32 fibers (win32_api.h).
//
// A fiber is its saved stack pointer; everything else a switch keeps is on its stack. The switch pushes
// the System V callee-saved registers (rbp, rbx, r12-r15), MXCSR and the x87 control word, stores the stack
// pointer, loads the other fiber's and pops the same. A new fiber's stack is laid out as if it had
// switched away at the start of fiber_start, with default MXCSR and control word.
#include <pthread.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "win32_internal.h"

namespace {

struct Fiber {
    void* sp = nullptr;
    LPFIBER_START_ROUTINE start = nullptr;
    LPVOID parameter = nullptr;
    void* stack = nullptr;          // VirtualAlloc'd; null for a thread converted to a fiber
    bool thread = false;
};

thread_local Fiber* tl_current = nullptr;

extern "C" __attribute__((naked)) void win32_fiber_switch(void** /*save*/, void* /*load*/) {
    __asm__ volatile(
        "pushq %rbp\n\t"
        "pushq %rbx\n\t"
        "pushq %r12\n\t"
        "pushq %r13\n\t"
        "pushq %r14\n\t"
        "pushq %r15\n\t"
        "subq $8, %rsp\n\t"
        "stmxcsr (%rsp)\n\t"
        "fnstcw 4(%rsp)\n\t"
        "movq %rsp, (%rdi)\n\t"
        "movq %rsi, %rsp\n\t"
        "ldmxcsr (%rsp)\n\t"
        "fldcw 4(%rsp)\n\t"
        "addq $8, %rsp\n\t"
        "popq %r15\n\t"
        "popq %r14\n\t"
        "popq %r13\n\t"
        "popq %r12\n\t"
        "popq %rbx\n\t"
        "popq %rbp\n\t"
        "retq\n\t");
}

[[noreturn]] void fiber_start() {
    Fiber* f = tl_current;
    f->start(f->parameter);
    // A fiber's function returning ends the thread on Windows too.
    pthread_exit(nullptr);
}

}  // namespace

LPVOID CreateFiber(SIZE_T stack_size, LPFIBER_START_ROUTINE start, LPVOID parameter) {
    const SIZE_T size = stack_size ? (stack_size + 0xFFFF) & ~SIZE_T(0xFFFF) : SIZE_T(1) << 20;
    void* stack = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!stack) return nullptr;
    auto* f = new Fiber;
    f->start = start;
    f->parameter = parameter;
    f->stack = stack;
    // From the top (16-byte aligned): a zero return address (fiber_start never returns), fiber_start as the
    // switch's return address, six registers, then MXCSR and the control word.
    auto* top = reinterpret_cast<uint64_t*>(static_cast<char*>(stack) + size);
    uint64_t* sp = top - 9;
    sp[8] = 0;
    sp[7] = reinterpret_cast<uint64_t>(&fiber_start);
    for (int i = 1; i <= 6; ++i) sp[i] = 0;
    sp[0] = 0x1F80ull | (0x037Full << 32);   // MXCSR default, x87 control word default
    f->sp = sp;
    return f;
}

LPVOID ConvertThreadToFiber(LPVOID parameter) {
    if (tl_current) {
        SetLastError(ERROR_ALREADY_FIBER);
        return nullptr;
    }
    auto* f = new Fiber;
    f->parameter = parameter;
    f->thread = true;
    tl_current = f;
    return f;
}

BOOL ConvertFiberToThread() {
    if (!tl_current || !tl_current->thread) return FALSE;
    delete tl_current;
    tl_current = nullptr;
    return TRUE;
}

void SwitchToFiber(LPVOID fiber) {
    auto* to = static_cast<Fiber*>(fiber);
    Fiber* from = tl_current;
    if (!to || !from) {
        std::fprintf(stderr, "[nxrt] SwitchToFiber without a fiber\n");
        std::abort();
    }
    tl_current = to;
    win32_fiber_switch(&from->sp, to->sp);
}

void DeleteFiber(LPVOID fiber) {
    auto* f = static_cast<Fiber*>(fiber);
    if (!f) return;
    if (f->stack) VirtualFree(f->stack, 0, MEM_RELEASE);
    if (f == tl_current) tl_current = nullptr;
    delete f;
}

PVOID GetCurrentFiber() { return tl_current; }
PVOID GetFiberData() { return tl_current ? tl_current->parameter : nullptr; }
