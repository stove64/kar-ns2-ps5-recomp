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
