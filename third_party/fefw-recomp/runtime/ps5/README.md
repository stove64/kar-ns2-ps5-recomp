# The runtime on the PS5

PS5 builds of nxrt (the Kirby Air Riders port, `docs/PS5-PORT.md` at the repository root) compile the same
sources as the Windows build. What differs is in this folder:

| | |
|---|---|
| `compat/` | the subset of the Win32 API the runtime uses, implemented on the console's FreeBSD-based kernel. It is on the include path of PS5 builds only, so `#include <windows.h>` (and `psapi.h`, `intrin.h`, `bcrypt.h`, `dbghelp.h`, `tlhelp32.h`) find the files here, and the Windows build does not change. `ps5_prelude.h` is included before every source of a PS5 build. |
| `tests/` | host tests of the memory and fiber code (`tests/run.sh`), against stand-ins for the console's kernel calls |

| file | what |
|---|---|
| `win32_core.cpp` | errors, handles, events, mutexes, waitable timers, slim locks, condition variables, critical sections, threads, processor information, process calls, time |
| `win32_files.cpp` | files (UTF-8 paths; the W functions also take `char` paths, since `std::filesystem::path::c_str()` is `char` here), UTF-8/wide strings (wide is UTF-32 here), INI reads, modules (the program's own is its ELF image; no DLLs), environment |
| `win32_memory.cpp` | `VirtualAlloc`/`Free`/`Protect`/`Query` and sections on direct memory: reservations with `sceKernelReserveVirtualRange`, committed 64 KiB chunks mapped over them, a section's chunks mapped into every view. Protection per 4 KiB page as the runtime sees it, applied per 16 KiB console page (the most restrictive committed page inside it). |
| `win32_exceptions.cpp` | vectored handlers, `__try`/`__except`, the unhandled-exception filter and `RaiseException` on SIGSEGV/SIGBUS/SIGILL/SIGFPE; `CONTEXT` from the signal's machine context; stack walks by frame pointer |
| `win32_fibers.cpp` | fibers, with a register-only switch |
| `win32_user.cpp` | the desktop (no window is ever found; one 3840x2160 display at 60 Hz; no key is down; message boxes go to the log), environment variables, the working folder |
| `ps5_prelude.h` | what libc++ 18 lacks: `std::atomic_ref`; `_wfopen` |

Not available on the console, and failing the way Windows does on error: `SuspendThread` and `GetThreadContext`
(the watchdog and the sampler skip the thread), `GetWriteWatch` (write tracking uses page protection), DLLs, the
registry, the thread snapshot. Thread priorities are recorded, not applied.

Sources that stay Windows-only (stage 2 of `docs/PS5-PORT.md` replaces them): `services/audio*.cpp` (WASAPI,
XAudio2), `media/movie_mf.cpp` (Media Foundation), `services/album.cpp` (WIC).

Source changes for the console, each under `#if defined(NXRT_PS5)`: `services/fs_romfs.cpp` (`long_path`: no
MAX_PATH prefix), `diag/symbols.cpp` (no PE header to read).
