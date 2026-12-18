#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The PS5 changes to n2den's NVN-HLE source (n2den-nvnhle-src-0.5.2), applied to an unpacked copy.

Every change is an exact replacement that must match once, so a newer n2den source that moved the code stops here with
the file and the text that is missing, instead of building something half changed. Running it twice changes nothing
(each change is recognised by its marker). The changes are listed in tools/ps5/n2den/README.md.

    python3 -I patch_n2den.py <n2den-nvnhle-src-0.5.2>
"""
import sys
from pathlib import Path

MARK = "kar-ns2-ps5-recomp"

SHADERCODE = r"""std::span<const u32> Detail::ShaderCode(const Disk::ShaderRecord& record) {
    // kar-ns2-ps5-recomp: a record read from the pipeline cache file keeps its SPIR-V as the file stores it (zstd) and
    // is unpacked here, into a per-thread cache of the last few records a pipeline build asked for (a build asks for
    // each stage's code more than once and keeps the span until the module is made).
    if (record.spirv.empty() && !record.spirv_packed.empty()) {
        struct Unpacked {
            const Disk::ShaderRecord* record{};
            u64 program_hash{};
            u32 stage{};
            std::vector<u32> code;
        };
        thread_local std::array<Unpacked, 16> unpacked;
        thread_local size_t next = 0;
        for (const Unpacked& u : unpacked) {
            if (u.record == &record && u.program_hash == record.program_hash && u.stage == record.stage &&
                u.code.size() == record.spirv_packed_words) {
                return u.code;
            }
        }
        Unpacked& slot = unpacked[next++ % unpacked.size()];
        slot.record = &record;
        slot.program_hash = record.program_hash;
        slot.stage = record.stage;
        slot.code.resize(record.spirv_packed_words);
        const std::span<u8> output{reinterpret_cast<u8*>(slot.code.data()), slot.code.size() * sizeof(u32)};
        if (Common::Compression::DecompressDataZSTD(record.spirv_packed, output) != output.size()) {
            LOG_ERROR(Render_Vulkan, "[nvn] cached SPIR-V of program {:016x} stage {} did not unpack",
                      record.program_hash, record.stage);
            slot.code.clear();
        }
        return slot.code;
    }"""

HELPERS = r"""
// kar-ns2-ps5-recomp: the SPIR-V of the cached shaders whose pipelines wait for their first use (lazy pipelines) is
// held zstd-compressed and unpacked when the pipeline is built. On the console every word of it is direct memory
// shared with the game: 358 MB of decoded SPIR-V in 1,491 blocks sat in the deferred records in a race.
namespace {
void PackArtifact(StageArtifact& a,
                  std::unordered_map<const Disk::ShaderRecord*, StageArtifact>& done) {
    if (!a.record || a.record->spirv.empty() || a.packed_spirv) {
        return;
    }
    const Disk::ShaderRecord* const original = a.record.get();
    if (const auto it = done.find(original); it != done.end()) {
        a.record = it->second.record;
        a.packed_spirv = it->second.packed_spirv;
        a.packed_words = it->second.packed_words;
        return;
    }
    const std::vector<u32>& words = original->spirv;
    auto packed = std::make_shared<const std::vector<u8>>(Common::Compression::CompressDataZSTD(
        reinterpret_cast<const u8*>(words.data()), words.size() * sizeof(u32), 1));
    auto copy = std::make_shared<Disk::ShaderRecord>();
    *copy = *original;
    std::vector<u32>{}.swap(copy->spirv);
    StageArtifact packed_artifact;
    packed_artifact.record = copy;
    packed_artifact.packed_spirv = packed;
    packed_artifact.packed_words = static_cast<u32>(words.size());
    done.emplace(original, packed_artifact);
    a.record = std::move(copy);
    a.packed_spirv = std::move(packed);
    a.packed_words = packed_artifact.packed_words;
}

void UnpackArtifact(StageArtifact& a) {
    if (!a.packed_spirv) {
        return;
    }
    auto copy = std::make_shared<Disk::ShaderRecord>(*a.record);
    copy->spirv.resize(a.packed_words);
    const std::span<u8> output{reinterpret_cast<u8*>(copy->spirv.data()),
                               size_t{a.packed_words} * sizeof(u32)};
    if (Common::Compression::DecompressDataZSTD(*a.packed_spirv, output) != output.size()) {
        LOG_ERROR(Render_Vulkan, "[nvn] packed SPIR-V of program {:016x} did not unpack",
                  copy->program_hash);
        copy->spirv.clear();
    }
    a.record = std::move(copy);
    a.packed_spirv.reset();
    a.packed_words = 0;
}
} // Anonymous namespace
"""

# (file, old text, new text). New text always contains MARK.
CHANGES = [
    # 1. A window-system type for the console's display plane.
    ("src/core/frontend/emu_window.h",
     "    Android,\n    Xcb,\n};",
     "    Android,\n    Xcb,\n    PS5,  // kar-ns2-ps5-recomp: the console's display plane (VK_KHR_display), no window\n};"),

    # 2. The embedding API: on the console there is no window to pass, the display is the surface.
    ("src/nvnhle/embed.cpp",
     "#ifdef _WIN32\n        window_info.type = Core::Frontend::WindowSystemType::Windows;\n#endif",
     "#ifdef _WIN32\n        window_info.type = Core::Frontend::WindowSystemType::Windows;\n"
     "#elif defined(N2DEN_PS5)  // kar-ns2-ps5-recomp\n        window_info.type = Core::Frontend::WindowSystemType::PS5;\n#endif"),
    ("src/nvnhle/embed.cpp",
     "    if (info.native_window == nullptr || info.width == 0 || info.height == 0) {",
     "#ifdef N2DEN_PS5  // kar-ns2-ps5-recomp: no window on the console (the display plane is the surface)\n"
     "    if (info.width == 0 || info.height == 0) {\n#else\n"
     "    if (info.native_window == nullptr || info.width == 0 || info.height == 0) {\n#endif"),

    # 3. The instance extensions and the surface for the display plane.
    ("src/video_core/vulkan_common/vulkan_instance.cpp",
     "    case Core::Frontend::WindowSystemType::Headless:\n        break;\n#ifdef _WIN32",
     "    case Core::Frontend::WindowSystemType::Headless:\n        break;\n"
     "#ifdef N2DEN_PS5  // kar-ns2-ps5-recomp\n    case Core::Frontend::WindowSystemType::PS5:\n"
     "        extensions.push_back(VK_KHR_DISPLAY_EXTENSION_NAME);\n        break;\n"
     "#elif defined(N2DEN_NO_WINDOW_SYSTEM)  // kar-ns2-ps5-recomp: the host build's headless smoke test\n"
     "#elif defined(_WIN32)"),
    ("src/video_core/vulkan_common/vulkan_surface.cpp",
     "    VkSurfaceKHR unsafe_surface = VkSurfaceKHR{};\n\n#ifdef _WIN32",
     "    VkSurfaceKHR unsafe_surface = VkSurfaceKHR{};\n\n"
     "#ifdef N2DEN_PS5  // kar-ns2-ps5-recomp: ps5_display_surface.cpp\n"
     "    if (window_info.type == Core::Frontend::WindowSystemType::PS5) {\n"
     "        unsafe_surface = CreatePs5DisplaySurface(instance);\n    }\n"
     "#elif defined(N2DEN_NO_WINDOW_SYSTEM)  // kar-ns2-ps5-recomp: the host build's headless smoke test\n"
     "#elif defined(_WIN32)"),
    ("src/video_core/vulkan_common/vulkan_surface.cpp",
     "namespace Vulkan {\n",
     "namespace Vulkan {\n\n#ifdef N2DEN_PS5  // kar-ns2-ps5-recomp\nVkSurfaceKHR CreatePs5DisplaySurface(const vk::Instance& instance);\n#endif\n"),

    # 4. Vulkan without a loader: RADV is linked into the title, its entry point is the instance loader.
    ("src/common/dynamic_library.cpp",
     "#ifdef _WIN32\n#include <windows.h>\n#else\n#include <dlfcn.h>\n#endif",
     "#ifdef _WIN32\n#include <windows.h>\n#elif defined(N2DEN_PS5)  // kar-ns2-ps5-recomp: no dynamic loading on the console\n"
     "#include <cstring>\nextern \"C\" void* vk_icdGetInstanceProcAddr(void* instance, const char* name);\n#else\n#include <dlfcn.h>\n#endif"),
    ("src/common/dynamic_library.cpp",
     "#ifdef _WIN32\n    handle = reinterpret_cast<void*>(LoadLibraryA(filename));\n#else",
     "#ifdef _WIN32\n    handle = reinterpret_cast<void*>(LoadLibraryA(filename));\n"
     "#elif defined(N2DEN_PS5)  // kar-ns2-ps5-recomp: only \"Vulkan\" opens: RADV, linked in\n"
     "    handle = filename && std::strstr(filename, \"vulkan\") ? reinterpret_cast<void*>(1) : nullptr;\n#else"),
    ("src/common/dynamic_library.cpp",
     "#ifdef _WIN32\n    FreeLibrary(reinterpret_cast<HMODULE>(handle));\n#else",
     "#ifdef _WIN32\n    FreeLibrary(reinterpret_cast<HMODULE>(handle));\n#elif defined(N2DEN_PS5)  // kar-ns2-ps5-recomp\n#else"),
    ("src/common/dynamic_library.cpp",
     "    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle), name));\n#else",
     "    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle), name));\n"
     "#elif defined(N2DEN_PS5)  // kar-ns2-ps5-recomp\n"
     "    return std::strcmp(name, \"vkGetInstanceProcAddr\") == 0 ? reinterpret_cast<void*>(&vk_icdGetInstanceProcAddr)\n"
     "                                                              : nullptr;\n#else"),

    # 3b. No desktop window system on the console (it would take the X11/Wayland branch, as FreeBSD), nor in the host
    #     build that only runs the headless smoke test (X11's macros Success and Status break n2den's own names).
    ("src/video_core/vulkan_common/vulkan.h",
     "#elif defined(__HAIKU__)\n#define VK_USE_PLATFORM_XCB_KHR\n#else",
     "#elif defined(__HAIKU__)\n#define VK_USE_PLATFORM_XCB_KHR\n"
     "#elif defined(N2DEN_PS5) || defined(N2DEN_NO_WINDOW_SYSTEM)  // kar-ns2-ps5-recomp: VK_KHR_display only\n#else"),

    # 2b. The embedding API reads one switch through Win32 outside a Windows-only block.
    ("src/nvnhle/embed.cpp",
     "        if (::GetEnvironmentVariableA(\"EDEN_NX2_NVN_FIRST_START_HOLD\", off, sizeof off) > 0 && off[0] == '0') {",
     "#ifdef _WIN32\n"
     "        if (::GetEnvironmentVariableA(\"EDEN_NX2_NVN_FIRST_START_HOLD\", off, sizeof off) > 0 && off[0] == '0') {\n"
     "#else  // kar-ns2-ps5-recomp: the C library's environment is the process's\n"
     "        if (const char* v = std::getenv(\"EDEN_NX2_NVN_FIRST_START_HOLD\"); v != nullptr && v[0] == '0') {\n"
     "#endif"),

    # 5. Portability (any compiler but MSVC, which brings these in through other headers).
    ("src/shader_recompiler/ir_opt/global_memory_to_storage_buffer_pass.cpp",
     "#include <array>\n#include <bit>\n",
     "#include <array>\n#include <atomic>  // kar-ns2-ps5-recomp: std::atomic, not brought in by the others here\n#include <bit>\n"),

    # 6. A cap on the device memory budget the texture cache trims against. On the console the GPU's memory and the game's
    #    are one pool (11.4 GiB of direct memory), and the game itself held 7.2 GB when it ran out (run 1797290579).
    ("src/video_core/vulkan_common/vulkan_device.cpp",
     "        result = (std::min)(result, device_access_memory);\n    }\n    return result;\n}",
     "        result = (std::min)(result, device_access_memory);\n    }\n"
     "    // kar-ns2-ps5-recomp: EDEN_NVN_DEVICE_BUDGET_MIB caps it (the console shares one pool with the game).\n"
     "    if (const char* cap = std::getenv(\"EDEN_NVN_DEVICE_BUDGET_MIB\"); cap != nullptr && *cap != '\\0') {\n"
     "        const u64 bytes = static_cast<u64>(std::strtoull(cap, nullptr, 10)) << 20;\n"
     "        if (bytes != 0) {\n            result = result == 0 ? bytes : (std::min)(result, bytes);\n        }\n    }\n"
     "    return result;\n}"),

    # 7. The data folder the embedder gives (SetAppDirectory) is honoured off Windows too. Without it the console's n2den
    #    looked for ./user, then $XDG_DATA_HOME/eden (no home there): no log, no settings, no pipeline cache kept.
    ("src/common/fs/path_util.cpp",
     "#else\n        eden_path = GetCurrentDir() / PORTABLE_DIR;\n        if (!Exists(eden_path) || !IsDir(eden_path)) {",
     "#else\n        if (eden_path.empty()) {  // kar-ns2-ps5-recomp: a host-given folder wins, as on Windows\n"
     "            eden_path = GetCurrentDir() / PORTABLE_DIR;\n        }\n"
     "        if (!Exists(eden_path) || !IsDir(eden_path)) {"),

    # 8. The deferred (lazy) pipelines' cached SPIR-V is held compressed until the pipeline is built.
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_impl.h",
     "struct StageArtifact {\n    std::shared_ptr<const Disk::ShaderRecord> record;\n    std::shared_ptr<const std::vector<u32>> constants;\n};",
     "struct StageArtifact {\n    std::shared_ptr<const Disk::ShaderRecord> record;\n    std::shared_ptr<const std::vector<u32>> constants;\n"
     "    std::shared_ptr<const std::vector<u8>> packed_spirv; ///< kar-ns2-ps5-recomp: zstd SPIR-V while deferred\n"
     "    u32 packed_words{};\n};"),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_cache_disk.cpp",
     "#include \"video_core/renderer_vulkan/nvn/nvn_pipeline_impl.h\"\n\nnamespace Vulkan::Nvn {\n",
     "#include \"video_core/renderer_vulkan/nvn/nvn_pipeline_impl.h\"\n#include \"common/zstd_compression.h\"\n\n"
     "namespace Vulkan::Nvn {\n" + HELPERS),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_cache_disk.cpp",
     "        if (preload_reporting.exchange(false)) {",
     "        { // kar-ns2-ps5-recomp: what waits for its first use keeps its SPIR-V packed\n"
     "            std::unordered_map<const Disk::ShaderRecord*, StageArtifact> packed;\n"
     "            std::scoped_lock lock{pipeline_mutex};\n"
     "            for (auto& [key, entries] : deferred_compute) {\n"
     "                for (DeferredCompute& entry : entries) {\n                    PackArtifact(entry.artifact, packed);\n                }\n            }\n"
     "            for (auto& [key, entries] : deferred_graphics) {\n"
     "                for (DeferredGraphics& entry : entries) {\n"
     "                    for (StageArtifact& artifact : entry.artifacts) {\n                        PackArtifact(artifact, packed);\n                    }\n"
     "                }\n            }\n"
     "            LOG_INFO(Render_Vulkan, \"[nvn] deferred pipelines: SPIR-V of {} shaders held packed\", packed.size());\n"
     "        }\n"
     "        if (preload_reporting.exchange(false)) {"),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_cache_disk.cpp",
     "    for (DeferredGraphics& entry : entries) {\n        QueueGraphicsBuild(key, std::move(entry.artifacts), entry.record, false);",
     "    for (DeferredGraphics& entry : entries) {\n"
     "        for (StageArtifact& artifact : entry.artifacts) {  // kar-ns2-ps5-recomp\n            UnpackArtifact(artifact);\n        }\n"
     "        QueueGraphicsBuild(key, std::move(entry.artifacts), entry.record, false);"),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_cache_disk.cpp",
     "    for (DeferredCompute& entry : entries) {\n        QueueComputeBuild(key, std::move(entry.artifact), entry.layout, false);",
     "    for (DeferredCompute& entry : entries) {\n        UnpackArtifact(entry.artifact);  // kar-ns2-ps5-recomp\n"
     "        QueueComputeBuild(key, std::move(entry.artifact), entry.layout, false);"),

    # 9. Records read from the pipeline cache file keep their SPIR-V zstd-compressed, as the file has it, and are
    #    unpacked when a module is made (Detail::ShaderCode). The decoded file held 1.7 GB at the preload's peak.
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_disk.h",
     "    std::vector<u32> program_constants;\n    std::vector<u32> spirv;\n",
     "    std::vector<u32> program_constants;\n    std::vector<u32> spirv;\n"
     "    /// kar-ns2-ps5-recomp: from the cache file, the SPIR-V still compressed (zstd) and its word count; `spirv` empty.\n"
     "    std::vector<u8> spirv_packed;\n    u32 spirv_packed_words{};\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_disk.cpp",
     "    out.spirv.resize(spirv_words);\n    const std::span<u8> output{reinterpret_cast<u8*>(out.spirv.data()),\n"
     "                               size_t{spirv_words} * sizeof(u32)};\n"
     "    if (Common::Compression::DecompressDataZSTD(compressed, output) != output.size() ||\n"
     "        out.spirv[0] != SPIRV_MAGIC) {\n        return false;\n    }\n",
     "    // kar-ns2-ps5-recomp: kept compressed; Detail::ShaderCode unpacks it for the module.\n"
     "    out.spirv_packed.assign(compressed.begin(), compressed.end());\n    out.spirv_packed_words = spirv_words;\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_disk.cpp",
     "    w.Words(record.program_constants);\n    const std::vector<u8> compressed = Common::Compression::CompressDataZSTDDefault(\n"
     "        reinterpret_cast<const u8*>(record.spirv.data()), record.spirv.size() * sizeof(u32));\n"
     "    w.U32(static_cast<u32>(record.spirv.size()));\n",
     "    w.Words(record.program_constants);\n"
     "    // kar-ns2-ps5-recomp: a record read from the file is written back as it was read.\n"
     "    const bool packed = record.spirv.empty() && !record.spirv_packed.empty();\n"
     "    const std::vector<u8> compressed = packed ? record.spirv_packed : Common::Compression::CompressDataZSTDDefault(\n"
     "        reinterpret_cast<const u8*>(record.spirv.data()), record.spirv.size() * sizeof(u32));\n"
     "    w.U32(packed ? record.spirv_packed_words : static_cast<u32>(record.spirv.size()));\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_vk.cpp",
     "#include \"video_core/renderer_vulkan/nvn/nvn_texture_pool_layout.h\"\n",
     "#include \"video_core/renderer_vulkan/nvn/nvn_texture_pool_layout.h\"\n"
     "#include \"common/zstd_compression.h\"  // kar-ns2-ps5-recomp: Detail::ShaderCode unpacks cached SPIR-V\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_vk.cpp",
     "std::span<const u32> Detail::ShaderCode(const Disk::ShaderRecord& record) {",
     SHADERCODE),

    # 10. EDEN_NX2_NVN_NETWORK_AT_CREATE=0: with compute at first dispatch, "upscaling network" programs are left to their
    #     first dispatch too. Kirby's compute programs pass n2den's structural network test by the hundred: 817
    #     creation-time compiles (~200 s of translation on 4 workers) in one session, most never dispatched.
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_cache.cpp",
     "    if (network_only && !network) {\n        return; // compiled at its first dispatch (EDEN_NX2_NVN_COMPUTE_AT_CREATE unset or 0)\n    }",
     "    if (network_only && !network) {\n        return; // compiled at its first dispatch (EDEN_NX2_NVN_COMPUTE_AT_CREATE unset or 0)\n    }\n"
     "    // kar-ns2-ps5-recomp: EDEN_NX2_NVN_NETWORK_AT_CREATE=0 leaves networks to their first dispatch as well.\n"
     "    static const bool networks_ahead = [] {\n"
     "        const char* v = std::getenv(\"EDEN_NX2_NVN_NETWORK_AT_CREATE\");\n"
     "        return !(v != nullptr && v[0] == '0');\n    }();\n"
     "    if (network_only && !networks_ahead) {\n        return;\n    }"),

    # 11. A lookahead prefetch (PrefetchCompute) of a program whose pipeline the cache file holds deferred (lazy pipelines)
    #     translated it again from guest code: only GetCompute materialized deferred records. Run 1797313245: 845 such
    #     compiles, 71 s of translation, with the cached SPIR-V sitting unused. The prefetch now materializes the record
    #     first; its build is then pending and the prefetch steps aside.
    ("src/video_core/renderer_vulkan/nvn/nvn_pipeline_cache.cpp",
     "    key.hash = program.hash;\n    std::shared_ptr<PendingKey> claim;\n    bool created = false;",
     "    key.hash = program.hash;\n"
     "    if (lazy_pipelines && workers) { // kar-ns2-ps5-recomp: the cached SPIR-V first (GetCompute does the same)\n"
     "        ComputeKey record_key = key;\n        record_key.try_switch_hash = 0;\n"
     "        MaterializeDeferredCompute(record_key);\n    }\n"
     "    std::shared_ptr<PendingKey> claim;\n    bool created = false;"),

    # 12. Every native-program validation (RunValidation, CollectUnsupported) made fresh ObjectPools with the default 8192-object
    #     first chunks: ~2 MB allocated and freed per call. Run 1797316742: 26.5 GB through the IR::Block pool's first chunk and
    #     1.5 GB through the IR::Inst one in 8 minutes; the console's malloc heap (one dlmalloc, never shrinks) grew to
    #     1.86 GB around the holes. The pools now come from a small free list and keep their memory between calls.
    ("src/shader_recompiler/frontend/ampere/translate.cpp",
     "std::mutex layout_mutex;\n",
     "// kar-ns2-ps5-recomp: validation pools reused between calls (a free list: no thread_local, which the console's\n"
     "// thread exit mishandles).\n"
     "struct ScratchPools {\n"
     "    ObjectPool<IR::Inst> inst_pool{1024};\n"
     "    ObjectPool<IR::Block> block_pool{1};\n"
     "};\n"
     "std::mutex scratch_mutex;\n"
     "std::vector<std::unique_ptr<ScratchPools>> scratch_free;\n"
     "struct ScratchLease {\n"
     "    std::unique_ptr<ScratchPools> pools;\n"
     "    ScratchLease() {\n"
     "        {\n"
     "            std::scoped_lock lock{scratch_mutex};\n"
     "            if (!scratch_free.empty()) {\n"
     "                pools = std::move(scratch_free.back());\n"
     "                scratch_free.pop_back();\n"
     "            }\n"
     "        }\n"
     "        if (!pools) pools = std::make_unique<ScratchPools>();\n"
     "    }\n"
     "    ~ScratchLease() {\n"
     "        pools->block_pool.ReleaseContents();\n"
     "        pools->inst_pool.ReleaseContents();\n"
     "        std::scoped_lock lock{scratch_mutex};\n"
     "        scratch_free.push_back(std::move(pools));\n"
     "    }\n"
     "};\n\n"
     "std::mutex layout_mutex;\n"),
    ("src/shader_recompiler/frontend/ampere/translate.cpp",
     "ProgramInfo& info, const UniformLayout& layout, bool probe) {\n    ObjectPool<IR::Inst> inst_pool;\n    ObjectPool<IR::Block> block_pool;\n",
     "ProgramInfo& info, const UniformLayout& layout, bool probe) {\n    ScratchLease lease; // kar-ns2-ps5-recomp\n"
     "    ObjectPool<IR::Inst>& inst_pool = lease.pools->inst_pool;\n    ObjectPool<IR::Block>& block_pool = lease.pools->block_pool;\n"),
    ("src/shader_recompiler/frontend/ampere/translate.cpp",
     "    ObjectPool<IR::Inst> inst_pool;\n    ObjectPool<IR::Block> block_pool;\n    IR::Block* const scratch = block_pool.Create(inst_pool);\n    ProgramInfo info;",
     "    ScratchLease lease; // kar-ns2-ps5-recomp\n"
     "    ObjectPool<IR::Inst>& inst_pool = lease.pools->inst_pool;\n    ObjectPool<IR::Block>& block_pool = lease.pools->block_pool;\n"
     "    IR::Block* const scratch = block_pool.Create(inst_pool);\n    ProgramInfo info;"),
    # 13: PollTick is called for every storage every draw uses (3,000-4,800 times a frame in City Trial) and read the clock
    # each time; run 1797465303's phase timers put DetectGuestChange's early out at ~0.8 us a call (n-detect 4.3 ms a frame
    # with 0.4 ms of hashing in it), more than any other op on the replay thread. The clock is read again only when the
    # present count moved or the TSC says ~0.2 ms went by (the tick counts presents and 16 ms of idle, so a stale value of
    # that age changes nothing).
    ("src/video_core/renderer_vulkan/nvn/nvn_impl.h",
     "    u64 poll_presents_seen{0};\n",
     "    u64 poll_presents_seen{0};\n    u64 poll_tsc{0}; // kar-ns2-ps5-recomp: TSC of the last clock read in PollTick\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_storage.cpp",
     "u64 Context::Impl::PollTick() {\n    const auto now = std::chrono::steady_clock::now();\n    const u64 presents = stats.presents.load(std::memory_order_relaxed);\n",
     "u64 Context::Impl::PollTick() {\n"
     "    // kar-ns2-ps5-recomp: no clock read (~0.8 us a call on the console, run 1797465303) when the present count is the one of the last read and\n"
     "    // ~0.2 ms or less went by on the TSC (500,000 ticks: 0.15 ms at 3.5 GHz, 0.3 ms at 1.6 GHz).\n"
     "    const u64 tsc = ReplayPhases::Now();\n"
     "    if (poll_tsc != 0 && tsc - poll_tsc < 500'000 &&\n"
     "        stats.presents.load(std::memory_order_relaxed) == poll_presents_seen) {\n"
     "        return poll_tick;\n"
     "    }\n"
     "    poll_tsc = tsc;\n"
     "    const auto now = std::chrono::steady_clock::now();\n    const u64 presents = stats.presents.load(std::memory_order_relaxed);\n"),
    # 14: DetectGuestChange stored the check clock into the texture gate's slot (a line the pre-hash thread reads) on every check, the
    # same value most of the time: each store takes the line away from that thread. It stores only a changed value now.
    ("src/video_core/renderer_vulkan/nvn/nvn_storage.cpp",
     "        s.tex_gate.slot->last_use_tick.store(tick, std::memory_order_relaxed);\n",
     "        // kar-ns2-ps5-recomp: a store of the value already there still takes the cache line from the pre-hash thread\n"
     "        if (s.tex_gate.slot->last_use_tick.load(std::memory_order_relaxed) != tick) {\n"
     "            s.tex_gate.slot->last_use_tick.store(tick, std::memory_order_relaxed);\n"
     "        }\n"),
    # 15: EDEN_NX2_NVN_SKIP_ZONLY_WIDTH=<w> skips every depth-only draw into a w x (w*9/16) target before its pipeline and descriptors
    # are built. City Trial renders its scene at 640x360 and about 100 of a stadium frame's ~900 draws are the depth prepass for it
    # (run 1797490754 draw trace); the main pass writes depth too, so only later draws that test depth EQUAL could differ.
    ("src/video_core/renderer_vulkan/nvn/nvn_draw.cpp",
     "    if (mode == 14) {\n        ++counters.draws_skipped;\n        host->HostUnsupported(\"Draw\", \"tessellation patches are not supported\");\n        return false;\n    }\n",
     "    if (mode == 14) {\n        ++counters.draws_skipped;\n        host->HostUnsupported(\"Draw\", \"tessellation patches are not supported\");\n        return false;\n    }\n"
     "    // kar-ns2-ps5-recomp: skip the depth prepass of the low-resolution scene (EDEN_NX2_NVN_SKIP_ZONLY_WIDTH, 0 = off)\n"
     "    {\n"
     "        static const u32 zonly_width = [] {\n"
     "            const char* const v = std::getenv(\"EDEN_NX2_NVN_SKIP_ZONLY_WIDTH\");\n"
     "            return v != nullptr ? static_cast<u32>(std::strtoul(v, nullptr, 10)) : 0u;\n"
     "        }();\n"
     "        if (zonly_width != 0 && depth_target.texture && depth_target.texture->storage) {\n"
     "            const VkExtent3D& e = depth_target.texture->storage->extent;\n"
     "            bool any_color = false;\n"
     "            for (u32 slot = 0; slot < color_target_count; ++slot) {\n"
     "                any_color = any_color || color_targets[slot].texture != nullptr;\n"
     "            }\n"
     "            if (!any_color && e.width == zonly_width && e.height * 16 == e.width * 9) {\n"
     "                ++counters.draws_skipped;\n"
     "                return false;\n"
     "            }\n"
     "        }\n"
     "    }\n"),
    # 16: the per-draw storage checks (6,000+ a stadium frame, ~1 us each, most of them repeats within one submission) write to the
    # Storage on every call and test its flags before the "already checked this submission" test. Step 1 of the caching work: the
    # repeat test goes first, and last_used_seq / last_used_present are stored only when they changed (same values, fewer dirty lines).
    ("src/video_core/renderer_vulkan/nvn/nvn_storage.cpp",
     "    if (s.sparse || s.force_upload || s.samples != VK_SAMPLE_COUNT_1_BIT ||\n        s.origin == StorageOrigin::None || s.checked_seq == seq) {\n        return;\n    }\n    s.checked_seq = seq;\n",
     "    if (s.checked_seq == seq) { // kar-ns2-ps5-recomp: the repeat test first\n        return;\n    }\n"
     "    if (s.sparse || s.force_upload || s.samples != VK_SAMPLE_COUNT_1_BIT ||\n        s.origin == StorageOrigin::None) {\n        return;\n    }\n    s.checked_seq = seq;\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_exec.cpp",
     "        storage.last_used_seq = flight.seq;\n        storage.last_used_present = impl.stats.presents.load(std::memory_order_relaxed);\n        return impl.StorageNeedsCommands(storage, will_overwrite, flight.seq);\n",
     "        NoteUsed(storage); // kar-ns2-ps5-recomp\n        return impl.StorageNeedsCommands(storage, will_overwrite, flight.seq);\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_exec.cpp",
     "        storage.last_used_seq = flight.seq;\n        storage.last_used_present = impl.stats.presents.load(std::memory_order_relaxed);\n        return impl.StorageNeedsCommands(storage, false, flight.seq, true);\n",
     "        NoteUsed(storage); // kar-ns2-ps5-recomp\n        return impl.StorageNeedsCommands(storage, false, flight.seq, true);\n"),
    ("src/video_core/renderer_vulkan/nvn/nvn_exec.cpp",
     "    bool HostNeedsCommands(Storage& storage, bool will_overwrite) override {\n",
     "    // kar-ns2-ps5-recomp: the same values as before, stored only when they changed (a store to an unchanged line still takes it)\n"
     "    void NoteUsed(Storage& storage) {\n"
     "        const u64 presents = impl.stats.presents.load(std::memory_order_relaxed);\n"
     "        if (storage.last_used_seq != flight.seq) {\n            storage.last_used_seq = flight.seq;\n        }\n"
     "        if (storage.last_used_present != presents) {\n            storage.last_used_present = presents;\n        }\n    }\n"
     "    bool HostNeedsCommands(Storage& storage, bool will_overwrite) override {\n"),
    # kar-ns2-ps5-recomp: the replay thread tells the runtime's sampling profiler ([diag] profile_us) which thread to sample
    ("src/video_core/renderer_vulkan/nvn/nvn_context.cpp",
     "        Common::SetCurrentThreadName(\"NvnReplay\");\n        ReplayMain();\n",
     "        Common::SetCurrentThreadName(\"NvnReplay\");\n"
     "        {\n            void nxrt_prof_register(const char*) __asm__(\"nxrt_diag_profile_register\") __attribute__((weak));\n"
     "            if (nxrt_prof_register) nxrt_prof_register(\"NvnReplay\");\n        }\n"
     "        ReplayMain();\n"),
    # 18: EDEN_NX2_NVN_SKIP_SHADOW_SIZE=<n> skips every depth-only draw into an n x n target before its pipeline and descriptors are built.
    # City Trial's city draws about 90 of its ~820 draws a frame into a 1024x1024 depth-only shadow map (run 1797490754 draw trace, tg=z:1024x1024),
    # against about 5 in light frames. The shadow pass still happens; only its draws are dropped, so the map may keep old or empty contents.
    ("src/video_core/renderer_vulkan/nvn/nvn_draw.cpp",
     "            if (!any_color && e.width == zonly_width && e.height * 16 == e.width * 9) {\n"
     "                ++counters.draws_skipped;\n                return false;\n            }\n        }\n    }\n",
     "            if (!any_color && e.width == zonly_width && e.height * 16 == e.width * 9) {\n"
     "                ++counters.draws_skipped;\n                return false;\n            }\n        }\n    }\n"
     "    // kar-ns2-ps5-recomp: skip the draws into the square depth-only shadow map (EDEN_NX2_NVN_SKIP_SHADOW_SIZE, 0 = off)\n"
     "    {\n"
     "        static const u32 shadow_size = [] {\n"
     "            const char* const v = std::getenv(\"EDEN_NX2_NVN_SKIP_SHADOW_SIZE\");\n"
     "            return v != nullptr ? static_cast<u32>(std::strtoul(v, nullptr, 10)) : 0u;\n"
     "        }();\n"
     "        if (shadow_size != 0 && depth_target.texture && depth_target.texture->storage) {\n"
     "            const VkExtent3D& e = depth_target.texture->storage->extent;\n"
     "            bool any_color = false;\n"
     "            for (u32 slot = 0; slot < color_target_count; ++slot) {\n"
     "                any_color = any_color || color_targets[slot].texture != nullptr;\n"
     "            }\n"
     "            if (!any_color && e.width == shadow_size && e.height == shadow_size) {\n"
     "                ++counters.draws_skipped;\n"
     "                return false;\n"
     "            }\n"
     "        }\n"
     "    }\n"),
    # 19: frame-stats CSV columns mem_map, mem_map_wait (ms the guests spent mapping memory / waiting behind another map, summed over threads) and
    # map_kib (KiB mapped), read from the runtime's nxrt_ps5_map_* counters at every present. To see whether the >100 ms city frames and the menu
    # freeze are the memory-mapping cost (about 1.6 ms per MiB on the console).
    ("src/common/frame_stats.h",
     "    FsRead,           ///< fs service: IFile/IStorage reads (guest asset loading)\n    Count,\n",
     "    FsRead,           ///< fs service: IFile/IStorage reads (guest asset loading)\n"
     "    MemMap,           ///< kar-ns2-ps5-recomp: guests inside MapPhysicalMemory mapping (the runtime's counter, summed over threads)\n"
     "    MemMapWait,       ///< kar-ns2-ps5-recomp: guests waiting for another MapPhysicalMemory to finish\n    Count,\n"),
    ("src/common/frame_stats.h",
     "\"pipe_translate\", \"pipe_create\",    \"pipe_preload\",  \"fs_read\",\n};\n",
     "\"pipe_translate\", \"pipe_create\",    \"pipe_preload\",  \"fs_read\",\n    \"mem_map\", \"mem_map_wait\",\n};\n"),
    ("src/common/frame_stats.h",
     "    FsReadKiB,    ///< KiB read through IFile/IStorage\n    Count,\n",
     "    FsReadKiB,    ///< KiB read through IFile/IStorage\n    MapKiB,       ///< kar-ns2-ps5-recomp: KiB mapped by MapPhysicalMemory\n    Count,\n"),
    ("src/common/frame_stats.h",
     "\"n_pipe_async\",    \"n_draw_skipped\", \"n_pipe_preload\", \"fs_read_kib\",\n};\n",
     "\"n_pipe_async\",    \"n_draw_skipped\", \"n_pipe_preload\", \"fs_read_kib\", \"map_kib\",\n};\n"),
    ("src/common/frame_stats.cpp",
     "#include \"common/logging.h\"\n\nnamespace Common::FrameStats {\n",
     "#include \"common/logging.h\"\n\n"
     "// kar-ns2-ps5-recomp: the runtime's MapPhysicalMemory counters (weak: absent on other platforms)\n"
     "extern \"C\" u64 nxrt_ps5_map_hold_ns() __attribute__((weak));\n"
     "extern \"C\" u64 nxrt_ps5_map_wait_ns() __attribute__((weak));\n"
     "extern \"C\" u64 nxrt_ps5_map_bytes() __attribute__((weak));\n\n"
     "namespace Common::FrameStats {\n"),
    ("src/common/frame_stats.cpp",
     "    std::scoped_lock lock{state.mutex};\n    std::array<u64, CauseCount> stall{};\n",
     "    std::scoped_lock lock{state.mutex};\n"
     "    {\n"
     "        static u64 last_hold = 0, last_wait = 0, last_bytes = 0;\n"
     "        if (nxrt_ps5_map_hold_ns != nullptr && nxrt_ps5_map_wait_ns != nullptr && nxrt_ps5_map_bytes != nullptr) {\n"
     "            const u64 hold = nxrt_ps5_map_hold_ns(), wait = nxrt_ps5_map_wait_ns(), bytes = nxrt_ps5_map_bytes();\n"
     "            AddStall(Cause::MemMap, hold - last_hold);\n"
     "            AddStall(Cause::MemMapWait, wait - last_wait);\n"
     "            AddCount(Counter::MapKiB, (bytes - last_bytes) / 1024);\n"
     "            last_hold = hold;\n            last_wait = wait;\n            last_bytes = bytes;\n"
     "        }\n"
     "    }\n"
     "    std::array<u64, CauseCount> stall{};\n"),
]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__.strip().splitlines()[-1].strip(), file=sys.stderr)
        return 2
    root = Path(sys.argv[1])
    texts = {}
    for rel, old, new in CHANGES:
        path = root / rel
        text = texts.get(rel)
        if text is None:
            if not path.is_file():
                print(f"patch_n2den.py: {path} is missing", file=sys.stderr)
                return 1
            text = path.read_text(encoding="utf-8")
        if new in text:
            texts[rel] = text
            continue
        if text.count(old) != 1:
            print(f"patch_n2den.py: {rel}: the text to change is found {text.count(old)} times, not once:\n{old}",
                  file=sys.stderr)
            return 1
        texts[rel] = text.replace(old, new)
    for rel, text in texts.items():
        (root / rel).write_text(text, encoding="utf-8")
    print(f"patch_n2den.py: {len(CHANGES)} changes in {len(texts)} files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
