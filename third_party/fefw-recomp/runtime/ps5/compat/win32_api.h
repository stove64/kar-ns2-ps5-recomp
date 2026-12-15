// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: Win32 functions. win32_core.cpp implements errors, handles, synchronisation,
// threads and time; the other win32_*.cpp files the rest.
#pragma once
#include <immintrin.h>
#include <cstdio>
#include <cstdlib>
#include "win32_types.h"
#include <string.h>
#include <strings.h>

// PS5 only (win32_memory.cpp): keep [base, base + size) out of the console's hands while it stays free to the runtime:
// reserved, but VirtualQuery calls it free and a fixed-address VirtualAlloc or MapViewOfFileEx inside it succeeds. For the
// guest's alias region (runtime mem/memory.cpp). False if the range is not free now or not 64 KiB aligned.
bool nxrt_ps5_hold_free_range(uint64_t base, uint64_t size);
// ps5_watch.cpp (diagnostic): watch one guest address for writes, NXRT_PS5_WATCH=<hex> (default 0x4000001500, 0 = off).
void nxrt_ps5_watch_start();
// win32_memory.cpp: direct memory held by the compat layer, the largest free run, the total, free flexible memory.
// win32_core.cpp: CreateThread stacks: count, direct memory held, deepest use, all use (bytes).
void nxrt_ps5_stack_report(uint64_t* count, uint64_t* committed, uint64_t* max_used, uint64_t* total_used);
// win32_memory.cpp: the platform heap (malloc) in direct memory: mapped now, peak, allocations libc served instead.
// win32_memory.cpp: logs the malloc heap and the runtime's direct memory, with the growth since the last mark.
void nxrt_ps5_heap_mark(const char* what);
// win32_memory.cpp: cover a just-released granule of the guest window with a shared scratch block, and take it off again.
bool nxrt_ps5_scratch_cover(uint64_t address, uint64_t size);
bool nxrt_ps5_scratch_cover_try(uint64_t address, uint64_t size);   // from a fault handler: never waits
void nxrt_ps5_scratch_uncover(uint64_t address, uint64_t size);
// ps5_new_profile.cpp: the operator new call sites holding and having allocated the most (memory diagnostics).
void nxrt_ps5_new_report(int top);
void nxrt_ps5_heap_report(uint64_t* mapped, uint64_t* peak, uint64_t* fallbacks);
// Gives the malloc heap's free memory back to direct memory; false with an SDK that cannot (no PS5_HEAP_TRIM).
bool nxrt_ps5_heap_trim(uint64_t* in_use, uint64_t* before, uint64_t* after);
void nxrt_ps5_memory_report(uint64_t* ours, uint64_t* largest_free, uint64_t* total, uint64_t* flexible_free);

// MSVC's case-insensitive string compares, as the C library has them.
inline int _stricmp(const char* a, const char* b) { return strcasecmp(a, b); }
inline int _strnicmp(const char* a, const char* b, size_t n) { return strncasecmp(a, b, n); }
inline char* _strdup(const char* s) { return strdup(s); }

// ---- errors ----
DWORD GetLastError();
void SetLastError(DWORD error);

// ---- handles ----
BOOL CloseHandle(HANDLE handle);
HANDLE GetCurrentProcess();
HANDLE GetCurrentThread();
DWORD GetCurrentProcessId();
DWORD GetCurrentThreadId();
BOOL DuplicateHandle(HANDLE source_process, HANDLE source, HANDLE target_process, HANDLE* target,
                     DWORD access, BOOL inherit, DWORD options);
DWORD WaitForSingleObject(HANDLE handle, DWORD milliseconds);
DWORD WaitForSingleObjectEx(HANDLE handle, DWORD milliseconds, BOOL alertable);
DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL wait_all, DWORD milliseconds);

// ---- events, mutexes, timers ----
HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL manual_reset, BOOL initial, LPCSTR name);
HANDLE CreateEventW(LPSECURITY_ATTRIBUTES, BOOL manual_reset, BOOL initial, LPCWSTR name);
BOOL SetEvent(HANDLE event);
BOOL ResetEvent(HANDLE event);
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES, BOOL initial_owner, LPCSTR name);
HANDLE CreateMutexW(LPSECURITY_ATTRIBUTES, BOOL initial_owner, LPCWSTR name);
BOOL ReleaseMutex(HANDLE mutex);
HANDLE CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES, LPCWSTR name, DWORD flags, DWORD access);
HANDLE CreateWaitableTimerW(LPSECURITY_ATTRIBUTES, BOOL manual_reset, LPCWSTR name);
BOOL SetWaitableTimer(HANDLE timer, const LARGE_INTEGER* due, LONG period, PTIMERAPCROUTINE, LPVOID, BOOL resume);
BOOL SetWaitableTimerEx(HANDLE timer, const LARGE_INTEGER* due, LONG period, PTIMERAPCROUTINE, LPVOID,
                        PREASON_CONTEXT, ULONG delay);
BOOL CancelWaitableTimer(HANDLE timer);

// ---- slim locks, condition variables, critical sections ----
void InitializeSRWLock(PSRWLOCK lock);
void AcquireSRWLockExclusive(PSRWLOCK lock);
void AcquireSRWLockShared(PSRWLOCK lock);
BOOLEAN TryAcquireSRWLockExclusive(PSRWLOCK lock);
BOOLEAN TryAcquireSRWLockShared(PSRWLOCK lock);
void ReleaseSRWLockExclusive(PSRWLOCK lock);
void ReleaseSRWLockShared(PSRWLOCK lock);
void InitializeConditionVariable(PCONDITION_VARIABLE cv);
BOOL SleepConditionVariableSRW(PCONDITION_VARIABLE cv, PSRWLOCK lock, DWORD milliseconds, ULONG flags);
void WakeConditionVariable(PCONDITION_VARIABLE cv);
void WakeAllConditionVariable(PCONDITION_VARIABLE cv);
void InitializeCriticalSection(LPCRITICAL_SECTION section);
BOOL InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION section, DWORD spin);
void DeleteCriticalSection(LPCRITICAL_SECTION section);
void EnterCriticalSection(LPCRITICAL_SECTION section);
BOOL TryEnterCriticalSection(LPCRITICAL_SECTION section);
void LeaveCriticalSection(LPCRITICAL_SECTION section);

// ---- threads ----
HANDLE CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter,
                    DWORD flags, LPDWORD thread_id);
DWORD ResumeThread(HANDLE thread);
DWORD SuspendThread(HANDLE thread);       // not supported on the PS5: always fails
BOOL GetExitCodeThread(HANDLE thread, LPDWORD code);
DWORD GetThreadId(HANDLE thread);
BOOL SetThreadPriority(HANDLE thread, int priority);
int GetThreadPriority(HANDLE thread);
BOOL SetThreadPriorityBoost(HANDLE thread, BOOL disable);
DWORD_PTR SetThreadAffinityMask(HANDLE thread, DWORD_PTR mask);
BOOL SetThreadIdealProcessorEx(HANDLE thread, PPROCESSOR_NUMBER ideal, PPROCESSOR_NUMBER previous);
DWORD SetThreadIdealProcessor(HANDLE thread, DWORD ideal);
BOOL SetThreadInformation(HANDLE thread, THREAD_INFORMATION_CLASS cls, LPVOID info, DWORD size);
BOOL SetThreadStackGuarantee(PULONG size);
HRESULT SetThreadDescription(HANDLE thread, PCWSTR description);
BOOL GetThreadTimes(HANDLE thread, LPFILETIME creation, LPFILETIME exit, LPFILETIME kernel, LPFILETIME user);
DWORD GetCurrentProcessorNumber();
void GetCurrentProcessorNumberEx(PPROCESSOR_NUMBER number);
BOOL GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP relationship,
                                      PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length);
void GetSystemInfo(LPSYSTEM_INFO info);
void Sleep(DWORD milliseconds);
DWORD SleepEx(DWORD milliseconds, BOOL alertable);
BOOL SwitchToThread();
inline void YieldProcessor() { _mm_pause(); }
[[noreturn]] void ExitThread(DWORD code);

// ---- process ----
[[noreturn]] void ExitProcess(UINT code);
BOOL TerminateProcess(HANDLE process, UINT code);
BOOL SetPriorityClass(HANDLE process, DWORD cls);
DWORD GetPriorityClass(HANDLE process);
BOOL GetProcessAffinityMask(HANDLE process, PDWORD_PTR process_mask, PDWORD_PTR system_mask);
BOOL GetProcessTimes(HANDLE process, LPFILETIME creation, LPFILETIME exit, LPFILETIME kernel, LPFILETIME user);

// ---- time ----
BOOL QueryPerformanceCounter(LARGE_INTEGER* count);
BOOL QueryPerformanceFrequency(LARGE_INTEGER* frequency);
ULONGLONG GetTickCount64();
DWORD GetTickCount();
void GetSystemTimeAsFileTime(LPFILETIME time);
void GetSystemTimePreciseAsFileTime(LPFILETIME time);
void GetLocalTime(LPSYSTEMTIME time);
void GetSystemTime(LPSYSTEMTIME time);
UINT timeBeginPeriod(UINT period);
UINT timeEndPeriod(UINT period);

// ---- files (win32_files.cpp) ----
// Paths are UTF-8 on the console. The W functions also take char paths, because a
// std::filesystem::path's c_str() is char here where it is wchar_t on Windows.
HANDLE CreateFileA(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD flags,
                   HANDLE templ);
HANDLE CreateFileW(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD flags,
                   HANDLE templ);
HANDLE CreateFileW(const char* path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD flags,
                   HANDLE templ);
BOOL ReadFile(HANDLE file, LPVOID buffer, DWORD bytes, LPDWORD read, LPOVERLAPPED overlapped);
BOOL WriteFile(HANDLE file, LPCVOID buffer, DWORD bytes, LPDWORD written, LPOVERLAPPED overlapped);
BOOL SetFilePointerEx(HANDLE file, LARGE_INTEGER distance, PLARGE_INTEGER position, DWORD method);
BOOL GetFileSizeEx(HANDLE file, PLARGE_INTEGER size);
BOOL FlushFileBuffers(HANDLE file);
BOOL SetEndOfFile(HANDLE file);
BOOL DeleteFileA(LPCSTR path);
BOOL DeleteFileW(LPCWSTR path);
DWORD GetFileAttributesA(LPCSTR path);
DWORD GetFileAttributesW(LPCWSTR path);
BOOL GetFileAttributesExA(LPCSTR path, GET_FILEEX_INFO_LEVELS, LPVOID data);
BOOL GetFileAttributesExW(LPCWSTR path, GET_FILEEX_INFO_LEVELS, LPVOID data);
BOOL GetFileAttributesExW(const char* path, GET_FILEEX_INFO_LEVELS, LPVOID data);
BOOL CreateDirectoryA(LPCSTR path, LPSECURITY_ATTRIBUTES);
BOOL CreateDirectoryW(LPCWSTR path, LPSECURITY_ATTRIBUTES);
BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags);
BOOL MoveFileExW(LPCWSTR from, LPCWSTR to, DWORD flags);
BOOL MoveFileExW(const char* from, const char* to, DWORD flags);
DWORD GetFullPathNameA(LPCSTR path, DWORD length, LPSTR buffer, LPSTR* file_part);
DWORD GetPrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR fallback, LPSTR out, DWORD size, LPCSTR file);

// ---- strings ----
// UTF-8 and wide strings. wchar_t is 32 bits on the console, so wide strings are UTF-32 here.
int MultiByteToWideChar(UINT code_page, DWORD flags, LPCSTR in, int in_length, LPWSTR out, int out_length);
int WideCharToMultiByte(UINT code_page, DWORD flags, LPCWSTR in, int in_length, LPSTR out, int out_length,
                        LPCSTR default_char, BOOL* used_default);
inline unsigned long long _strtoui64(const char* s, char** end, int base) { return strtoull(s, end, base); }

// ---- modules, processes, environment, registry ----
// No dynamic libraries on the console: LoadLibrary and GetModuleHandle of a DLL find nothing, so
// every optional feature that probes for one switches itself off as it does on a PC without it.
HMODULE LoadLibraryA(LPCSTR name);
HMODULE LoadLibraryW(LPCWSTR name);
HMODULE GetModuleHandleA(LPCSTR name);
HMODULE GetModuleHandleW(LPCWSTR name);
FARPROC GetProcAddress(HMODULE module, LPCSTR name);
BOOL FreeLibrary(HMODULE module);
DWORD GetModuleFileNameA(HMODULE module, LPSTR out, DWORD size);
HANDLE OpenThread(DWORD access, BOOL inherit, DWORD id);
HANDLE OpenProcess(DWORD access, BOOL inherit, DWORD id);
BOOL GetThreadIdealProcessorEx(HANDLE thread, PPROCESSOR_NUMBER ideal);
DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD size);
LSTATUS RegGetValueA(HKEY key, LPCSTR subkey, LPCSTR value, DWORD flags, LPDWORD type, PVOID data, LPDWORD size);
LANGID GetUserDefaultUILanguage();
void OutputDebugStringA(LPCSTR text);

// ---- virtual memory and sections (win32_memory.cpp) ----
// Reservations are the console's virtual ranges; committed pages are direct memory, allocated in 64 KiB
// units and mapped over the reservation; a section's pages are direct memory that every view of it maps.
// Pages are 16 KiB on the console: a protection change covers the whole 16 KiB page that holds the range.
LPVOID VirtualAlloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect);
BOOL VirtualFree(LPVOID address, SIZE_T size, DWORD type);
BOOL VirtualProtect(LPVOID address, SIZE_T size, DWORD protect, PDWORD old_protect);
SIZE_T VirtualQuery(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
HANDLE CreateFileMappingW(HANDLE file, LPSECURITY_ATTRIBUTES, DWORD protect, DWORD size_high, DWORD size_low, LPCWSTR name);
HANDLE CreateFileMappingA(HANDLE file, LPSECURITY_ATTRIBUTES, DWORD protect, DWORD size_high, DWORD size_low, LPCSTR name);
LPVOID MapViewOfFileEx(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address);
LPVOID MapViewOfFile(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size);
BOOL UnmapViewOfFile(LPCVOID address);
// Write watch is not available: GetWriteWatch fails, and callers track writes by page protection.
UINT GetWriteWatch(DWORD flags, PVOID base, SIZE_T size, PVOID* addresses, ULONG_PTR* count, LPDWORD granularity);
UINT ResetWriteWatch(LPVOID base, SIZE_T size);
BOOL IsBadReadPtr(const void* address, UINT_PTR size);
BOOL ReadProcessMemory(HANDLE process, LPCVOID address, LPVOID buffer, SIZE_T size, SIZE_T* read);
BOOL FlushInstructionCache(HANDLE process, LPCVOID address, SIZE_T size);

// ---- exceptions (win32_exceptions.cpp) ----
// Faults (SIGSEGV, SIGBUS, SIGILL, SIGFPE) reach the vectored handlers with a CONTEXT built from the
// signal's machine context (and written back when a handler returns EXCEPTION_CONTINUE_EXECUTION), then
// the innermost __try of the thread, then the unhandled-exception filter; with none of them taking it,
// the signal's default action ends the title as before.
PVOID AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler);
ULONG RemoveVectoredExceptionHandler(PVOID handle);
LPTOP_LEVEL_EXCEPTION_FILTER SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter);
[[noreturn]] void RaiseException(DWORD code, DWORD flags, DWORD count, const ULONG_PTR* arguments);
void RtlCaptureContext(PCONTEXT context);

// __try / __except: the guarded block runs after a sigsetjmp; a fault no vectored handler takes inside
// it jumps back and the __except block runs. The filter expression is not evaluated (the runtime's are
// all EXCEPTION_EXECUTE_HANDLER). As with setjmp, locals changed in the block and read in the handler
// should be volatile.
#include <csetjmp>
namespace win32 {
struct TryFrame {
    sigjmp_buf jump;
    TryFrame* outer;
    TryFrame();
    ~TryFrame();
};
}  // namespace win32
#ifndef WIN32_COMPAT_NO_TRY   // (host tests: libstdc++ has a __try macro of its own)
#define __try if (::win32::TryFrame win32_try_frame_; sigsetjmp(win32_try_frame_.jump, 1) == 0)
#define __except(filter) else
#endif

// ---- fibers (win32_fibers.cpp) ----
// Fibers switch with a few instructions (the callee-saved registers, MXCSR and the x87 control word);
// their stacks are committed memory from VirtualAlloc.
LPVOID CreateFiber(SIZE_T stack_size, LPFIBER_START_ROUTINE start, LPVOID parameter);
LPVOID ConvertThreadToFiber(LPVOID parameter);
BOOL ConvertFiberToThread();
void SwitchToFiber(LPVOID fiber);
void DeleteFiber(LPVOID fiber);
PVOID GetCurrentFiber();
PVOID GetFiberData();

// ---- unwinding (win32_exceptions.cpp) ----
// Windows unwinds with the image's unwind tables; the console's build keeps frame pointers instead, so
// every function "has an entry" and one unwind step follows the saved frame pointer: Rip = [Rbp+8],
// Rsp = Rbp+16, Rbp = [Rbp]. The walk ends (Rip = 0) at a null or unreadable frame.
PRUNTIME_FUNCTION RtlLookupFunctionEntry(DWORD64 pc, PDWORD64 image_base, PUNWIND_HISTORY_TABLE history);
PEXCEPTION_ROUTINE RtlVirtualUnwind(DWORD type, DWORD64 image_base, DWORD64 pc, PRUNTIME_FUNCTION entry, PCONTEXT context,
                                    PVOID* handler_data, PDWORD64 establisher, PKNONVOLATILE_CONTEXT_POINTERS pointers);

// ---- thread diagnostics: another thread's context cannot be read on the console ----
inline BOOL GetThreadContext(HANDLE, PCONTEXT) {
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
// The calling thread's CPU time, in nanoseconds (Windows counts cycles; the runtime compares them only).
BOOL QueryThreadCycleTime(HANDLE thread, PULONG64 cycles);

// ---- module of an address, handle counts (diagnostics) ----
// Every address of the program belongs to its one module.
BOOL GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* module);
BOOL GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* module);
inline BOOL GetProcessHandleCount(HANDLE, PDWORD count) {
    if (count) *count = 0;
    return TRUE;
}
inline DWORD GetGuiResources(HANDLE, DWORD) { return 0; }

// ---- more of the same: memory status (the title's direct memory), system times, copies, module paths ----
BOOL GlobalMemoryStatusEx(LPMEMORYSTATUSEX status);
BOOL GetSystemTimes(LPFILETIME idle, LPFILETIME kernel, LPFILETIME user);
BOOL CopyFileA(LPCSTR from, LPCSTR to, BOOL fail_if_exists);
DWORD GetModuleFileNameW(HMODULE module, LPWSTR out, DWORD size);

// ---- windows, display, keys, console (win32_user.cpp) ----
// There is no desktop: no window is ever found, the display is the console's (3840x2160 at 60 Hz), no key is
// down, and a message box goes to the log.
BOOL EnumWindows(WNDENUMPROC callback, LPARAM parameter);
DWORD GetWindowThreadProcessId(HWND window, LPDWORD process);
BOOL IsWindowVisible(HWND window);
HWND GetWindow(HWND window, UINT command);
HWND GetForegroundWindow();
HWND GetConsoleWindow();
DWORD GetConsoleProcessList(LPDWORD list, DWORD count);
BOOL ShowWindow(HWND window, int command);
HMONITOR MonitorFromWindow(HWND window, DWORD flags);
HMONITOR MonitorFromPoint(POINT point, DWORD flags);
BOOL GetMonitorInfoW(HMONITOR monitor, LPMONITORINFO info);
BOOL GetMonitorInfoA(HMONITOR monitor, LPMONITORINFO info);
BOOL EnumDisplaySettingsA(LPCSTR device, DWORD mode, DEVMODEA* settings);
int GetSystemMetrics(int index);
BOOL GetClientRect(HWND window, LPRECT rect);
BOOL GetCursorPos(LPPOINT point);
BOOL ScreenToClient(HWND window, LPPOINT point);
SHORT_ GetAsyncKeyState(int key);
HANDLE LoadImageA(HINSTANCE instance, LPCSTR name, UINT type, int cx, int cy, UINT load);
HANDLE LoadImageW(HINSTANCE instance, LPCWSTR name, UINT type, int cx, int cy, UINT load);
LRESULT SendMessageW(HWND window, UINT message, WPARAM w, LPARAM l);
ULONG_PTR SetClassLongPtrW(HWND window, int index, LONG_PTR value);
HGDIOBJ GetStockObject(int object);
HDC GetDC(HWND window);
int ReleaseDC(HWND window, HDC dc);
int FillRect(HDC dc, const RECT* rect, HBRUSH brush);
int MessageBoxA(HWND window, LPCSTR text, LPCSTR caption, UINT type);

// ---- environment and working folder ----
BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value);
BOOL SetEnvironmentVariableW(LPCWSTR name, LPCWSTR value);
LPCH GetEnvironmentStringsA();
BOOL FreeEnvironmentStringsA(LPCH block);
BOOL SetCurrentDirectoryW(LPCWSTR path);
BOOL SetCurrentDirectoryW(const char* path);
BOOL SetCurrentDirectoryA(LPCSTR path);
inline int _putenv_s(const char* name, const char* value) { return SetEnvironmentVariableA(name, value) ? 0 : 22; }
inline int _wputenv_s(const wchar_t* name, const wchar_t* value) { return SetEnvironmentVariableW(name, value) ? 0 : 22; }
