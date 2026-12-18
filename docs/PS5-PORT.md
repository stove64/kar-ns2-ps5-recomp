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

1. **Memory and threads.** The runtime's Win32 calls get a PS5 implementation
   (`third_party/fefw-recomp/runtime/ps5/`, see its README): reservations with `sceKernelReserveVirtualRange`, the
   heap and its alias views from direct memory, write watch from page protection, pthreads, fibers, structured
   exceptions on signals, the console's clocks. **Done (2026-12-13):** 87 of the 94 non-graphics runtime sources
   compile for the PS5; the memory and fiber code pass host tests (`runtime/ps5/tests/run.sh`). The 7 left are the
   Windows audio (WASAPI, XAudio2), movie (Media Foundation) and album (WIC) backends, replaced in stage 2.
2. **The PS5 build of the game.** In Docker on the operator's PC (`tools/ps5/`), reading the operator's own
   release install read-only (its `build/lift` holds the lifted C++, 1.6 GB, about 1,850 translation units, and its
   `third_party/nxrecomp/recomp/include` the headers they were lifted against):
   - compile the lift with the PS5 toolchain and the release flags (`tools/setup/xc2_setup.py`, `ZIG_FLAGS`, plus
     `-mcx16 -march=znver2`);
   - the runtime (`nxrt`, the graphics shell `nxrt_gfx`) as PS5 static libraries, with `runtime/ps5/compat` on the
     include path and `ps5_prelude.h` forced in;
   - link the lift, `xc2/src/xc2_stub.cpp` (`-DKAR_MODULES`), `xc2/src/xc2_boot.cpp` and the runtime into a title
     made from PS5_VulkanTemplate, linked with RADV through PS5_Vulkan's link recipe.
   Goal of stage 1: the game runs on the console with `--gfx headless` (the runtime's own NVN back end rendering
   off-screen), logging to the PC, until its first graphics problem. That proves the lifted code, the memory layout,
   threads, fibers and the services on the console.
   **Done (2026-12-13).** The game boots on the console (title PPSA97292, firmware 13.60): the six modules load and
   link (281,965 lifted functions), the guest's rtld runs, the services answer, the opening film decodes on dav1d and
   the game settles at a steady 60.0 fps (1% low 58.9) in its front end, 5 minutes without a fault. On the way:
   RADV's device loader (no Streamline), `getcwd`/`realpath` from the compat layer, `/` in built paths, the most
   permissive access on mixed 16 KiB pages, thread stacks from direct memory, `lstat` refused to titles (`stat`
   used), and `/app0` as the folder beside the executable (fonts). Nothing is drawn: Kirby's shaders are translated
   by n2den, so the runtime back end links no programs; that is stage 3's.
3. **Graphics, input, audio.** In progress. NVN-HLE (n2den's, the renderer Kirby uses; its source is attached to each release
   as `n2den-nvnhle-src-*.zip`) built for the PS5 against RADV; a PS5 `platform` layer (the display plane instead of
   an SDL window, the PS5 pad); audio output on `sceAudioOut`; movies on dav1d. Goal: the title screen.
   **Built, not yet run on the console (2026-12-13):** `tools/ps5/n2den` builds n2den 0.5.2's NVN-HLE outside n2den's
   own project, from the release's source zip with five patches (README there). On Linux it passes its own smoke test
   on lavapipe (replay clear and copy, NVN API clear: 0 wrong words); for the PS5 all 504 steps compile, and the only
   symbols it needs from outside are zstd (the runtime's), RADV's `vk_icdGetInstanceProcAddr` and `__dso_handle`. The
   title starts n2den on the display plane at 3840x2160 (`launch.env` `NXRT_NVN_BACKEND=n2den`; the platform layer's
   "window" is the TV), reads the DualSense through `scePad` as gamepad 1 (`ps5/src/platform_ps5.cpp`) and plays
   through `sceAudioOut` (`ps5/src/audio_ps5.cpp`).
4. **Speed and stability.**

Changes under `third_party/fefw-recomp/` are listed in its `MODIFICATIONS.md` (GPL-3.0).

## Working notes

- The PS5 payload SDK (Mihawk's fork, the pin in PS5_VulkanTemplate's `ps5/tools/setup-sdk.sh`) is enough to
  compile-check the runtime without the rest of the stack: `prospero-clang++ -std=c++20 -fsyntax-only -mcx16
  -I runtime/ps5/compat -include runtime/ps5/compat/ps5_prelude.h -I runtime/include -I runtime/src -I recomp/include
  -DNXRT_PS5=1 <file>`.
- The movie decoders the PC build takes from vcpkg are built for the console: libvpx 1.16.0 (Kirby's films are VP9;
  build-kar.sh runs its configure with the x86-64 assembly when the image has nasm), libvorbis 1.3.7 and libogg 1.3.6
  (compiled by runtime/ps5/CMakeLists.txt, `NXRT_PS5_MOVIE_CODECS`). On n2den's path the watchdog's frame count stays at
  0 by design; `nvn.n2den: frames:` lines give n2den's own count every 10 s.
- The guest's alias window (0x4000000000, 128 GiB) is held against the console's own allocations
  (`compat/win32_memory.cpp` holds): Windows never hands out memory that high, the console's kernel does, and the
  platform's heap put a 64 MiB block in it during n2den's first run (MapPhysicalMemory refused, the game stopped). A
  hold reads as free to VirtualQuery and gives way to a fixed-address reservation or view inside it.
- Host thread stacks come from direct memory (`compat/win32_core.cpp` CreateThread, 16 KiB guard page, freed by the
  next CreateThread once the thread has ended): the console's pthread stacks are charged to flexible memory, and the
  runtime's 64 MiB per guest thread ran it out at the 8th thread. `launch.env` sets 16 MiB
  (`NXRT_THREADS_HOST_STACK_MB`).
- A 16 KiB console page that holds 4 KiB pages of different protection gets the most permissive of them
  (`compat/win32_memory.cpp` `apply`): Kirby's `sdk` module has its data start at +0xda9000, inside the page its
  read-only data ends in, and the strictest access faulted the guest's dynamic linker on its first write.
- The console's libc `getcwd` and `realpath` fault in a title (their kernel half is in `libkernel_sys`, which a title
  does not load). `compat/ps5_cwd.cpp` defines both over a working folder it keeps itself (`/app0`, changed only by
  `SetCurrentDirectoryA`); libc++ is static, so `std::filesystem` uses them too.
- `GetModuleHandle(nullptr)` returns the ELF image start (`__ehdr_start`): `core/dispatch.cpp` keeps host function
  addresses as 32-bit offsets from it, so the executable must stay under 4 GiB from its start.
- The console's pages are 16 KiB: a protection change covers the whole 16 KiB page that holds it. The write tracker
  (`mem/write_watch.cpp`) protects 4 KiB pages; on the console four of them share one fault, which it must expect
  before NVN memory pools are tracked (stage 2).
- The console's GPU reaches memory through the CPU's own addresses (RADV imports host memory by giving the pages GPU
  access, and every mapping `compat/win32_memory.cpp` makes has GPU read and write). A draw still on the GPU when the
  guest unmaps a pool therefore writes into whatever the guest maps at that address next; on Windows the import pins
  the old pages instead. Run 1797286131 (2026-12-14) died 105 s in, going back to the title screen: Kirby's allocator
  (sdk `f_750014e860`) followed a free-list link at guest 0x4000001500 that held `ff000000ff000000` (opaque black
  pixels) and the host load took a protection fault. The PC build does not do this. UnmapPhysicalMemory now waits for
  n2den's queue to go idle first (`svc_set_gpu_idle_hook`, `NXRT_PS5_UNMAP_GPU_IDLE`), and the console's log lists the
  Map/UnmapPhysicalMemory calls. Run 1797288336 crashed the same way at 65 s (the link held ffdfe4eaffdfe5ea) after
  4,572 waits that took 17.7 s in all, so the wait is off by default (`NXRT_PS5_UNMAP_GPU_IDLE=1`). The guest's
  mimalloc reported "cannot decommit OS memory (error 7)" just before: the list was already broken. The node lies in
  the alias window's first granule, whose first page the game maps at 3.2 s (`MapPhysicalMemory #1: 4000000000+1000`).
  `compat/ps5_watch.cpp` (`NXRT_PS5_WATCH`, on at 0x4000001500) logs every change of those 16 bytes and every CPU
  instruction that writes their 16 KiB page; a change with no CPU write behind it points at the GPU.
- Crash reports on the console add the trap number (9: protection fault, where FreeBSD reports the instruction's own
  address as the faulting one), the error code and the host registers; `symbolize.sh --disasm` prints the
  instructions around the faulting one.
- Run 1797289858 (2026-12-14, write watch on): no corruption of the list node in 78 s, but MapPhysicalMemory found no
  direct memory left at 66 s and 78 s (`committing ... failed, error 1455`), with the runtime's own share at 5.8 GB:
  the renderer held the other ~6 GB. The game composed at native 3840x2160 with its scene up to 3072x1728 (the
  console reports a 4K monitor). `launch.env` now asks for 1080p: `NXRT_AM_RESOLUTION=1920x1080` (the game's output,
  its scene up to 1536x864) and `NXRT_PS5_OUTPUT=1080` (n2den's size and the TV's 1080p 60 Hz mode when the driver
  lists one; every mode is printed to stderr). memguard logs the console's direct memory every 10 s.
- Run 1797290579 (1080p): menus without a crash, 18-58 fps; a free ride started and the game aborted at 127 s on its own
  (mimalloc: "unable to allocate memory", then svcBreak). The runtime's share had grown to 7.2 GB and the largest free
  run of direct memory was 0.02-0.3 GB from 80 s on. Now: n2den's budget is capped (`EDEN_NVN_DEVICE_BUDGET_MIB=3072`,
  patch 6), and memguard breaks the runtime's share down every 10 s (guest physical pages, heap, host stacks with their
  measured depth; the CreateThread stacks commit 16 MiB each). n2den's own log is `/app0/user/log/eden_log.txt`.
- Run 1797291453 (budget 3072): choppy menus, a long load, 4-5 fps for 30 s, and the title gone at ~114 s with no
  report, the largest free run at 0.09 GB. The breakdown: guest physical pages 4.65 GB, 73 host stacks 1.17 GB of which
  0.6 MiB was ever used (the deepest 20 KiB), the renderer and the rest ~4.7 GB. `NXRT_THREADS_HOST_STACK_MB` is now 2
  and the budget 4096.
- n2den kept no data on the console: off Windows its path code ignored the folder the runtime gives and fell back to
  `./user` (missing) and then `$XDG_DATA_HOME/eden`, so there was no `eden_log.txt`, no settings and no pipeline cache
  between runs. Patch 7 honours the given folder, and the runtime makes `/app0/user` and its `log`, `config` and
  `cache/shader` before Start.
- Run 1797292324, the first with a working data folder: n2den saw an empty shader store ("first start"), compiled each
  compute program as the game created it (3,148 in 189 s, 200-600 ms each, mostly in RADV's create) and held the game
  at its present from 30 s on until they drained ("holding the game while 558 pipeline builds finish"): the loading
  screen never ended. The hold gives up after 15 minutes. `EDEN_NX2_NVN_FIRST_START_WORKERS=12` (the game is held
  meanwhile); `EDEN_NX2_NVN_FIRST_START_HOLD=0` would skip the hold and play with the compiles in the background.
- Run 1797292819: the first start finished (menu at 114 s, then up to 42 fps; RADV's own cache had brought pipeline
  creation down to ~1 ms, the translation is what is left) and died at 142 s in
  `Shader::Optimization::DeadCodeEliminationPass` on a first-start compute worker, reading an instruction-list link with
  garbage upper bits, with 2 GB free. Not the stack: the SDK's platform layer already wraps pthread_create and gives
  every thread that asks for no size a 2 MiB stack in direct memory (a wrap of mine collided with it and is gone). It
  is also where malloc goes (the platform's heap, wrapped the same way). The run had 12 first-start workers instead of
  n2den's 4; `EDEN_NX2_NVN_FIRST_START_WORKERS` is commented out again until the crash is understood.
- RADV places VkDeviceMemory from 0x40_0000_0000 (PS5_Vulkan docs: a 256 GiB device-memory region, first fit in 2 MiB
  granules), and the platform heap (malloc) sits at 0x20_0000_0000 + 16 GiB, which is why the alias window moved from
  0x20_0000_0000 to 0x40_0000_0000 in the first place: the window now lies at the start of RADV's region. The compat
  layer's map_over unmapped whatever was in a range before mapping guest memory there; if RADV memory was there, its GPU
  writes then landed in guest memory, which matches the pixels in Kirby's allocator list at guest 0x4000001500. map_over
  now refuses (and logs `ps5.memory: refusing to map over ...`) a range the kernel reports as mapped by anyone (host
  test 11). A 128 GiB window that avoids both is not to be had below 0x71_0000_0000; that line in the log would say the
  window has to shrink or move.
- Run 1797294023 (4 workers): free ride for minutes at 45-60 fps, then a race at 17-40 fps; the title gone at ~730 s
  with the console out of direct memory (largest free run 0.09 GB) and n2den rejecting shaders with std::bad_alloc.
  n2den's device heap reported 6.5 GB used of a 6.6 GB budget (RADV's count, which includes imported guest pools) with
  2.9 GB of its own blocks; malloc (the platform heap, direct memory) is part of "the rest" too.
- Run 1797295451 (a race): died at 284 s inside RADV, `radv_ps5_buffer_create` (radv_ps5_bo.c:91) for a query pool,
  writing to 0x43b5bb0000, which was not mapped: RADV's first-fit placement in its region had run into the guest's
  window there. Malloc heap 2.6 GB, guest physical pages 4.6 GB, RADV's own memory ~3.3 GB (n2den's storage cache
  1.2 GB of it), less than 0.1 GB free. The window now starts at **0x2400000000** on the console (right after the
  platform heap; PS5-PORT's probe table had measured it free), and only its part below 0x4000000000 is held, so RADV's
  region is never reserved by the runtime. The write watch is off by default.
- Run 1797296597 (window at 0x2400000000): no driver crash; 11 minutes of menus, free ride and races, smoother, then
  the game's own allocation of 72 MB failed at 686 s (MapPhysicalMemory error 1455, then the guest's svcBreak): out of
  direct memory with guest pages 4.7 GB, malloc 2.4 GB, host stacks 0.23 GB. n2den's storage cache budget defaulted to
  half the device (RADV reports the whole pool): `EDEN_NX2_NVN_STORAGE_BUDGET_MIB=512`.
- Run 1797297516 (storage budget 512): gone at ~200 s in a race, out of direct memory again; the storage cache was still
  1.1 GB, nearly all textures the game holds. The game was told it has 10.5 GiB (TotalMemorySize, the Switch 2 default)
  while the console has 11.4 for everything: `NXRT_MEMORY_APP_MEMORY_MB=6144` now (its pages peaked at 4.7 GB).
- Run 1797298057 (told 6 GiB): the game's pages stayed at 4.7 GB (it does not size itself from the total), out of
  direct memory again at 252 s. Flexible memory: 1 GiB asked, 411 MB of it free all game long, so the request is now
  768 MiB (`title_files.py`, ~256 MB more direct memory). memguard also prints the 64 KiB granules the guest's pages lie
  in, which is what the host backs.

- The biggest share of the malloc heap was ours to choose: launch.env had the PC's `EDEN_NX2_NVN_COMPUTE_AT_CREATE=idle`
  and `EDEN_NX2_NVN_PRECOMPILE=1`, so n2den compiled every compute program the game creates (4,755 from the store before
  the first frame) and kept every pipeline; n2den's own note puts that at ~1 MiB of driver memory each, ~4 GiB for
  Kirby's ~5,300. The malloc heap stood at 1.25 GB 10 s after start. Both are off now: compute pipelines at first
  dispatch.
- Run 1797298893 (compute at first dispatch): a whole race at 16-56 fps (mostly 25-40); malloc heap 2.0 GB (was 2.5),
  storage cache 0.5 GB, 1,703 compute pipelines; gone loading a second race (free run 0.09 GB). The malloc heap was
  already 0.94 GB 10 s in, with 60 pipelines built: `memory: mark ...` lines now log it at memory init, around n2den's
  Start, at its pipeline preload and at frames 1, 600 and 3600.
- Run 1797299893 (memory marks): malloc 16 MB at memory init, 128 MB before n2den's Start, 264 MB after it, 1,040 MB
  once n2den's pipeline preload completed (+776 MB: ~1,500 pipelines of the state list built before the first frame),
  1,664 MB at frame 600, 1,936 MB at frame 3600. The guest's pages fill their 64 KiB granules (4.70 GB in 4.71 GB). On
  disk: n2den's shader store 452 MB, RADV's cache 368 MB. It died at 254 s loading a second race, not out of memory
  (0.37 GB free): n2den's replay hashed a texture's guest bytes (`HashGuestBytes` from `UploadStorage`) at 0x26df200000
  after the guest had unmapped that granule. Run 1797300230 (map 2, then map 1): no crash, but textures missing on the
  second map: 108 `descriptor pool creation failed: VK_ERROR_OUT_OF_...` with the free run at 0.04 GB.
  `EDEN_NX2_NVN_STATE_LIST=0` now.
- Run 1797301127 (state list off): the preload mark still +1,005 MB, so not the list; gone silently at ~200 s in the
  first race with 0.21 GB free. To see what fills the malloc heap: `compat/ps5_new_profile.cpp` replaces the global
  operator new/delete, counts live bytes per call site (a 16-byte header per block) and memguard logs the 25 largest
  sites every 30 s (`new ... MB in ... blocks at eboot.bin+0x...`, for symbolize.sh). C malloc (RADV, Mesa) is the
  heap's total minus operator new's. A diagnostic, to come out again.
- UnmapPhysicalMemory now marks the pages free in the runtime's memory map (which bumps the generation n2den's
  QueryMapped cache follows) before the host releases them, not after: the window in which n2den could still find a
  released granule mapped (run 1797299893's HashGuestBytes crash) is narrower. It is not closed: a reader that checked
  earlier can still read late.
- The operator new profiler broke the start (run 1797302131: a protection fault on the main thread at 2.2 s, in host
  code reached from the guest's boot, with "RXNREBIF" in rcx): something hands operator new's blocks to the malloc
  family or the other way round, and the 16-byte header shifted them. It is out again.
  A second version keeps the blocks exactly as malloc returns them: per call site, the live bytes of large blocks
  (64 KiB and more, a side table operator delete consults only for blocks the heap says are that large) and the bytes
  allocated since start; memguard logs both lists every 30 s.
- Run 1797302654 (the profile, symbolized): of the 2.41 GB heap, operator new's large blocks held 678 MB: 358 MB of
  SPIR-V decoded from the pipeline cache file (`vector<u32>::resize` in nvn_pipeline_disk.cpp's record decoder,
  1,491 blocks) held by the lazy pipelines that wait for their first use, 122 MB more `vector<u32>` (an insert of a
  range), 59 + 19 MB of shader IR pools (`ObjectPool<Inst/Block>`), 35 MB of recorder programs, 32 MB of the
  runtime's dispatch table. Churn: 27.8 GB through `ObjectPool<Block>` chunk vectors and 5.2 GB of `vector<u64>`
  appends in 300 s. Patch 8 keeps the deferred SPIR-V zstd-packed (level 1) until the pipeline is built.
- Run 1797305042 (patch 8): n2den's rebuild changed its translation epoch, so its pipeline cache file started over
  ("0 shaders held packed"), and the state list alone built all 3,612 recorded pipelines at boot (22 s). 2,643 graphics
  + 2,422 compute pipelines lived on, RADV's device usage reached 7.7 GB (4.0 GB of it imported guest pools), and the
  console ran out after 7 minutes in the menus (the guest's svcBreak 0xce01 at 448 s). Two 146.5 MB blocks belonged to
  `WriteVkCache`: n2den copies RADV's whole VkPipelineCache twice to write it, and the console writes at ~2 MiB/s.
  Now `EDEN_NX2_NVN_STATE_LIST=0` and `use_vulkan_driver_pipeline_cache=false` (RADV's disk cache keeps the shaders).
- Run 1797305948 (list off, no VkPipelineCache): the previous session had written every list-built pipeline into
  n2den's cache file (5,602 shaders, 2,313 graphics, 2,366 compute records); patch 8 packed them all, but only after
  the preload had decoded the whole file: the malloc heap was at 2.1 GB by the first frame (+1.7 GB in the preload) and
  never shrank (a heap keeps its segments). Out of memory 6 s into a race at 172 s. Patch 9 keeps the file's records
  compressed from the start. The bloated cache files should go: delete `user/cache/shader/**/nvn_pipelines.*.bin` and
  `nvn_state_list.*.bin` (they fill again with what is played).
- Run 1797309152 (patch 9, cache files deleted): the malloc heap 336 MB at the first frame (2,144 MB before), 960 MB at
  frame 600; 3.7 GB free. Died at 46 s in a guest thread's svcExitThread: ExitThread's pthread_exit ran the C++
  thread_local destructors (the platform's `run_destructors`), and `t_keepalive`, a thread_local shared_ptr already
  reset, held the bytes "4 guest-" of another thread's log line: the emulated TLS block had been given back before its
  destructor ran. t_keepalive is now a pointer to a heap box (nothing for the exit to destroy). ExitThread also hands
  the CreateThread stack to the reaper and drops the thread's own reference, which only the trampoline's normal return
  did before: every thread that ended through svcExitThread had kept its 2 MiB stack.
- Run 1797309725 (the TLS fix): menus, a race and more for 281 s, 18-52 fps, 1.1 GB free at the end; died in n2den's
  HashGuestBytes again (UploadStorage, guest 0x273d800000 unmapped), the replay reading a texture the guest had freed.
  A released granule of the guest window is now covered for 1.5 s by one shared 64 KiB scratch block of direct memory
  (CPU and GPU read-write: a late read finds bytes, a late GPU write lands in scratch), then given back to the hold
  (`nxrt_ps5_scratch_cover`/`_uncover`, svc_memory.cpp's quarantine; host test 12). MapPhysicalMemory and alias_alloc
  take a covered granule back at once; a cover a mapping already replaced is never unmapped. It costs no memory.
- Run 1797310714 (warm cache: 2,553 shaders, 957 graphics, 1,187 compute records): as choppy (3-43 fps). 958 pipelines
  were still translated in play, 817 of them "compute at creation": with compute at first dispatch n2den still compiles
  ahead what its structural test takes for an upscaling network, and Kirby's programs pass it by the hundred (~200 s of
  translation on the workers, competing with the game). Patch 10 + `EDEN_NX2_NVN_NETWORK_AT_CREATE=0`. It died at
  238 s on another late read of freed guest memory (0x2740ea09c0): a granule freed more than 1.5 s before, or a page
  dropped from a granule that stayed. The quarantine is 3 s now, and on the console a page dropped from a kept granule
  stays committed (MapPhysicalMemory zeroes it when it comes back). The operator new profile is out again.
- Run 1797311655: no crash in 19 minutes; the cache had been invalidated by the renderer change (its epoch follows the
  n2den build), so 3,066 pipelines were rebuilt in the first ~7 minutes, then a steady 48-52 fps.
- Run 1797313245 (cache loaded: 3,708 shaders, 1,528 graphics, 1,544 compute): still choppy, because 845 compute
  programs were translated again (71 s): the lookahead prefetch never looked at the deferred records. Patch 11.
  Crashed at 261 s picking the second race: the same late read of a freed granule (0x26ed3b00c0, not present), the
  replay more than 3 s behind during the load. Covered granules now stay covered until a map takes them or 30 s pass
  (at most 32,768 at once, oldest released first).
  Note: patch 11 changes the n2den build, so the next run rebuilds its pipeline cache once more.
- Run 1797314497 (cache rebuilt by patch 11): a locked 59-60 fps in menus and races from 70 s to 670 s. City Trial at
  ~670 s: ~2,400 new pipelines (first visit), 15-45 fps, and out of memory at 1,560 s ("cannot commit OS memory", then a
  jump to 0). At the end: guest pages 6.04 GB (4.30 GB in races), malloc heap 1.81 GB (peak 1.95; 1.08 GB in races),
  the replay's VMA blocks 3.06 GB (1.81 GB in races; textures the game holds 1.37 GB, idle cache ~0.5 GB, not over its
  pressure line), 2,689 graphics + 2,353 compute pipelines. Largest free run 0.10 GB. The malloc growth follows the
  translations (the IR pools' churn fragments the heap, run 1797302654), so a second visit with the cache warm should
  grow it less; the operator new profile is back in to see what holds it there.
- Run 1797316742 (City Trial, cache warm: 551 compiles): no crash in 500 s, 25-35 fps throughout (per-frame cost, not
  compiles), but 0.19 GB free at the end and the malloc heap at 1.86 GB (peak 2.03). The profile: large operator new
  blocks only 331 MB live; churn of 26.5 GB through `ObjectPool<IR::Block>` and 1.5 GB through `ObjectPool<IR::Inst>`
  first chunks (fresh 8192-object pools in every RunValidation / CollectUnsupported call), 12.2 GB of `vector<u64>`
  appends, 4.2 GB in `Recorder::Impl::Expand`. Patch 12 reuses the validation pools. Patch 12 changes n2den, so the
  next run rebuilds its pipeline cache again.
- Runs 1797359173 (cache rebuild, 14 min, no crash, 0.11 GB free from 660 s) and 1797360138 (City Trial, cache warm,
  6 min, no crash, 25-40 fps): patch 12 took the IR pools' churn out (the top site is now 6.1 GB of `vector<u64>`
  appends in 6 min), but the malloc heap still reached 1.81 GB with 381 MB in large blocks. The platform heap gives
  back nothing until asked: the SDK fork's commit 55a2de0 (gaps between mappings so empty segments can go,
  `ps5_heap_trim`, `in_use_bytes`) was made for this. memguard now trims every 10 s and logs in use / before / after
  (`PS5_HEAP_TRIM`; an older SDK skips it).
- Run 1797361081: no `malloc heap trim` lines: the template pins the SDK fork at 611893f, before 55a2de0. build-kar.sh
  now installs its own SDK at 55a2de0 (same upstream v0.42 release; the platform layer's 2 MiB heap segments, payload
  direct memory, the heap gaps and trim) into $STACK/kar-payload-sdk. KAR_SDK_REVISION overrides it.
- Run 1797362889 (SDK at 55a2de0): the trim works but finds little to give: 1.40 GB in use of 1.73 GB mapped, so the
  heap is held, not fragmented. Smoother (the user), 17-45 fps in City Trial. Crashed at 343 s: the replay read
  0x27cd4f2f00 (a freed granule, not present) with only 1,764 granules covered, most having expired: a stale reference
  rather than a lag. A vectored handler now covers such a granule with the scratch block when the read faults (reads,
  page faults, guest reservation, nothing mapped there, never waiting on a lock) and lets the read go on.
- Run 1797364658 (race, then City Trial): no frame stats and no GPU profile in the eden log: n2den reads
  EDEN_NX2_FRAME_STATS, its Debug config (EDEN_NX2_NVN_GPU_PROFILE, EDEN_NX2_NVN_STORAGE_BUDGET_MIB, ...) in static
  initializers, before xc2_boot puts launch.env into the environment. kar_main.cpp now sets launch.env's EDEN_ lines
  from a constructor of priority 101 (the SDK's link script runs `.ctors.N` by priority ahead of the rest).
  What the log did show: the guest blocks in SyncWait about once a frame, 15-30 ms (up to 128 ms), for a fence whose
  submission the replay had already made (one more after it), with ~2 submissions still to complete: the game waits
  on the GPU's completion, not the other way round. Race 37-40 fps (60 in run 1797314497), City Trial 22-30.
- Run 1797365854 (same race, then City Trial; stats on): race ~35-40 fps, City Trial ~26-30. GPU busy only 12-17 ms
  per present, 40-55% of wall time: not GPU-bound. Frame stats per 600 presents (City Trial): replay_exec ~19 ms,
  queue_submit ~6 ms (4 submissions a frame, ~1.5 ms each), present_blit ~5 ms, coherency ~1.7 ms per frame: the
  single replay thread is busy ~31 ms a frame, the whole frame. EDEN_NVN_REPLAY_PHASES=1 next, to split replay_exec.
- Run 1797366617 (replay phases, City Trial, per frame): record 13.5 ms (draws 5.4 for 341, dispatches 6.8 for 57;
  image needs-contents decisions 5.5, of which coherency detection 4.9 in 1,527 checks; descriptors 1.6; pool plan 0.8),
  submit 6.2 ms in 8 vkQueueSubmit calls (4 early pieces). GPU busy 10 ms a frame, idle 15.8 ms between command
  buffers. Next: EDEN_NX2_NVN_EARLY_SUBMIT_US=0 and EDEN_NVN_TEX_PREHASH=1 (launch.env only).
- Run 1797367381 (EARLY_SUBMIT_US=0, TEX_PREHASH=1): worse in the numbers (City Trial frames 43-49 ms mean, were
  33-38), though the user found the race and stadium smoother. One submission a frame: vkQueueSubmit 12-17 ms a frame
  in 4 calls (was 6.2 in 8): the PS5 winsys copies every word into its ring, CLFLUSHOPTs it, and a claim can wait for
  the GPU to leave the ring range, so its cost grows faster than the words. The prehash never armed (no CPU write
  tracking). Both out; EARLY_SUBMIT_US=750 to try the other direction. stderr now goes to /app0/user/log/stderr.txt:
  the winsys's "radv/ps5 submissions" line (claim/copy/flush/AGC ms every 10 s) was going to klog.
- Run 1797368702 (EARLY_SUBMIT_US=750, stderr captured): RADV's own split of vkQueueSubmit, per 10 s in City Trial:
  ~4,500 AGC submissions, claim ~10 ms, copy ~15 ms, CPU flush ~9 ms, sceAgcDriverSubmitDcb 1.4-2.6 s (the suspend
  point, on its own thread already, 2-3.7 s). The submit cost is the AGC call, ~0.4 ms each, on the replay thread.
  tools/ps5/radv/patch_radv.py moves the flush and the AGC call to a FIFO thread in the winsys; build-kar.sh patches
  PS5_Vulkan's RADV source tree and rebuilds its release tree into $STACK/kar-radv (KAR_ASYNC_AGC=0: unpatched).
  EARLY_SUBMIT_US back to the default (750 was no better: 37-44 ms City Trial frames).
- Run 1797370152 (AGC thread): the smoothest yet (races 50-59 fps in stretches, City Trial 25-45), no late reads.
  Ended at 664 s loading the stadium: MapPhysicalMemory could not commit (error 1455, 0.17 GB of direct memory left:
  guest 5.4 GB, malloc 1.6, the replay's VMA blocks 2.9 of which 2.3 allocated, storage cache 584 MiB), then the game's
  std::bad_alloc. A commit that fails now trims the malloc heap and waits up to 3 s (50 ms steps) for the renderer to
  let go of the old stage; the storage cache budget goes from 512 to 256 MiB (it is read now: kar_main's early env).
- Run 1797461725 (ThinLTO for n2den): the same 28-31 us per draw as without it, so no gain from the compiler. Run
  1797464072 (with it) ended at 430 s in a page fault: UploadPoolRanges (nvn_resources.cpp) scanning a 9 MB pool for
  zeros read guest 0x284b538000, which was not mapped, and the late-read handler left no line (neither covered nor
  declined). It now tries again for ~20 ms when one of its locks is busy and logs why it declines (reason 1 lock busy,
  2 already covered, 3 cover refused).
- Run 1797465303 (the late-read retry; 796 s, no crash, no "late read" line, so the handler was never needed and the crash
  may only have not recurred): menus 60 fps, City Trial 28-35, ending at 45-55; per draw 28-33 us as before. The largest
  free run of direct memory fell from 3.4 GB to 0.64 GB over the run. Replay phases: StorageNeedsCommands is ~27% of
  recording (n-all 5.3-7.4 ms a frame, 3,000-4,800 calls), DetectGuestChange (n-detect) 4.2-5.0 ms of it, of which real
  hashing 0.4-2.4 ms: the early outs alone cost ~0.8 us a call, the clock read in PollTick. Patch 13 reads the clock again
  only when a present happened or ~0.2 ms went by on the TSC.
- Run 1797482236 (patch 13, ThinLTO off): crashed at 493 s in the stadium match: a renderer thread hashing guest memory
  read 0x288bb91900; the late-read handler ran and declined with reason 2 (the quarantine listed the granule as covered
  while the page faulted: a stale entry). It now covers the granule again whatever the list says, with a guard of 8
  faults in a row on one granule (reason 4). The sound was reported gone in the same run; its startup log is the same as
  the run with sound (port opened, 6 ch mix to stereo, first buffer), so the sink now logs every 10 s: grains out, peak
  sample (0 = silence from the game), errors of sceAudioOutOutput, underruns, drops.

### Run 1797483568: frame pacing (30 fps cap), n2den patch 14

- Stadium match, no crash; the late-read handler recovered 4 reads. Heavy scenes took 22-35 ms a frame (median 32 ms, 95th percentile 55 ms in the stadium), so at 60 they presented in an uneven mix of 60/30/20 fps. Slow frames were the replay thread (264 of 265).
- `[kar] fps_cap` (`NXRT_KAR_FPS_CAP`, 0 = off) lowers the game's own limiter target (hook at main+0xfb2350); `launch.env` sets 30. Menus run at 30 too. (The first try, `[nvn] fps_cap` in nvn_present.cpp, did nothing: the console build paces through n2den, not that file; run 1797484649 showed no cap line and up to 47.7 fps. Reverted.)
- Run 1797484649: GPU busy 12-21 ms of 26-51 ms frames, so lowering the resolution would not help; the replay thread is the limit.
- n2den patch 14: `DetectGuestChange` stores the texture gate's `last_use_tick` only when it changed (n-detect was still ~0.74 us a call, 4.6 ms of a 940-draw frame). A guess at the cause (the store takes the cache line from the pre-hash thread), not measured; compare n-detect in the next run.
- Pipeline waits (2,980 ms over 617 lookups, mostly before 230 s) come from lazy building: play the same route again and compare.

### Draw trace (run 1797490754, frames 121-5161, eden_log cut at 100 MiB)

- Heavy City Trial frames: 700-990 draws, 120+ passes, 120-130 compute dispatches. The scene is rendered at 640x360 (`z:` and `c0:` targets, ~710 draws, ~70 passes of 7-16 draws on one colour target, ~100 in depth-only passes) and upscaled to 1920x1080; only ~43 draws are at 1080p. Lowering the resolution cannot cut draws.
- The 640x360 draws are real meshes (600-12,000 vertices, depth test+write). Top groups: vs d0fdbbaa (~75 a frame with four fragment shaders).
- Depth-only prepass: ~100 draws a frame (depth func GEQUAL, reversed Z). 188 later draws use depth func EQUAL, which may depend on prepass depth; skipping the prepass is untested.
- The temporary `EDEN_NX2_NVN_DRAWLOG` line is removed from launch.env again.

- n2den patch 15 + `EDEN_NX2_NVN_SKIP_ZONLY_WIDTH=640` (launch.env, experiment): depth-only draws into a 640x360 target are skipped in PrepareDraw, before the pipeline and descriptors are built. Expected ~10% of draws. Watch for vanished or flickering objects (188 draws a frame test depth EQUAL). Untested on the console.

- Menu hitch hunt: `EDEN_NX2_FRAME_STATS=/app0/user/log/framestats.csv` writes one CSV row per present (time, frame time, stall causes in us). The windowed stats cannot say which frame hitched when the menu selection changes (windows at 50-80 s: mean 19 ms, p99 37-49 ms, one 670-700 ms frame each, cause not attributed).

- Run 1797491904 (depth prepass skipped): visuals were "too much" per the user, fps still 25-35 in heavy scenes, record 25.5 ms for ~685 draws. Turned off in launch.env; patch 15 stays in the tree, off by default (set EDEN_NX2_NVN_SKIP_ZONLY_WIDTH=640 to try it again).

### Caching work, step 1 (n2den patch 16)

- Per-draw storage checks (StorageNeedsCommands, ~6,000 a stadium frame, ~1 us each, most repeats inside one submission): DetectGuestChange tests "already checked this submission" first, and last_used_seq / last_used_present are stored only when they change. Behaviour is unchanged; expected gain is small (a few %). Compare n-all / n-detect / o-images in the next phase log (run 1797483568, 940 draws: o-images 6.3 ms, n-all 6.1, n-detect 4.6).
- A real memo ("this storage needs nothing this submission") is not safe to add blind: its answer depends on write_gen, force_upload, contents_valid, force_check, scale_state and sync_gen, which are changed at ~85 places. Within one submission DetectGuestChange is already idempotent; what can change the answer is a GPU write into the same pool (pool_gen_seen vs index.write_gen).

### Menu hitches (run 1797493590, framestats.csv, 108 s)

- Two kinds. (1) About every 3-4 s a pair of frames: ~25-60 ms with only 4-6 ms of renderer time (game side), then ~27 ms with replay_exec 13-15 ms and raw_table ~7 ms (the renderer rebuilding its raw memory table). (2) ~700 ms (666-783 ms, near constant) gaps between presents: at the click past the achievements screen, then about every 9.8 s, then every 1.3-1.6 s from 72 s (submenus). In these no renderer cause is above 6 ms and the game submitted no frame; the menu film player runs normally through them.
- hid.cpp now logs every button change (400 lines at most) so stalls can be matched to presses.

### Menu stalls = a menu movie swap (run 1797494466)

- With the button log: every dpad left/right press from 70 s on is followed by a ~650-750 ms gap between presents, starting within ~0.1 s of the press (21 press-downs checked). The periodic ~9.8 s stalls in the idle menu are the same thing at the movie's loop end (588 pictures).
- The menu background is a VP9 960x540 movie (libvpx, 8 threads). Each swap logs "decoder N finalized" then "VP9 decoder N+2 created" 0.745-0.756 s later; nothing is logged by any thread in between, no renderer cause, the film thread keeps running, and kernel occupancy says main is not blocked in address/mutex/cv waits. The ~0.75 s gap is nearly constant, which looks like a fixed wait or sleep in the game or runtime, not decode work (first picture comes 11 ms after the first packet).
- diag stall sampler (`[diag] stall_sample_ms`, watchdog.cpp): after N ms without a frame, logs main's lifted function, lr and the host import it is inside, plus other threads' imports, every 100 ms (12 lines per stall).

- Run 1797495065: the stall sampler printed nothing. diag_frame_tick() is only called from the old nvn_present.cpp, so on the console the watchdog's frame count stays 0 (which is also why its FREEZE line fires once at 10 s on every boot). The sampler is now armed by a controller press (hid.cpp -> diag_arm_stall_sample(1500)) and logs main's fn, lr and host import every change or 250 ms for 1.5 s.

- Run 1797495681: the press-armed sampler worked, but the thread diag calls "main" is the parked process thread: it sits in nn::os::WaitThread (from main+0xe8caa0) through every window, stalls or not. The sampler now watches every thread and logs one that stays in the same host import (or the same lifted function) for 150 ms, with how long it has been there; the parked "main" is skipped.

## Menu freeze on every selection (runs 1797494466 .. 1797496353)

Each press of the menu's d-pad swaps the background movie: the old decoder is finalized, its buffers are unmapped (thousands of
64 KiB granules; each one is a VirtualFree plus a scratch cover on the console, done by the release thread), and the loader thread
(guest-132) then calls `nn::os::AllocateMemoryPages` for the next movie. The stall sampler showed that thread inside that call for
0.5-0.7 s after every press while no frame was presented. MapPhysicalMemory (and alias_alloc) used to wait for the WHOLE release
queue; they now wait only for releases that touch their own range (`release_wait_range`, `g_rel_pending`). A failed commit still
waits for the whole queue once before the 3 s memory wait. MapPhysicalMemory logs `MapPhysicalMemory ... took N ms: lock, waiting
for releases, taking covers back, mapping` for any call of 40 ms or more (60 lines at most), so the next menu run shows whether
this was the stall (waiting for releases large) or something else (another column large).

Run 1797497112 (range-aware release wait): the freeze stayed (0.73-0.83 s per press), so the release queue was not it ("waiting for
releases 0 (0 queued)" in every logged map). MapPhysicalMemory's own mapping time is linear in size, ~2.25 ms/MiB (32 MiB 70 ms, 64 MiB
144 ms, 128 MiB 291 ms), and a movie swap maps ~256 MiB, which is the stall. The compat layer's back_private (allocate direct memory,
map it over the reservation, memset) now logs which of the three steps costs it, for runs of 8 MiB and more after the first 20 s.

Run 1797497655: no `committed` line, because MapPhysicalMemory commits granule by granule (a 64 KiB run each; runs of 8 MiB never
occur) at ~150 us per granule. The compat layer now totals the steps per 1024 runs (allocate direct, map over with its foreign check,
munmap and sceKernelMapDirectMemory, zero), and the slow-map log splits reserving from committing.

2026-12-17: back to City Trial. launch.env: menu stall sampler off, `NXRT_AM_OPERATION_MODE=handheld` on as a one-variable test (the game may pick cheaper
settings in handheld; the pad path may change too). The menu freeze is parked at "per-granule commit costs ~150 us" (see above).

Handheld test (2026-12-17): the picture is zoomed in with handheld mode, also with `NXRT_AM_RESOLUTION=1920x1080` (photo from the user: the main menu cropped at
all edges). The reported display size was not the cause (or not all of it); the game lays out differently in handheld. Dropped; docked stays.

Sampling profiler (2026-12-17): `NXRT_DIAG_PROFILE_US=1000` in launch.env. The replay thread registers itself (patch 17 in patch_n2den.py, a weak call to
`nxrt_diag_profile_register`), a helper thread in watchdog.cpp sends SIGUSR2 to it every period, and the handler stores RIP and two return addresses
from the frame-pointer chain (read only inside the thread's own stack, between rsp and the registering frame). Every 15 s the hottest addresses of the
window are logged as `prof:` (instruction), `profc:` (its caller) and `profd:` (caller's caller). Name them with
`docker compose run --rm --entrypoint bash kar-ps5 /repo/tools/ps5/scripts/symbolize.sh <addresses>` from tools\ps5 (no rebuild in between).

Profiler, first run (1797530640): it works (13.3k samples per 15 s) but logged absolute addresses; symbolize.sh wants offsets from __ehdr_start, so the names
it printed (shader compiler, VP9 decoder) were wrong. It now logs `eboot.bin+0x...` for addresses in the image and `lib 0x...` for the rest. What
survives from that run: in the heavy windows (60-270 s, 18-29 fps) ~74 % of the replay thread's samples are outside the image (system libraries, 0x8_0000_xxxx),
one of them (0x80000038c, 52 %) called from a single site; the busy part is flat (top instruction 1.3 %).

Profiler, second run (1797531503, offsets right): of the replay thread's samples in the stadium windows ~77 % are in `std::condition_variable::wait`
(`0x208220c3`, called through a libkernel wrapper) and ~5 % in `__do_timed_wait`; the rest is flat over PrepareDraw, StorageNeedsCommands, DetectGuestChange,
TrimStorageCache, StreamScheduler::Pump, PipelineCache::GetGraphics, ProcessPresent. The phase timers say the thread is busy in `record` 19-26 ms of every
~35 ms frame, so most of that wait is INSIDE recording: the replay thread blocks on another thread while it records. The profiler now keeps 8 return
addresses and logs the 30 commonest whole stacks per window (`stack: <count> e<offset> ... L<lib address>`), to show which call waits.

Profiler, third run (1797532457): the wait stacks end at ReplayMain's own loop (`cv::wait` called from 0x1fcc7651, the same function the busy stacks bottom out in),
so the 70 % wait is the replay thread idle at the top of its loop, not blocked inside a recording. The phase timer `record` has 11 calls per 10 s, i.e. it spans
the loop and includes that idle time: it was never a busy time, and "the recording thread takes 32 ms a frame" was a misreading. The busy phases (op-draw
~13-19 ms, op-dispatch ~5 ms per frame) and the profile (27-30 % busy) still disagree, so the profiler now also logs `profcpu:` per window: the replay thread's
CPU time (clock_gettime in the signal handler) and the whole process's CPU time, against wall time. The console gives games 6 physical cores (14 logical).

Profiler, fourth run (1797533270): the replay thread's own CPU clock (clock_gettime(CLOCK_THREAD_CPUTIME_ID) in the handler) says 65-80 % of wall time in the stadium
(22-33 fps), matching the phase timers; the whole-process CPU clock returns wall time (1.00 in every window), useless. The 1 kHz sample COUNTS are biased
(signals are delivered at syscall returns, coalesced while the thread is descheduled), so shares from them are rough: busy stacks are flat, hottest
inclusive: texture-change detection (StorageNeedsCommands / DetectGuestChange ~20-25 %), PrepareOutsidePass ~26 %, PrepareDraw/ResolvePipeline/GetGraphics
~15 %, BuildDescriptors, Dispatch. The phase timers (rdtsc, reliable) agree: n-all 5.9 ms, outside-pass 7.3, build-desc 5.6, resolve-pipeline 2.2 of ~25 busy ms a frame.
launch.env: frame stats CSV, profiler, GPU profile and replay phase timers are commented out for a clean-speed run (they cost a few percent themselves).

Shadow-map skip test (run 1797619160, 2026-12-18): EDEN_NX2_NVN_SKIP_SHADOW_SIZE=1024 skipped about 31 draws a frame on average in the city (op-draw calls minus
resolve-pipeline calls in the phase timers; 0 without it), op-draw 16.3 -> 14.7 ms, city average 27.7 -> 30.0 fps (cap 30), median frame 31.0 -> 27.9 ms. Shadows looked fine
to the user. Frames over 100 ms in the city are 1.3% (75); only 7 of them wait on a pipeline compile. Frame stats now also carry mem_map, mem_map_wait (ms in / waiting for
MapPhysicalMemory, summed over threads) and map_kib (patch 19 + nxrt_ps5_map_* in svc_memory.cpp) to see whether those long frames are the mapping cost.

Run 1797621843 (2026-12-18): the frame-stats mem_map columns show the menu freeze is MapPhysicalMemory (about 238 MiB per selection, 0.8-0.9 s, 3.3-3.8 ms/MiB; the game maps 17 GiB
in a run for about 1 GiB resident). The long city frames are not (22% of their excess overlaps >=10 ms of mapping; the worst have almost none). The shadow skip trims about 5-6% of the
draws (35/frame); per-draw cost is 28-29 us in every run, so the fps differences between runs are scene differences. City frames 34-100 ms: replay_exec is 27-38 ms of 40-60, the
renderer thread is busy 55-70% (thread CPU clock 65-80%), guest_syncwait/guest_pace ~0, so the game's own threads may be the limit: [diag] thread_cpu_ms logs per-thread CPU use
(pthread_getcpuclockid, no signals) every period.

### Thread CPU log, second attempt (2026-12-18)
The first run (play-1797624049) logged "total 0%" for every window: reading another thread's CPU clock
(`pthread_getcpuclockid` + `clock_gettime`) gave nothing on the PS5. Now each registered guest thread reads its OWN
`CLOCK_THREAD_CPUTIME_ID` (works from inside a thread) about every 64th import/svc call (`diag_note_cpu()` in
`registry.cpp`, called from `host_import` and `guest_svc`) and stores it in its slot; `thread_cpu_logger` reads those.
The NvnReplay thread (not a guest thread) still uses the cross-thread read, and the first failure now logs its error code.
Caveat: a thread that makes no import/svc calls for a long stretch shows a stale value (its CPU looks lower than it is).
