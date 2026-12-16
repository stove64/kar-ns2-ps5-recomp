# SPDX-License-Identifier: GPL-3.0-or-later
# n2den's NVN-HLE renderer (n2den_nvnhle, the library Kirby's PC build embeds) built outside n2den's own CMake project,
# for the PS5 and for a Linux host (the host build runs the library's smoke test on lavapipe before anything goes to the
# console). n2den's project configures the whole emulator (OpenSSL, FFmpeg, SDL, Qt...); this lists only what the
# renderer compiles: its sources as src/nvnhle/CMakeLists.txt names them, Eden's common and shader_recompiler, and the
# header and small libraries they use. docs/PS5-PORT.md, stage 3.
#
#   cmake -S tools/ps5/n2den -B <build> -G Ninja -DN2DEN_SRC=<n2den-nvnhle-src-0.5.2> -DN2DEN_DEPS=<deps>
#
# <deps> is what fetch-n2den.sh puts there (fmt, sirit, SPIRV-Headers, Vulkan-Headers, Vulkan-Utility-Libraries,
# VulkanMemoryAllocator, xbyak, nlohmann/json, Boost headers as boost-include/).
cmake_minimum_required(VERSION 3.22)
project(n2den_ps5 C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if (NOT N2DEN_SRC OR NOT N2DEN_DEPS)
    message(FATAL_ERROR "set N2DEN_SRC (the unpacked n2den-nvnhle-src) and N2DEN_DEPS (fetch-n2den.sh)")
endif()
set(SRC ${N2DEN_SRC}/src)
set(VC ${SRC}/video_core)
set(N2DEN_SOURCE_DIR ${N2DEN_SRC})   # host_shaders/CMakeLists.txt reads it

# zstd: n2den leaves it to the embedder (src/nvnhle/README.md); the runtime's (zstd-1.5.7 in build-kar.sh's deps), which
# the title links.
set(N2DEN_ZSTD_LIB "${N2DEN_DEPS}/zstd-1.5.7/lib" CACHE PATH "zstd's lib/ folder (zstd.h)")
set(ZSTD_LIB ${N2DEN_ZSTD_LIB})

# Every target: the include roots n2den's sources use, and the platform's switches.
include_directories(${SRC} ${N2DEN_DEPS}/boost-include ${ZSTD_LIB})
add_compile_definitions(BOOST_ASIO_DISABLE_CONCEPTS FMT_HEADER_ONLY=0 _GNU_SOURCE)
if (N2DEN_PS5)
    # The runtime's Win32 compatibility layer is NOT used here: n2den's non-Windows paths are POSIX (Linux, FreeBSD).
    # ps5_n2den_prelude.h fills what the console's libc and libc++ lack for them.
    # -fexperimental-library: libc++ 18 keeps std::jthread and std::stop_token there (the title links libc++experimental.a).
    add_compile_options("SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/ps5_n2den_prelude.h" -mcx16 -march=znver2
                        $<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>)
    add_compile_definitions(N2DEN_PS5=1)   # the compiler is FreeBSD's (__FreeBSD__, __PROSPERO__)
    # The replay thread is what limits the frame rate (run 1797461725: op-draw ~28-31 us per draw, spread over many
    # small calls across n2den's files). ThinLTO optimizes across them; prospero-lld generates the code at link time,
    # with emulated TLS as the compiles have it. -DN2DEN_LTO=OFF (build-kar.sh: KAR_N2DEN_LTO=0) builds without.
    option(N2DEN_LTO "build the renderer with ThinLTO" ON)
    if (N2DEN_LTO)
        add_compile_options(-flto=thin)
    endif()
endif()
if (NOT N2DEN_PS5)
    add_compile_definitions(N2DEN_NO_WINDOW_SYSTEM=1)   # the host build only runs the headless smoke test
endif()
add_compile_options(-Wno-everything -fbracket-depth=1024)

# ---- third-party libraries ------------------------------------------------------------------------------------------
add_library(fmt STATIC ${N2DEN_DEPS}/fmt/src/format.cc ${N2DEN_DEPS}/fmt/src/os.cc)
target_include_directories(fmt PUBLIC ${N2DEN_DEPS}/fmt/include)
add_library(fmt::fmt ALIAS fmt)

file(GLOB SIRIT_SOURCES ${N2DEN_DEPS}/sirit/src/*.cpp ${N2DEN_DEPS}/sirit/src/instructions/*.cpp)
add_library(sirit STATIC ${SIRIT_SOURCES})
target_include_directories(sirit PUBLIC ${N2DEN_DEPS}/sirit/include ${N2DEN_DEPS}/spirv-headers/include
                           PRIVATE ${N2DEN_DEPS}/sirit/src)
add_library(sirit::sirit ALIAS sirit)

add_library(stb STATIC ${N2DEN_SRC}/externals/stb/stb_dxt.cpp)
target_include_directories(stb PUBLIC ${N2DEN_SRC}/externals/stb)
add_library(bc_decoder STATIC ${N2DEN_SRC}/externals/bc_decoder/bc_decoder.cpp)
target_include_directories(bc_decoder PUBLIC ${N2DEN_SRC}/externals/bc_decoder)

# VMA: n2den's own copy, at its pin (3.3.0), beside the runtime's. nvnhle_prefix.h renames every VMA symbol to n2den_vma...
# so the two never meet; 3.4.0 has three functions (vma*Dedicated*) the renames do not cover, so the pin matters.
set(N2DEN_VMA_INCLUDE "${N2DEN_DEPS}/vma-3.3.0/include" CACHE PATH "folder with vk_mem_alloc.h (VMA 3.3.0)")
option(N2DEN_SHARED_VMA "leave out n2den's VMA implementation (only if the program provides n2den_vma*)" OFF)
add_library(vulkan_headers INTERFACE)
target_include_directories(vulkan_headers INTERFACE ${N2DEN_DEPS}/vulkan-headers/include
                           ${N2DEN_DEPS}/vulkan-utility/include ${N2DEN_VMA_INCLUDE})
target_compile_definitions(vulkan_headers INTERFACE VK_NO_PROTOTYPES)
add_library(header_libs INTERFACE)
target_include_directories(header_libs INTERFACE ${N2DEN_DEPS}/json/include ${N2DEN_DEPS}/xbyak)

# ---- Eden's common (the files the renderer links; grown from link errors like n2den's own list) ---------------------
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/scm_rev.cpp [[
#include "common/scm_rev.h"
namespace Common {
const char g_scm_rev[] = "n2den-nvnhle-src-0.5.2";
const char g_scm_branch[] = "";
const char g_scm_desc[] = "n2den-nvnhle-src-0.5.2";
const char g_build_name[] = "";
const char g_build_date[] = "";
const char g_build_fullname[] = "";
const char g_build_version[] = "0.5.2";
const char g_build_id[] = "";
const char g_title_bar_format_idle[] = "";
const char g_title_bar_format_running[] = "";
const char g_shader_cache_version[] = "";
const char g_compiler_id[] = "clang";
const bool g_is_dev_build = false;
const bool g_is_nightly_build = false;
const char g_build_auto_update_website[] = "";
const char g_build_auto_update_api[] = "";
const char g_build_auto_update_api_path[] = "";
const char g_build_auto_update_repo[] = "";
const char g_build_auto_update_stable_api[] = "";
const char g_build_auto_update_stable_api_path[] = "";
const char g_build_auto_update_stable_repo[] = "";
}
]])
set(COMMON_FILES
    address_space.cpp assert.cpp cityhash.cpp device_power_state.cpp dynamic_library.cpp error.cpp
    fs/file.cpp fs/fs.cpp fs/fs_util.cpp fs/path_util.cpp hex_util.cpp nx2_sampler.cpp logging.cpp memory_detect.cpp
    multi_level_page_table.cpp memory_census.cpp page_table.cpp param_package.cpp galaxia_ledger.cpp settings.cpp
    settings_common.cpp settings_input.cpp sparse_large_vector.cpp stb.cpp steady_clock.cpp stream.cpp string_util.cpp
    thread.cpp time_zone.cpp random.cpp uuid.cpp cpu_features.cpp x64/rdtsc.cpp zstd_compression.cpp
    diag_request.cpp frame_stats.cpp hdr.cpp diag_image.cpp frame_capture_list.cpp)
list(TRANSFORM COMMON_FILES PREPEND ${SRC}/common/)
add_library(common STATIC ${COMMON_FILES} ${CMAKE_CURRENT_BINARY_DIR}/scm_rev.cpp)
target_link_libraries(common PUBLIC fmt::fmt stb header_libs)
find_package(Threads)
if (Threads_FOUND)
    target_link_libraries(common PUBLIC Threads::Threads)
endif()

# On the console the title links the runtime's zstd; the host build compiles its own for the smoke test.
if (NOT N2DEN_PS5)
    file(GLOB ZSTD_SOURCES ${ZSTD_LIB}/common/*.c ${ZSTD_LIB}/decompress/*.c ${ZSTD_LIB}/compress/*.c)
    add_library(zstd_host STATIC ${ZSTD_SOURCES})
    target_compile_definitions(zstd_host PRIVATE ZSTD_DISABLE_ASM ZSTD_MULTITHREAD=0)
    target_link_libraries(common PUBLIC zstd_host)
endif()

add_library(gpu_logging STATIC ${VC}/gpu_logging/gpu_logging.cpp ${VC}/gpu_logging/gpu_state_capture.cpp)
target_link_libraries(gpu_logging PUBLIC common vulkan_headers)

# ---- the shader recompiler ------------------------------------------------------------------------------------------
file(GLOB_RECURSE SR_SOURCES ${SRC}/shader_recompiler/*.cpp)
add_library(shader_recompiler STATIC ${SR_SOURCES})
target_link_libraries(shader_recompiler PUBLIC common fmt::fmt sirit::sirit vulkan_headers)

# ---- the host shaders (GLSL compiled to SPIR-V headers at build time) and the translation epoch -----------------------
add_subdirectory(${VC}/host_shaders ${CMAKE_CURRENT_BINARY_DIR}/host_shaders)
set(EPOCH_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/nvn_translation_epoch.cpp)
add_custom_target(nvn_translation_epoch
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${N2DEN_SRC} -DOUTPUT=${EPOCH_SOURCE}
            -P ${N2DEN_SRC}/CMakeModules/GenerateTranslationEpoch.cmake
    BYPRODUCTS ${EPOCH_SOURCE})

# ---- the renderer (src/nvnhle/CMakeLists.txt's list, without Streamline/DLSS and the debug server) --------------------
file(GLOB_RECURSE NVNHLE_NVN_SOURCES ${VC}/nvn/*.cpp ${VC}/renderer_vulkan/nvn/*.cpp)
set(NVNHLE_SUPPORT_SOURCES
    ${VC}/vulkan_common/vulkan_debug_callback.cpp ${VC}/vulkan_common/vulkan_device.cpp
    ${VC}/vulkan_common/vulkan_instance.cpp ${VC}/vulkan_common/vulkan_library.cpp
    ${VC}/vulkan_common/vulkan_memory_allocator.cpp ${VC}/vulkan_common/vulkan_surface.cpp
    ${VC}/vulkan_common/vulkan_wrapper.cpp
    ${VC}/textures/astc.cpp ${VC}/textures/bcn.cpp ${VC}/textures/decode_bc.cpp ${VC}/textures/decoders.cpp
    ${VC}/textures/texture.cpp ${VC}/textures/workers.cpp
    ${VC}/surface.cpp ${VC}/upscaler.cpp ${VC}/shader_log.cpp ${VC}/shader_notify.cpp ${VC}/nvn_draw_probe.cpp
    ${VC}/pathdiff.cpp
    ${VC}/renderer_vulkan/present/filters.cpp ${VC}/renderer_vulkan/present/fsr.cpp
    ${VC}/renderer_vulkan/present/fsr3.cpp ${VC}/renderer_vulkan/present/sgsr.cpp
    ${VC}/renderer_vulkan/present/util.cpp ${VC}/renderer_vulkan/present/window_adapt_pass.cpp
    ${VC}/renderer_vulkan/vk_present_manager.cpp ${VC}/renderer_vulkan/present_overlay.cpp
    ${VC}/renderer_vulkan/vk_scheduler.cpp ${VC}/renderer_vulkan/vk_shader_util.cpp
    ${VC}/renderer_vulkan/vk_raw_coverage.cpp ${VC}/renderer_vulkan/vk_pipeline_library.cpp
    ${VC}/renderer_vulkan/maxwell_to_vk.cpp ${VC}/renderer_vulkan/vk_swapchain.cpp
    ${VC}/renderer_vulkan/vk_command_pool.cpp ${VC}/renderer_vulkan/vk_master_semaphore.cpp
    ${VC}/sync_counters.cpp ${VC}/back_thread_stats.cpp ${VC}/fsr.cpp ${VC}/n2den_debug_control.cpp
    ${VC}/renderer_vulkan/vk_resource_pool.cpp
    ${SRC}/core/frontend/framebuffer_layout.cpp ${SRC}/core/frontend/emu_window.cpp
    ${SRC}/nvnhle/embed.cpp ${SRC}/nvnhle/debug_tools.cpp)
if (NOT N2DEN_SHARED_VMA)
    list(APPEND NVNHLE_SUPPORT_SOURCES ${SRC}/nvnhle/vma_impl.cpp)
endif()
file(GLOB NVNHLE_API_SOURCES ${SRC}/core/hle/nvn/*.cpp)
list(FILTER NVNHLE_API_SOURCES EXCLUDE REGEX "_emu\\.cpp$")
list(APPEND NVNHLE_API_SOURCES ${SRC}/core/arm/symbols.cpp)

add_library(n2den_nvnhle STATIC ${NVNHLE_API_SOURCES} ${NVNHLE_NVN_SOURCES} ${NVNHLE_SUPPORT_SOURCES} ${EPOCH_SOURCE}
            ${SRC}/core/debugger/nx2_debug_server.cpp)
set_source_files_properties(${EPOCH_SOURCE} PROPERTIES GENERATED TRUE)
add_dependencies(n2den_nvnhle host_shaders nvn_translation_epoch)
target_include_directories(n2den_nvnhle PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/host_shaders/include
    ${N2DEN_SRC}/externals/fsr4-vk/third_party/fidelityfx-api/upscalers/include
    ${N2DEN_SRC}/externals/fsr4-vk/third_party/fidelityfx-api/api/include)
target_compile_definitions(n2den_nvnhle PUBLIC N2DEN_NVNHLE_LIBRARY)
if (N2DEN_PS5)
    target_sources(n2den_nvnhle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ps5_display_surface.cpp
                   ${CMAKE_CURRENT_SOURCE_DIR}/ps5_libc_gaps.cpp)
endif()
target_compile_options(n2den_nvnhle PRIVATE "SHELL:-include ${SRC}/nvnhle/nvnhle_prefix.h")
target_link_libraries(n2den_nvnhle PUBLIC common shader_recompiler stb bc_decoder gpu_logging vulkan_headers header_libs)

add_library(n2den_nvnhle_host_defaults STATIC ${SRC}/nvnhle/host_defaults.cpp)
target_link_libraries(n2den_nvnhle_host_defaults PUBLIC n2den_nvnhle)

# The library's own end-to-end test (headless device, a clear and a copy through the NVN layer), on the host only.
if (NOT N2DEN_PS5)
    add_executable(nvnhle_smoke ${SRC}/nvnhle/smoke/smoke.cpp)
    target_compile_options(nvnhle_smoke PRIVATE "SHELL:-include ${SRC}/nvnhle/nvnhle_prefix.h"
                           "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/host_smoke_shim.h")
    target_link_libraries(nvnhle_smoke PRIVATE n2den_nvnhle n2den_nvnhle_host_defaults ${CMAKE_DL_LIBS})
endif()
