# The PS5 port

Work on the `ps5-port` branch: Kirby Air Riders' recomp, built as a PS5 homebrew title for a jailbroken console
(tested on firmware 13.60), drawing with RADV, Mesa's Vulkan driver for the PS5. The Windows build stays as it is;
the PS5 build is a second platform of the same runtime.

## How it is built

The PS5 build runs in Docker on the operator's PC (`tools/ps5/`, see its README): Arch Linux with the PS5 Vulkan
stack (PS5_VulkanTemplate, PS5_Vulkan, PS5_Mesa, PS5_PayloadSDK) checked out and RADV built in a volume. A title is
made from PS5_VulkanTemplate's foundation, which already starts, reads the pad, draws and ends the way a console
title must. The finished folder is copied to `/data/homebrew/<TITLE_ID>` with ps5upload, and ShadowMountPlus shows
it on the home screen.

The lifted game code is built on the operator's PC from their own dump, as on Windows. Nothing game-derived enters
the repository (AGENTS.md, rule 1).

## What the console gives (measured 2026-12-13, probe title PPSA97291, firmware 13.60)

`tools/ps5/probe/recomp_probe.cpp` checks what the runtime needs. Results on the console:

| need | result |
|---|---|
| the guest layout at its own addresses (`nxrt/memory.h`) | main `0x7100000000`, heap `0x7800000000` (16 GiB), stacks `0x7C00000000` reserve at their addresses with `sceKernelReserveVirtualRange` |
| the alias region | `0x2000000000` is refused; 128 GiB reserve at **`0x2400000000`** (the runtime chooses the alias base at start, so this is a constant change, not a guest change) |
| the heap | 8 GiB of direct memory (type 12, protection 0x33) mapped contiguously at `kHeapBase` in 0.02 s; the title has 11,712 MiB of direct memory |
| aliasing | the same direct memory maps at two addresses (`sceKernelMapDirectMemory`, fixed, no overwrite) and both views agree |
| write watch | SIGSEGV with `si_addr`, `mprotect` from the handler and the write repeats; pages are **16 KiB** |
| threads | 64 pthreads with 1 MiB stacks; 16 hardware threads |
| files | 1.3 GiB/s sequential, ~0.3-0.4 ms per scattered 64 KiB read from the title folder |
| not usable | anonymous `mmap` reservations (refused even at 1 GiB); `shm_open(SHM_ANON)` objects above 256 MiB |
| drawing | RADV draws the template's starter scene |

## Plan

1. **Memory and threads.** `mem/`, `kernel/` (the svc memory calls), `os/`, `core/`, `timestep/` get a PS5
   implementation beside the Windows one: reservations with `sceKernelReserveVirtualRange`, the heap and its alias
   views from direct memory, write watch from page protection at 16 KiB granularity, pthreads for threads, the
   console's clocks. Goal: the runtime starts on the console and runs the game's code to its first NVN call.
2. **Graphics, input, audio.** NVN-HLE on RADV, the display plane instead of a window, the PS5 pad, audio output.
   Goal: the title screen.
3. **Speed and stability.**

Changes under `third_party/fefw-recomp/` are listed in its `MODIFICATIONS.md` (GPL-3.0).
