# The runtime on the PS5

PS5 builds of nxrt (the Kirby Air Riders port, `docs/PS5-PORT.md` at the repository root) compile the same
sources as the Windows build. What differs is in this folder:

| | |
|---|---|
| `compat/` | the subset of the Win32 API the runtime uses, implemented on the console's FreeBSD-based kernel. It is on the include path of PS5 builds only, so `#include <windows.h>` in the runtime finds `compat/windows.h` there and the system header on Windows; the Windows build does not change. |

`compat/win32_core.cpp`: errors, handles, events, mutexes, waitable timers, slim locks, condition variables,
critical sections, threads, processor information, process calls and time. Still to come: virtual memory and
sections (on direct memory, with the layout `docs/PS5-PORT.md` measured), write watch, exceptions and the
machine context, fibers, files, strings.

Not supported on the console, and failing the way Windows would on error: `SuspendThread` (the watchdog and the
sampler skip the thread), thread priorities (recorded, not applied).
