# n2den's NVN-HLE for the PS5

Kirby's PC build draws with n2den's NVN-HLE: the game's NVN calls are recorded and replayed on Vulkan by
n2den_nvnhle, a static library (its source, GPL-3.0-or-later, is attached to each kar-ns2-recomp release as
`n2den-nvnhle-src-*.zip`). This folder builds that library for the console, against RADV, and for a Linux PC, where its
own smoke test runs before anything goes to the console. docs/PS5-PORT.md, stage 3.

| File | What it is |
| --- | --- |
| `fetch-n2den.sh` | the source zip of release v0.1.5 (n2den 0.5.2) and the libraries n2den pins (fmt, sirit, SPIRV-Headers, Vulkan-Headers, Vulkan-Utility-Libraries, VMA, xbyak, nlohmann/json, Boost headers), checked against SHA-256 where they are archives; then the patches |
| `patch_n2den.py` | the changes to n2den's source, each an exact replacement that must match once (a newer source stops with the missing text); a second run changes nothing |
| `CMakeLists.txt` | the library outside n2den's own project (n2den keeps its own VMA 3.3.0, renamed n2den_vma* by nvnhle_prefix.h), which configures the whole emulator: its sources as `src/nvnhle/CMakeLists.txt` lists them, Eden's `common` and `shader_recompiler`, the host shaders (glslangValidator), the translation epoch |
| `ps5_display_surface.cpp` | the console's display as the Vulkan surface (`VK_KHR_display`, the 60 Hz mode), adapted from EglantinePS5 |
| `ps5_libc_gaps.cpp` | `if_nametoindex` and `getpwuid`, which no console module exports, answering "none" (the debug server's scoped IPv6 parsing, the home folder lookup) |
| `ps5_n2den_prelude.h` | what libc++ 18 lacks for Eden's code (`std::atomic_ref`) |
| `host_smoke_shim.h` | the host smoke test's `_aligned_malloc` |

## The changes to n2den

1. A window-system type `PS5`: the display plane, no window.
2. `nvnhle/embed.cpp`: on the console `Start` takes no window (the display is the surface); one switch read through
   `GetEnvironmentVariableA` outside a Windows block reads the C environment elsewhere.
3. `vulkan_instance.cpp`, `vulkan_surface.cpp`: `VK_KHR_display` and the display-plane surface on the console; no
   window system at all in the host build (which runs the headless smoke test), so X11's macros (`Success`, `Status`)
   stay out of n2den's names.
4. `common/dynamic_library.cpp`: no dynamic loading on the console. Only "vulkan" opens, and its
   `vkGetInstanceProcAddr` is RADV's `vk_icdGetInstanceProcAddr`, linked into the title.
5. `shader_recompiler/ir_opt/global_memory_to_storage_buffer_pass.cpp`: `#include <atomic>` (MSVC brought it in).
6. `vulkan_common/vulkan_device.cpp`: `EDEN_NVN_DEVICE_BUDGET_MIB` caps the device memory budget the texture cache trims
   against (85% of it): the console's GPU and the game share one pool of direct memory.
7. `common/fs/path_util.cpp`: the data folder the embedder gives is honoured off Windows too (it was ignored: no log,
   settings or pipeline cache on the console).
8. `nvn_pipeline_impl.h`, `nvn_pipeline_cache_disk.cpp`: the cached SPIR-V of pipelines that wait for their first use
   (lazy pipelines) is held zstd-compressed and unpacked when the pipeline is built (358 MB of it in a race).
9. `nvn_pipeline_disk.{h,cpp}`, `nvn_pipeline_vk.cpp`: records read from the pipeline cache file keep their SPIR-V
   compressed as the file stores it; `Detail::ShaderCode` unpacks it (a per-thread cache of the last 16) when a module
   is made. The preload's peak was 1.7 GB of decoded records with a 5,602-shader file.
10. `nvn_pipeline_cache.cpp`: `EDEN_NX2_NVN_NETWORK_AT_CREATE=0` leaves programs taken for upscaling networks to their
   first dispatch too (Kirby's compute programs pass the structural test by the hundred).

Every change carries the comment `kar-ns2-ps5-recomp`.

## Building

`build-kar.sh` does it (its `n2den` step): fetch, configure with the payload SDK's toolchain and `-DN2DEN_PS5=ON`,
build `n2den_nvnhle` and `n2den_nvnhle_host_defaults`; `link-kar.sh` links them and their libraries into the title,
with `libc++experimental.a` (libc++ 18 keeps `std::jthread` there; the sources are compiled with
`-fexperimental-library`). The runtime is configured with `NXRT_PS5_N2DEN_INCLUDE` (n2den's `src/`, for `embed.h`).

On a Linux PC (clang 18, glslangValidator, a Vulkan driver; lavapipe will do):

```bash
bash tools/ps5/n2den/fetch-n2den.sh ~/n2den-deps
# zstd-1.5.7 in the same folder (build-kar.sh's deps step fetches it), or -DN2DEN_ZSTD_LIB=<zstd>/lib
cmake -S tools/ps5/n2den -B ~/n2den-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ -DN2DEN_SRC=$HOME/n2den-deps/n2den-nvnhle-src-0.5.2 -DN2DEN_DEPS=$HOME/n2den-deps
ninja -C ~/n2den-build nvnhle_smoke && ~/n2den-build/nvnhle_smoke
```

Measured 2026-12-13 on lavapipe (LLVM 20.1.2): the replay's clear and copy of 128 KiB and a 64 KiB clear through the
NVN API both read back with 0 wrong words, and the context shut down cleanly.
11. `nvn_pipeline_cache.cpp`: a lookahead prefetch of a compute program first materializes its deferred cache record
   (lazy pipelines), instead of translating the program again from guest code.
12. `shader_recompiler/frontend/ampere/translate.cpp`: the validation passes take their IR pools from a free list and keep
   their memory, instead of ~2 MB of fresh pool chunks per call (26.5 GB of churn in 8 minutes of City Trial).
