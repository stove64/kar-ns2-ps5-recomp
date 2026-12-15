// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: Win32 errors, handles, synchronisation, threads and time (win32_api.h), on pthreads
// and the console's kernel calls.
//
// Handles are pointers to Object. GetCurrentProcess() and GetCurrentThread() are the pseudo handles
// -1 and -2, as on Windows. Waitable objects share one design: a mutex and condition variable of
// their own, a `signaled` predicate, and an `acquire` step that auto-reset objects use to take the
// signal. Slim locks and condition variables keep a lazily made implementation in their one pointer,
// so the static initialisers SRWLOCK_INIT and CONDITION_VARIABLE_INIT keep working.
#include <pthread.h>
#include <pthread_np.h>
#include <sched.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

#include <ps5platform/kernel.h>

#include "win32_internal.h"

using win32::Object;
using win32::release;

namespace {

thread_local DWORD tl_error = 0;

// ---- objects --------------------------------------------------------------------------------------

struct Waitable : Object {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond;
    Waitable() {
        pthread_condattr_t attributes;
        pthread_condattr_init(&attributes);
        pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
        pthread_cond_init(&cond, &attributes);
        pthread_condattr_destroy(&attributes);
    }
    ~Waitable() override {
        pthread_cond_destroy(&cond);
        pthread_mutex_destroy(&mutex);
    }
    // Under `mutex`. signaled: the wait may end now. acquire: what ending it takes (auto reset).
    virtual bool signaled() = 0;
    virtual void acquire() {}
    // Under `mutex`: the time at which the object becomes signaled by itself (timers), or 0.
    virtual uint64_t ready_at_ns() { return 0; }
};

uint64_t now_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}

timespec to_timespec(uint64_t ns) {
    return timespec{time_t(ns / 1000000000ull), long(ns % 1000000000ull)};
}

struct Event final : Waitable {
    bool manual = false, state = false;
    bool signaled() override { return state; }
    void acquire() override {
        if (!manual) state = false;
    }
};

struct Mutex final : Waitable {
    pthread_t owner{};
    int depth = 0;
    bool signaled() override { return depth == 0 || pthread_equal(owner, pthread_self()); }
    void acquire() override {
        owner = pthread_self();
        ++depth;
    }
};

struct Timer final : Waitable {
    bool manual = false, state = false, armed = false;
    uint64_t due_ns = 0, period_ns = 0;
    void update() {
        if (armed && now_ns() >= due_ns) {
            state = true;
            if (period_ns) due_ns += period_ns;
            else armed = false;
        }
    }
    bool signaled() override {
        update();
        return state;
    }
    void acquire() override {
        if (!manual) state = false;
    }
    uint64_t ready_at_ns() override { return armed ? due_ns : 0; }
};

struct Thread final : Waitable {
    pthread_t handle{};
    DWORD id = 0;
    LPTHREAD_START_ROUTINE start = nullptr;
    LPVOID parameter = nullptr;
    bool started = false;     // ResumeThread let a CREATE_SUSPENDED thread go
    bool finished = false;
    DWORD exit_code = 259;    // STILL_ACTIVE
    int priority = THREAD_PRIORITY_NORMAL;
    std::atomic<bool>* stack_done = nullptr;   // set when the thread is off its stack (CreateThread's stacks)
    bool signaled() override { return finished; }
};

std::atomic<DWORD> g_next_thread_id{1};
thread_local Thread* tl_self = nullptr;

// The calling thread's Thread object; made on first use for threads CreateThread did not start.
Thread* self() {
    if (!tl_self) {
        auto* t = new Thread;
        t->handle = pthread_self();
        t->id = g_next_thread_id.fetch_add(1);
        t->started = true;
        tl_self = t;   // one reference, the thread's own, never released (a thread's handle outlives it)
    }
    return tl_self;
}

HANDLE kCurrentProcess = reinterpret_cast<HANDLE>(intptr_t(-1));
HANDLE kCurrentThread = reinterpret_cast<HANDLE>(intptr_t(-2));

Thread* thread_of(HANDLE handle) {
    if (handle == kCurrentThread) return self();
    return dynamic_cast<Thread*>(static_cast<Object*>(handle));
}

// Wait for one object: WAIT_OBJECT_0 or WAIT_TIMEOUT.
DWORD wait_one(Waitable* w, DWORD milliseconds) {
    const uint64_t deadline = milliseconds == INFINITE ? 0 : now_ns() + uint64_t(milliseconds) * 1000000ull;
    pthread_mutex_lock(&w->mutex);
    DWORD result = WAIT_TIMEOUT;
    for (;;) {
        if (w->signaled()) {
            w->acquire();
            result = WAIT_OBJECT_0;
            break;
        }
        const uint64_t now = now_ns();
        if (deadline && now >= deadline) break;
        uint64_t until = deadline;
        if (const uint64_t ready = w->ready_at_ns(); ready && (!until || ready < until)) until = ready;
        if (until) {
            const timespec ts = to_timespec(until);
            pthread_cond_timedwait(&w->cond, &w->mutex, &ts);
        } else {
            pthread_cond_wait(&w->cond, &w->mutex);
        }
    }
    pthread_mutex_unlock(&w->mutex);
    return result;
}

void* thread_trampoline(void* argument) {
    auto* t = static_cast<Thread*>(argument);
    tl_self = t;
    // A thread starts with the title's MXCSR, flush-to-zero and denormals-are-zero (0x9fe0); the lifted code was written
    // for IEEE arithmetic, which Windows threads have: round to nearest, all exceptions masked.
    _mm_setcsr(0x1F80);
    pthread_mutex_lock(&t->mutex);
    while (!t->started) pthread_cond_wait(&t->cond, &t->mutex);
    pthread_mutex_unlock(&t->mutex);
    const DWORD code = t->start(t->parameter);
    pthread_mutex_lock(&t->mutex);
    t->exit_code = code;
    t->finished = true;
    pthread_cond_broadcast(&t->cond);
    pthread_mutex_unlock(&t->mutex);
    std::atomic<bool>* done = t->stack_done;   // t may be gone after the release below
    release(t);   // the thread's own reference
    if (done) done->store(true, std::memory_order_release);
    return nullptr;
}

// ---- thread stacks --------------------------------------------------------------------------------
// A thread's stack comes from the title's direct memory (VirtualAlloc, win32_memory.cpp), not from the console's
// pthread stacks, which are charged to flexible memory: the runtime's 64 MiB per guest thread (a reservation on
// Windows) ran that out at the 8th thread (2026-12-13). The lowest 16 KiB is a guard page. A stack is freed once its
// thread has ended and been joined, which the next CreateThread does.
struct Stack {
    pthread_t thread{};
    void* memory = nullptr;
    std::atomic<bool>* done = nullptr;
    SIZE_T size = 0;   // above the guard
};
std::mutex g_stacks_mutex;
std::vector<Stack> g_stacks;
constexpr SIZE_T kStackGuard = 0x4000;

void reap_stacks() {
    std::lock_guard lock(g_stacks_mutex);
    for (size_t i = 0; i < g_stacks.size();) {
        Stack& s = g_stacks[i];
        if (!s.done->load(std::memory_order_acquire)) {
            ++i;
            continue;
        }
        pthread_join(s.thread, nullptr);   // it has returned from the trampoline: this does not wait long
        VirtualFree(s.memory, 0, MEM_RELEASE);
        delete s.done;
        s = g_stacks.back();
        g_stacks.pop_back();
    }
}

// ---- slim reader/writer lock ----------------------------------------------------------------------
struct Srw {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t readers_cv = PTHREAD_COND_INITIALIZER, writers_cv = PTHREAD_COND_INITIALIZER;
    int readers = 0, writers_waiting = 0;
    bool writer = false;
};

template <class T, class P>
T* lazy(P* holder) {
    auto* slot = reinterpret_cast<std::atomic<T*>*>(&holder->Ptr);
    T* existing = slot->load(std::memory_order_acquire);
    if (existing) return existing;
    auto* made = new T;
    if (slot->compare_exchange_strong(existing, made, std::memory_order_acq_rel)) return made;
    delete made;
    return existing;
}

Srw* srw(PSRWLOCK lock) { return lazy<Srw>(lock); }

// ---- condition variable ---------------------------------------------------------------------------
struct Cv {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond;
    uint64_t generation = 0;
    Cv() {
        pthread_condattr_t attributes;
        pthread_condattr_init(&attributes);
        pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
        pthread_cond_init(&cond, &attributes);
        pthread_condattr_destroy(&attributes);
    }
};

Cv* cv(PCONDITION_VARIABLE c) { return lazy<Cv>(c); }

struct CriticalSection {
    pthread_mutex_t mutex;
    CriticalSection() {
        pthread_mutexattr_t attributes;
        pthread_mutexattr_init(&attributes);
        pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&mutex, &attributes);
        pthread_mutexattr_destroy(&attributes);
    }
};

CriticalSection* section_of(LPCRITICAL_SECTION section) {
    auto* slot = reinterpret_cast<std::atomic<CriticalSection*>*>(&section->impl);
    CriticalSection* existing = slot->load(std::memory_order_acquire);
    if (existing) return existing;
    auto* made = new CriticalSection;
    if (slot->compare_exchange_strong(existing, made, std::memory_order_acq_rel)) return made;
    delete made;
    return existing;
}

// ---- time helpers ---------------------------------------------------------------------------------
constexpr uint64_t kFileTimeUnixEpoch = 116444736000000000ull;   // 1601-01-01 to 1970-01-01, in 100 ns

void to_filetime(uint64_t hundred_ns, LPFILETIME out) {
    out->dwLowDateTime = DWORD(hundred_ns);
    out->dwHighDateTime = DWORD(hundred_ns >> 32);
}

uint64_t realtime_filetime() {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    return kFileTimeUnixEpoch + uint64_t(t.tv_sec) * 10000000ull + uint64_t(t.tv_nsec) / 100;
}

void to_systemtime(const tm& t, int milliseconds, LPSYSTEMTIME out) {
    out->wYear = WORD(t.tm_year + 1900);
    out->wMonth = WORD(t.tm_mon + 1);
    out->wDayOfWeek = WORD(t.tm_wday);
    out->wDay = WORD(t.tm_mday);
    out->wHour = WORD(t.tm_hour);
    out->wMinute = WORD(t.tm_min);
    out->wSecond = WORD(t.tm_sec);
    out->wMilliseconds = WORD(milliseconds);
}

long processors() {
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 && n <= 64 ? n : 16;
}

}  // namespace

// ---- errors ---------------------------------------------------------------------------------------
DWORD GetLastError() { return tl_error; }
void SetLastError(DWORD error) { tl_error = error; }

void win32::set_error_from_errno(int error) {
    switch (error) {
        case 0: SetLastError(ERROR_SUCCESS); break;
        case ENOENT: SetLastError(ERROR_FILE_NOT_FOUND); break;
        case ENOTDIR: SetLastError(ERROR_PATH_NOT_FOUND); break;
        case EACCES: case EPERM: case EROFS: SetLastError(ERROR_ACCESS_DENIED); break;
        case EBADF: SetLastError(ERROR_INVALID_HANDLE); break;
        case ENOMEM: SetLastError(ERROR_NOT_ENOUGH_MEMORY); break;
        case EEXIST: SetLastError(ERROR_ALREADY_EXISTS); break;
        case EINVAL: SetLastError(ERROR_INVALID_PARAMETER); break;
        default: SetLastError(0x20000000u | DWORD(error));   // customer bit: the errno, for logs
    }
}

// ---- handles --------------------------------------------------------------------------------------
BOOL CloseHandle(HANDLE handle) {
    if (!handle || handle == INVALID_HANDLE_VALUE || handle == kCurrentThread) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    release(static_cast<Object*>(handle));
    return TRUE;
}

HANDLE GetCurrentProcess() { return kCurrentProcess; }
HANDLE GetCurrentThread() { return kCurrentThread; }
DWORD GetCurrentProcessId() { return DWORD(getpid()); }
DWORD GetCurrentThreadId() { return self()->id; }

BOOL DuplicateHandle(HANDLE, HANDLE source, HANDLE, HANDLE* target, DWORD, BOOL, DWORD) {
    Object* object = source == kCurrentThread ? self() : static_cast<Object*>(source);
    if (!object || source == kCurrentProcess || !target) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    object->refs.fetch_add(1, std::memory_order_relaxed);
    *target = object;
    return TRUE;
}

DWORD WaitForSingleObject(HANDLE handle, DWORD milliseconds) {
    if (handle == kCurrentThread || handle == kCurrentProcess) {   // never signaled while we run
        Sleep(milliseconds == INFINITE ? 0x7fffffff : milliseconds);
        return WAIT_TIMEOUT;
    }
    auto* w = dynamic_cast<Waitable*>(static_cast<Object*>(handle));
    if (!w) {
        SetLastError(ERROR_INVALID_HANDLE);
        return WAIT_FAILED;
    }
    return wait_one(w, milliseconds);
}

DWORD WaitForSingleObjectEx(HANDLE handle, DWORD milliseconds, BOOL) { return WaitForSingleObject(handle, milliseconds); }

// Polls: the runtime waits on several objects only off its hot paths.
DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL wait_all, DWORD milliseconds) {
    const uint64_t deadline = milliseconds == INFINITE ? 0 : now_ns() + uint64_t(milliseconds) * 1000000ull;
    for (;;) {
        DWORD ready = 0, first = WAIT_TIMEOUT;
        for (DWORD i = 0; i < count; ++i) {
            auto* w = dynamic_cast<Waitable*>(static_cast<Object*>(handles[i]));
            if (!w) {
                SetLastError(ERROR_INVALID_HANDLE);
                return WAIT_FAILED;
            }
            pthread_mutex_lock(&w->mutex);
            const bool s = w->signaled();
            if (s && !wait_all && first == WAIT_TIMEOUT) {
                w->acquire();
                first = WAIT_OBJECT_0 + i;
            }
            pthread_mutex_unlock(&w->mutex);
            ready += s;
        }
        if (!wait_all && first != WAIT_TIMEOUT) return first;
        if (wait_all && ready == count) {
            for (DWORD i = 0; i < count; ++i) {
                auto* w = static_cast<Waitable*>(static_cast<Object*>(handles[i]));
                pthread_mutex_lock(&w->mutex);
                w->acquire();
                pthread_mutex_unlock(&w->mutex);
            }
            return WAIT_OBJECT_0;
        }
        if (deadline && now_ns() >= deadline) return WAIT_TIMEOUT;
        usleep(500);
    }
}

// ---- events, mutexes, timers ----------------------------------------------------------------------
HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL manual_reset, BOOL initial, LPCSTR) {
    auto* e = new Event;
    e->manual = manual_reset;
    e->state = initial;
    return e;
}

HANDLE CreateEventW(LPSECURITY_ATTRIBUTES a, BOOL manual_reset, BOOL initial, LPCWSTR) {
    return CreateEventA(a, manual_reset, initial, nullptr);
}

namespace {
template <class F>
BOOL with_event(HANDLE handle, F f) {
    auto* e = dynamic_cast<Event*>(static_cast<Object*>(handle));
    if (!e) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&e->mutex);
    f(e);
    pthread_cond_broadcast(&e->cond);
    pthread_mutex_unlock(&e->mutex);
    return TRUE;
}
}  // namespace

BOOL SetEvent(HANDLE event) { return with_event(event, [](Event* e) { e->state = true; }); }
BOOL ResetEvent(HANDLE event) { return with_event(event, [](Event* e) { e->state = false; }); }

// Named mutexes are per process here: the console runs one copy of the title, so a name never
// meets another process's (GetLastError says ERROR_SUCCESS: "it did not exist").
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES, BOOL initial_owner, LPCSTR) {
    auto* m = new Mutex;
    if (initial_owner) m->acquire();
    SetLastError(ERROR_SUCCESS);
    return m;
}

HANDLE CreateMutexW(LPSECURITY_ATTRIBUTES a, BOOL initial_owner, LPCWSTR) { return CreateMutexA(a, initial_owner, nullptr); }

BOOL ReleaseMutex(HANDLE mutex) {
    auto* m = dynamic_cast<Mutex*>(static_cast<Object*>(mutex));
    if (!m) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    pthread_mutex_lock(&m->mutex);
    const bool owned = m->depth > 0 && pthread_equal(m->owner, pthread_self());
    if (owned && --m->depth == 0) pthread_cond_broadcast(&m->cond);
    pthread_mutex_unlock(&m->mutex);
    return owned;
}

HANDLE CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD flags, DWORD) {
    auto* t = new Timer;
    t->manual = flags & CREATE_WAITABLE_TIMER_MANUAL_RESET;
    return t;
}

HANDLE CreateWaitableTimerW(LPSECURITY_ATTRIBUTES a, BOOL manual_reset, LPCWSTR name) {
    return CreateWaitableTimerExW(a, name, manual_reset ? CREATE_WAITABLE_TIMER_MANUAL_RESET : 0, 0);
}

// due < 0: relative, in 100 ns units. due >= 0: an absolute UTC FILETIME.
BOOL SetWaitableTimer(HANDLE timer, const LARGE_INTEGER* due, LONG period, PTIMERAPCROUTINE, LPVOID, BOOL) {
    auto* t = dynamic_cast<Timer*>(static_cast<Object*>(timer));
    if (!t || !due) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    uint64_t delay_ns;
    if (due->QuadPart < 0) {
        delay_ns = uint64_t(-due->QuadPart) * 100;
    } else {
        const uint64_t now = realtime_filetime();
        delay_ns = uint64_t(due->QuadPart) > now ? (uint64_t(due->QuadPart) - now) * 100 : 0;
    }
    pthread_mutex_lock(&t->mutex);
    t->state = false;
    t->armed = true;
    t->due_ns = now_ns() + delay_ns;
    t->period_ns = period > 0 ? uint64_t(period) * 1000000ull : 0;
    pthread_cond_broadcast(&t->cond);
    pthread_mutex_unlock(&t->mutex);
    return TRUE;
}

BOOL SetWaitableTimerEx(HANDLE timer, const LARGE_INTEGER* due, LONG period, PTIMERAPCROUTINE routine, LPVOID arg,
                        PREASON_CONTEXT, ULONG) {
    return SetWaitableTimer(timer, due, period, routine, arg, FALSE);
}

BOOL CancelWaitableTimer(HANDLE timer) {
    auto* t = dynamic_cast<Timer*>(static_cast<Object*>(timer));
    if (!t) return FALSE;
    pthread_mutex_lock(&t->mutex);
    t->armed = false;
    pthread_mutex_unlock(&t->mutex);
    return TRUE;
}

// ---- slim locks -----------------------------------------------------------------------------------
void InitializeSRWLock(PSRWLOCK lock) { lock->Ptr = nullptr; }

void AcquireSRWLockExclusive(PSRWLOCK lock) {
    Srw* s = srw(lock);
    pthread_mutex_lock(&s->mutex);
    ++s->writers_waiting;
    while (s->writer || s->readers) pthread_cond_wait(&s->writers_cv, &s->mutex);
    --s->writers_waiting;
    s->writer = true;
    pthread_mutex_unlock(&s->mutex);
}

void AcquireSRWLockShared(PSRWLOCK lock) {
    Srw* s = srw(lock);
    pthread_mutex_lock(&s->mutex);
    // Writers first, as Windows' slim locks do, so a stream of readers cannot starve one.
    while (s->writer || s->writers_waiting) pthread_cond_wait(&s->readers_cv, &s->mutex);
    ++s->readers;
    pthread_mutex_unlock(&s->mutex);
}

BOOLEAN TryAcquireSRWLockExclusive(PSRWLOCK lock) {
    Srw* s = srw(lock);
    pthread_mutex_lock(&s->mutex);
    const bool ok = !s->writer && !s->readers;
    if (ok) s->writer = true;
    pthread_mutex_unlock(&s->mutex);
    return ok;
}

BOOLEAN TryAcquireSRWLockShared(PSRWLOCK lock) {
    Srw* s = srw(lock);
    pthread_mutex_lock(&s->mutex);
    const bool ok = !s->writer && !s->writers_waiting;
    if (ok) ++s->readers;
    pthread_mutex_unlock(&s->mutex);
    return ok;
}

void ReleaseSRWLockExclusive(PSRWLOCK lock) {
    Srw* s = srw(lock);
    pthread_mutex_lock(&s->mutex);
    s->writer = false;
    if (s->writers_waiting) pthread_cond_signal(&s->writers_cv);
    else pthread_cond_broadcast(&s->readers_cv);
    pthread_mutex_unlock(&s->mutex);
}

void ReleaseSRWLockShared(PSRWLOCK lock) {
    Srw* s = srw(lock);
    pthread_mutex_lock(&s->mutex);
    if (--s->readers == 0 && s->writers_waiting) pthread_cond_signal(&s->writers_cv);
    pthread_mutex_unlock(&s->mutex);
}

// ---- condition variables --------------------------------------------------------------------------
void InitializeConditionVariable(PCONDITION_VARIABLE c) { c->Ptr = nullptr; }

// The generation is read before the slim lock is let go, and a waker bumps it after changing what the
// waiter waits for (which it does under the same slim lock): a wake can never fall between the two.
BOOL SleepConditionVariableSRW(PCONDITION_VARIABLE c, PSRWLOCK lock, DWORD milliseconds, ULONG flags) {
    Cv* v = cv(c);
    const bool shared = flags & CONDITION_VARIABLE_LOCKMODE_SHARED;
    pthread_mutex_lock(&v->mutex);
    const uint64_t generation = v->generation;
    if (shared) ReleaseSRWLockShared(lock);
    else ReleaseSRWLockExclusive(lock);
    bool woken = true;
    if (milliseconds == INFINITE) {
        while (v->generation == generation) pthread_cond_wait(&v->cond, &v->mutex);
    } else {
        const timespec ts = to_timespec(now_ns() + uint64_t(milliseconds) * 1000000ull);
        while (v->generation == generation) {
            if (pthread_cond_timedwait(&v->cond, &v->mutex, &ts) == ETIMEDOUT) {
                woken = v->generation != generation;
                break;
            }
        }
    }
    pthread_mutex_unlock(&v->mutex);
    if (shared) AcquireSRWLockShared(lock);
    else AcquireSRWLockExclusive(lock);
    if (!woken) SetLastError(ERROR_TIMEOUT);
    return woken;
}

void WakeConditionVariable(PCONDITION_VARIABLE c) {
    Cv* v = cv(c);
    pthread_mutex_lock(&v->mutex);
    ++v->generation;
    pthread_cond_signal(&v->cond);
    pthread_mutex_unlock(&v->mutex);
}

void WakeAllConditionVariable(PCONDITION_VARIABLE c) {
    Cv* v = cv(c);
    pthread_mutex_lock(&v->mutex);
    ++v->generation;
    pthread_cond_broadcast(&v->cond);
    pthread_mutex_unlock(&v->mutex);
}

// ---- critical sections ----------------------------------------------------------------------------
void InitializeCriticalSection(LPCRITICAL_SECTION section) { section->impl = new CriticalSection; }
BOOL InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION section, DWORD) {
    InitializeCriticalSection(section);
    return TRUE;
}
void DeleteCriticalSection(LPCRITICAL_SECTION section) {
    delete static_cast<CriticalSection*>(section->impl);
    section->impl = nullptr;
}
void EnterCriticalSection(LPCRITICAL_SECTION section) { pthread_mutex_lock(&section_of(section)->mutex); }
BOOL TryEnterCriticalSection(LPCRITICAL_SECTION section) {
    return pthread_mutex_trylock(&section_of(section)->mutex) == 0;
}
void LeaveCriticalSection(LPCRITICAL_SECTION section) { pthread_mutex_unlock(&section_of(section)->mutex); }

// ---- threads --------------------------------------------------------------------------------------
HANDLE CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter,
                    DWORD flags, LPDWORD thread_id) {
    auto* t = new Thread;
    t->start = start;
    t->parameter = parameter;
    t->id = g_next_thread_id.fetch_add(1);
    t->started = !(flags & CREATE_SUSPENDED);
    t->refs.store(2);   // the handle returned, and the thread's own (released when it ends)
    reap_stacks();
    const SIZE_T size = stack_size ? (stack_size + 0xFFFF) & ~SIZE_T(0xFFFF) : SIZE_T(1) << 20;
    void* memory = VirtualAlloc(nullptr, size + kStackGuard, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory) {
        delete t;
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    DWORD old = 0;
    VirtualProtect(memory, kStackGuard, PAGE_NOACCESS, &old);
    auto* done = new std::atomic<bool>(false);
    t->stack_done = done;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstack(&attributes, static_cast<char*>(memory) + kStackGuard, size);
    const int result = pthread_create(&t->handle, &attributes, thread_trampoline, t);
    pthread_attr_destroy(&attributes);
    if (result != 0) {
        VirtualFree(memory, 0, MEM_RELEASE);
        delete done;
        delete t;
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    {
        std::lock_guard lock(g_stacks_mutex);
        g_stacks.push_back({t->handle, memory, done, size});
    }
    if (thread_id) *thread_id = t->id;
    return t;
}

DWORD ResumeThread(HANDLE thread) {
    Thread* t = thread_of(thread);
    if (!t) return DWORD(-1);
    pthread_mutex_lock(&t->mutex);
    const DWORD was = t->started ? 0 : 1;
    t->started = true;
    pthread_cond_broadcast(&t->cond);
    pthread_mutex_unlock(&t->mutex);
    return was;
}

DWORD SuspendThread(HANDLE) {
    SetLastError(ERROR_NOT_SUPPORTED);
    return DWORD(-1);
}

BOOL GetExitCodeThread(HANDLE thread, LPDWORD code) {
    Thread* t = thread_of(thread);
    if (!t || !code) return FALSE;
    pthread_mutex_lock(&t->mutex);
    *code = t->exit_code;
    pthread_mutex_unlock(&t->mutex);
    return TRUE;
}

DWORD GetThreadId(HANDLE thread) {
    Thread* t = thread_of(thread);
    return t ? t->id : 0;
}

// Priorities are recorded, not applied: the console schedules a title's threads itself, and the
// runtime only uses them to favour its frame and audio threads.
BOOL SetThreadPriority(HANDLE thread, int priority) {
    Thread* t = thread_of(thread);
    if (!t) return FALSE;
    t->priority = priority;
    return TRUE;
}

int GetThreadPriority(HANDLE thread) {
    Thread* t = thread_of(thread);
    return t ? t->priority : THREAD_PRIORITY_NORMAL;
}

BOOL SetThreadPriorityBoost(HANDLE, BOOL) { return TRUE; }

DWORD_PTR SetThreadAffinityMask(HANDLE thread, DWORD_PTR mask) {
    Thread* t = thread_of(thread);
    if (!t || !mask) return 0;
    uint64_t previous = 0;
    if (scePthreadGetaffinity(t->handle, &previous) != 0) previous = (1ull << processors()) - 1;
    if (scePthreadSetaffinity(t->handle, mask) != 0) return 0;
    return previous;
}

BOOL SetThreadIdealProcessorEx(HANDLE, PPROCESSOR_NUMBER, PPROCESSOR_NUMBER previous) {
    if (previous) *previous = PROCESSOR_NUMBER{0, 0, 0};
    return TRUE;
}
DWORD SetThreadIdealProcessor(HANDLE, DWORD) { return 0; }
BOOL SetThreadInformation(HANDLE, THREAD_INFORMATION_CLASS, LPVOID, DWORD) { return TRUE; }
BOOL SetThreadStackGuarantee(PULONG) { return TRUE; }

HRESULT SetThreadDescription(HANDLE thread, PCWSTR description) {
    Thread* t = thread_of(thread);
    if (t && description) {
        char name[32] = {};
        for (int i = 0; i < 31 && description[i]; ++i) name[i] = description[i] < 128 ? char(description[i]) : '?';
        pthread_set_name_np(t->handle, name);
    }
    return S_OK;
}

BOOL GetThreadTimes(HANDLE thread, LPFILETIME creation, LPFILETIME exit, LPFILETIME kernel, LPFILETIME user) {
    if (creation) to_filetime(0, creation);
    if (exit) to_filetime(0, exit);
    if (kernel) to_filetime(0, kernel);
    if (user) {
        // Only the calling thread's own time is readable here.
        timespec t{};
        uint64_t hundred_ns = 0;
        if ((thread == kCurrentThread || thread_of(thread) == self()) && clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0)
            hundred_ns = uint64_t(t.tv_sec) * 10000000ull + uint64_t(t.tv_nsec) / 100;
        to_filetime(hundred_ns, user);
    }
    return TRUE;
}

DWORD GetCurrentProcessorNumber() {
    const int32_t cpu = sceKernelGetCurrentCpu();
    return cpu >= 0 ? DWORD(cpu) : 0;
}

void GetCurrentProcessorNumberEx(PPROCESSOR_NUMBER number) {
    number->Group = 0;
    number->Number = BYTE(GetCurrentProcessorNumber());
    number->Reserved = 0;
}

// One record per core, two hardware threads each (the PS5's eight Zen 2 cores with SMT).
BOOL GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP relationship,
                                      PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length) {
    if (relationship != RelationProcessorCore && relationship != RelationAll) {
        *length = 0;
        return TRUE;
    }
    const long threads = processors();
    const long cores = threads / 2 > 0 ? threads / 2 : 1;
    const DWORD record = sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX);
    const DWORD needed = DWORD(cores) * record;
    if (!buffer || *length < needed) {
        *length = needed;
        SetLastError(122);   // ERROR_INSUFFICIENT_BUFFER
        return FALSE;
    }
    auto* bytes = reinterpret_cast<BYTE*>(buffer);
    for (long c = 0; c < cores; ++c) {
        auto* r = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(bytes + c * record);
        std::memset(r, 0, record);
        r->Relationship = RelationProcessorCore;
        r->Size = record;
        r->Processor.Flags = threads > cores ? LTP_PC_SMT : 0;
        r->Processor.GroupCount = 1;
        r->Processor.GroupMask[0].Mask = threads > cores ? (KAFFINITY(3) << (2 * c)) : (KAFFINITY(1) << c);
    }
    *length = needed;
    return TRUE;
}

void GetSystemInfo(LPSYSTEM_INFO info) {
    std::memset(info, 0, sizeof(*info));
    info->wProcessorArchitecture = 9;   // PROCESSOR_ARCHITECTURE_AMD64
    info->dwPageSize = 0x4000;          // the console's page
    info->dwAllocationGranularity = 0x10000;
    info->lpMinimumApplicationAddress = reinterpret_cast<LPVOID>(0x10000);
    info->lpMaximumApplicationAddress = reinterpret_cast<LPVOID>(0x7FFFFFFFFFFFull);
    info->dwNumberOfProcessors = DWORD(processors());
    info->dwActiveProcessorMask = (DWORD_PTR(1) << info->dwNumberOfProcessors) - 1;
}

void Sleep(DWORD milliseconds) {
    if (!milliseconds) {
        sched_yield();
        return;
    }
    timespec ts = to_timespec(uint64_t(milliseconds) * 1000000ull);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

DWORD SleepEx(DWORD milliseconds, BOOL) {
    Sleep(milliseconds);
    return 0;
}

BOOL SwitchToThread() { return sched_yield() == 0; }

void ExitThread(DWORD code) {
    Thread* t = self();
    pthread_mutex_lock(&t->mutex);
    t->exit_code = code;
    t->finished = true;
    pthread_cond_broadcast(&t->cond);
    pthread_mutex_unlock(&t->mutex);
    // What the trampoline does after its start routine returns, which pthread_exit never comes back to: the stack goes to
    // the reaper (it joins the thread before it frees the stack) and the thread's own reference is let go. Without it
    // every thread that ended through ExitThread kept its stack and its object (kar-ns2-ps5-recomp).
    // Only for CreateThread's threads (they carry stack_done); a thread adopted by self() keeps its object.
    if (std::atomic<bool>* done = t->stack_done) {
        tl_self = nullptr;
        release(t);
        done->store(true, std::memory_order_release);
    }
    pthread_exit(nullptr);
}

// ---- process --------------------------------------------------------------------------------------
// A title never exits by itself (exit() or _exit() is reported as a crash): it asks the shell to close it and
// waits (PS5_VulkanTemplate's platform contract).
extern "C" int sceSystemServiceLoadExec(const char* path, const char* const* argv);
extern "C" int sceKernelUsleep(uint32_t microseconds);

void win32::shell_exit(int code) {
    std::fprintf(stderr, "[nxrt] exit %d: asking the shell to close the title\n", code);
    std::fflush(nullptr);
    sceSystemServiceLoadExec("exit", nullptr);
    for (;;) sceKernelUsleep(100000);
}

void ExitProcess(UINT code) { win32::shell_exit(int(code)); }

BOOL TerminateProcess(HANDLE process, UINT code) {
    if (process != kCurrentProcess) return FALSE;
    win32::shell_exit(int(code));
}

BOOL SetPriorityClass(HANDLE, DWORD) { return TRUE; }
DWORD GetPriorityClass(HANDLE) { return NORMAL_PRIORITY_CLASS; }

BOOL GetProcessAffinityMask(HANDLE, PDWORD_PTR process_mask, PDWORD_PTR system_mask) {
    const DWORD_PTR all = (DWORD_PTR(1) << processors()) - 1;
    if (process_mask) *process_mask = all;
    if (system_mask) *system_mask = all;
    return TRUE;
}

BOOL GetProcessTimes(HANDLE, LPFILETIME creation, LPFILETIME exit, LPFILETIME kernel, LPFILETIME user) {
    timespec t{};
    uint64_t hundred_ns = 0;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) == 0)
        hundred_ns = uint64_t(t.tv_sec) * 10000000ull + uint64_t(t.tv_nsec) / 100;
    if (creation) to_filetime(0, creation);
    if (exit) to_filetime(0, exit);
    if (kernel) to_filetime(0, kernel);
    if (user) to_filetime(hundred_ns, user);
    return TRUE;
}

// ---- time -----------------------------------------------------------------------------------------
// The performance counter counts nanoseconds of the monotonic clock.
BOOL QueryPerformanceCounter(LARGE_INTEGER* count) {
    count->QuadPart = LONGLONG(now_ns());
    return TRUE;
}

BOOL QueryPerformanceFrequency(LARGE_INTEGER* frequency) {
    frequency->QuadPart = 1000000000ll;
    return TRUE;
}

ULONGLONG GetTickCount64() { return now_ns() / 1000000ull; }
DWORD GetTickCount() { return DWORD(GetTickCount64()); }

void GetSystemTimeAsFileTime(LPFILETIME time) { to_filetime(realtime_filetime(), time); }
void GetSystemTimePreciseAsFileTime(LPFILETIME time) { to_filetime(realtime_filetime(), time); }

void GetLocalTime(LPSYSTEMTIME out) {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    tm local{};
    localtime_r(&t.tv_sec, &local);
    to_systemtime(local, int(t.tv_nsec / 1000000), out);
}

void GetSystemTime(LPSYSTEMTIME out) {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    tm utc{};
    gmtime_r(&t.tv_sec, &utc);
    to_systemtime(utc, int(t.tv_nsec / 1000000), out);
}

UINT timeBeginPeriod(UINT) { return TIMERR_NOERROR; }
UINT timeEndPeriod(UINT) { return TIMERR_NOERROR; }

BOOL QueryThreadCycleTime(HANDLE thread, PULONG64 cycles) {
    timespec t{};
    if (!cycles || !(thread == kCurrentThread || thread_of(thread) == self()) || clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0) {
        if (cycles) *cycles = 0;
        return FALSE;
    }
    *cycles = uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
    return TRUE;
}

// The title's memory: what direct memory it has and what is still free.
BOOL GlobalMemoryStatusEx(LPMEMORYSTATUSEX status) {
    if (!status) return FALSE;
    const uint64_t total = uint64_t(sceKernelGetDirectMemorySize());
    int64_t start = 0;
    size_t available = 0;
    if (sceKernelAvailableDirectMemorySize(0, int64_t(total), 0x10000, &start, &available) != 0) available = 0;
    status->ullTotalPhys = status->ullTotalPageFile = total;
    status->ullAvailPhys = status->ullAvailPageFile = available;
    status->ullTotalVirtual = 1ull << 47;
    status->ullAvailVirtual = 1ull << 46;
    status->ullAvailExtendedVirtual = 0;
    status->dwMemoryLoad = total ? DWORD(100 - available * 100 / total) : 0;
    return TRUE;
}

BOOL GetSystemTimes(LPFILETIME idle, LPFILETIME kernel, LPFILETIME user) {
    if (idle) to_filetime(0, idle);
    if (kernel) to_filetime(0, kernel);
    if (user) to_filetime(0, user);
    return FALSE;   // not readable on the console: callers show no CPU figure
}

// kar-ns2-ps5-recomp: the CreateThread stacks (memguard's PS5 line): how many, the direct memory they hold, and how deep
// the deepest one and all of them together have been used. A stack is zeroed when it is committed, so the first page
// from the bottom that holds anything but zeros marks the deepest point that thread reached (a read of live stacks:
// racy, but only ever an estimate).
void nxrt_ps5_stack_report(uint64_t* count, uint64_t* committed, uint64_t* max_used, uint64_t* total_used) {
    std::lock_guard lock(g_stacks_mutex);
    *count = g_stacks.size();
    *committed = *max_used = *total_used = 0;
    for (const Stack& s : g_stacks) {
        *committed += s.size + kStackGuard;
        const auto* base = static_cast<const uint64_t*>(static_cast<const void*>(static_cast<const char*>(s.memory) + kStackGuard));
        const uint64_t words = s.size / 8;
        uint64_t first = words;
        for (uint64_t page = 0; page < words; page += 512) {
            bool any = false;
            for (uint64_t i = page; i < page + 512 && i < words; ++i)
                if (base[i]) { any = true; break; }
            if (any) { first = page; break; }
        }
        const uint64_t used = (words - first) * 8;
        *total_used += used;
        if (used > *max_used) *max_used = used;
    }
}
