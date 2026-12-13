# The runtime on the PS5

PS5 builds of nxrt (the Kirby Air Riders port, `docs/PS5-PORT.md` at the repository root) compile the same
sources as the Windows build. What differs is in this folder:

| | |
|---|---|
| `compat/` | the subset of the Win32 API the runtime uses, implemented on the console's FreeBSD-based kernel. It is on the include path of PS5 builds only, so `#include <windows.h>` (and `psapi.h`, `intrin.h`, `bcrypt.h`, `dbghelp.h`, `tlhelp32.h`) find the files here, and the Windows build does not change. `ps5_prelude.h` is included before every source of a PS5 build. |
| `CMakeLists.txt` | the PS5 build: one static library, `libnxrt_ps5.a`, with the runtime, the graphics shell, the game module, `compat/`, `src/`, the third-party sources (volk, imgui, zstd, dav1d, the tiling tool) and the boot code `xc2/src/xc2_boot.cpp` |
| `src/` | the PS5 replacements of sources that stay Windows-only: `platform_ps5.cpp` (the platform layer; stage 1: no window, no pad), `sdl_shim.cpp` (the 22 SDL3 functions called outside the platform layer, with SDL's own declarations), `windows_only.cpp` (XAudio2, Media Foundation, Streamline, HDR query and album answered as on a PC without them; `streamline_preinit` returns RADV's `vk_icdGetInstanceProcAddr`) |
| `dav1d/` | dav1d's `config.h` for the console (C only, POSIX) |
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

Sources left out of the PS5 build (`CMakeLists.txt`): `services/audio_devices.cpp`, `services/audio_xaudio2.cpp`,
`media/movie_mf.cpp`, `services/album.cpp`, `gfx/extras/framegen.cpp`, `gfx/extras/temporal_dlss.cpp`,
`gfx/extras/win_display.cpp`, `gfx/platform.cpp`; `src/` answers for them. Linked with stand-ins for the lifted modules
and RADV, the library has no undefined symbol (2026-12-13).

Source changes for the console, each under `#if defined(NXRT_PS5)`: `services/fs_romfs.cpp` (`long_path`: no
MAX_PATH prefix), `diag/symbols.cpp` (no PE header to read). And one for any build without dav1d:
`media/movie_dec.cpp` logs the start of a decoder without naming the missing member.
