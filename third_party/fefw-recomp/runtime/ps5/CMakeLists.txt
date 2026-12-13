# SPDX-License-Identifier: GPL-3.0-or-later
# The runtime for the PS5 (README.md beside this file, docs/PS5-PORT.md at the repository root): one static library,
# libnxrt_ps5.a, with the runtime, the graphics shell, the Win32 compatibility layer, the PS5 replacements of the
# Windows-only sources, the third-party libraries they use, and the boot code (xc2/src/xc2_boot.cpp, the DLL half of the
# Windows release split). A title links it with the lifted game code, xc2/src/xc2_stub.cpp and RADV
# (tools/ps5/scripts/build-kar.sh).
#
#   cmake -S runtime/ps5 -B <build> -G Ninja -DCMAKE_TOOLCHAIN_FILE=<sdk>/toolchain/prospero.cmake \
#         -DNXRT_PS5_DEPS=<folder with SDL3, volk, Vulkan-Headers, VMA, imgui, zstd> \
#         [-DNXRT_RECOMP_INCLUDE=<the nxrecomp include folder the game was lifted against>]
cmake_minimum_required(VERSION 3.25)
project(nxrt_ps5 C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

get_filename_component(RUNTIME "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
get_filename_component(FEFW "${RUNTIME}/.." ABSOLUTE)
get_filename_component(REPO "${FEFW}/../.." ABSOLUTE)
set(NXRT_PS5_DEPS "" CACHE PATH "folder holding SDL3-3.4.18, volk, vulkan_headers, vma, imgui, zstd-1.5.7")
set(NXRT_RECOMP_INCLUDE "${FEFW}/recomp/include" CACHE PATH "the nxrecomp include folder the game was lifted against")
if(NOT EXISTS "${NXRT_PS5_DEPS}/volk/volk.h")
    message(FATAL_ERROR "set NXRT_PS5_DEPS to the folder with the third-party sources (tools/ps5/scripts/fetch-deps.sh)")
endif()
set(DEPS "${NXRT_PS5_DEPS}")

# ---- what every source gets -----------------------------------------------------------------------------------------
# compat/ answers the runtime's Windows headers; the prelude fills what libc++ 18 lacks. -mcx16 for the lifter's 128-bit
# atomics, Zen 2 for the console's CPU, frame pointers for crash backtraces (they are frame-pointer walks here).
set(PS5_FLAGS -mcx16 -march=znver2 -mtune=znver2 -fno-omit-frame-pointer -ffunction-sections -fdata-sections)
add_compile_options(${PS5_FLAGS} "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/compat/ps5_prelude.h"
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-deprecated-declarations> -Wno-unused-parameter -Wno-missing-field-initializers)
add_compile_definitions(NXRT_PS5=1 NOMINMAX WIN32_LEAN_AND_MEAN VK_NO_PROTOTYPES
    VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1 IMGUI_IMPL_VULKAN_USE_VOLK
    # ImGui's "open in the shell" forks a process, which a title cannot do (the runtime never opens a link)
    IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS
    NXRT_HAVE_DAV1D=1 XC2_RT_DLL=1 XC2_BUILD_STAMP="ps5")
include_directories(BEFORE "${CMAKE_CURRENT_SOURCE_DIR}/compat")
include_directories(
    "${RUNTIME}/include" "${RUNTIME}/src" "${RUNTIME}/games" "${RUNTIME}/src/gfx" "${RUNTIME}/src/gfx/play"
    "${RUNTIME}/src/gfx/nvn" "${RUNTIME}/src/gfx/nvn/third_party"
    "${NXRT_RECOMP_INCLUDE}" "${FEFW}/tools/tiling/include" "${FEFW}/tools/textures/include"
    "${DEPS}/SDL3-3.4.18/include" "${DEPS}/volk" "${DEPS}/vulkan_headers/include" "${DEPS}/vma/include"
    "${DEPS}/imgui" "${DEPS}/imgui/backends" "${DEPS}/zstd-1.5.7/lib")

# ---- the runtime and the graphics shell, less what stays Windows-only ----------------------------------------------
file(GLOB_RECURSE RUNTIME_SOURCES CONFIGURE_DEPENDS "${RUNTIME}/src/*.cpp")
# Windows backends, replaced by ps5/src/ (README.md): the audio devices and XAudio2, Media Foundation movies, WIC album,
# DLSS and frame generation through Streamline, the Windows HDR query, the SDL3 platform layer. The unit-test GPU
# stand-in is never linked into a program.
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX
    "/src/(services/audio_devices|services/audio_xaudio2|media/movie_mf|services/album|gfx/extras/framegen|gfx/extras/temporal_dlss|gfx/extras/win_display|gfx/platform|gfx/nvn/nvn_gpu_stub)[.]cpp$")
file(GLOB GAME_SOURCES CONFIGURE_DEPENDS "${RUNTIME}/games/xc2ns2/*.cpp")
file(GLOB COMPAT_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/compat/*.cpp")
file(GLOB PS5_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

# ---- third-party sources --------------------------------------------------------------------------------------------
set(THIRD_PARTY_SOURCES
    "${DEPS}/volk/volk.c"
    "${DEPS}/imgui/imgui.cpp" "${DEPS}/imgui/imgui_draw.cpp" "${DEPS}/imgui/imgui_tables.cpp"
    "${DEPS}/imgui/imgui_widgets.cpp" "${DEPS}/imgui/backends/imgui_impl_vulkan.cpp"
    "${FEFW}/tools/tiling/src/tegra_tiling.cpp")
file(GLOB ZSTD_SOURCES "${DEPS}/zstd-1.5.7/lib/common/*.c" "${DEPS}/zstd-1.5.7/lib/compress/*.c"
    "${DEPS}/zstd-1.5.7/lib/decompress/*.c")
set_source_files_properties(${THIRD_PARTY_SOURCES} ${ZSTD_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
# ZSTD_TRACE=0: no weak tracing hooks, which a title would import and the console does not export.
set_source_files_properties(${ZSTD_SOURCES} PROPERTIES COMPILE_DEFINITIONS "ZSTD_DISABLE_ASM;ZSTD_MULTITHREAD=0;ZSTD_TRACE=0")

# ---- the boot code (the DLL half of the release split) --------------------------------------------------------------
set(BOOT_SOURCES "${REPO}/xc2/src/xc2_boot.cpp" "${REPO}/xc2/src/x2_opus301.cpp" "${REPO}/xc2/src/x2_audio301.cpp")
set_source_files_properties(${BOOT_SOURCES} PROPERTIES INCLUDE_DIRECTORIES "${REPO}/xc2/src")

# dav1d (BSD-2-Clause, third_party/dav1d): the AV1 decoder of the game's movies, C only, with a config.h for the console
# (ps5/dav1d/config.h) in place of the Windows one.
set(DAV1D "${RUNTIME}/third_party/dav1d")
file(GLOB DAV1D_SOURCES CONFIGURE_DEPENDS "${DAV1D}/src/*.c")
set(DAV1D_TEMPLATES ${DAV1D_SOURCES})
list(FILTER DAV1D_TEMPLATES INCLUDE REGEX "_tmpl[.]c$")
set_source_files_properties(${DAV1D_SOURCES} PROPERTIES COMPILE_OPTIONS "-w"
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/dav1d;${DAV1D};${DAV1D}/src;${DAV1D}/include/dav1d")
set_source_files_properties(${DAV1D_TEMPLATES} PROPERTIES COMPILE_DEFINITIONS "BITDEPTH=8")
include_directories("${DAV1D}/include")

add_library(nxrt_ps5 STATIC ${RUNTIME_SOURCES} ${GAME_SOURCES} ${COMPAT_SOURCES} ${PS5_SOURCES}
    ${THIRD_PARTY_SOURCES} ${ZSTD_SOURCES} ${DAV1D_SOURCES} ${BOOT_SOURCES})
target_compile_options(nxrt_ps5 PRIVATE -O2 -g1 -w)

# n2den's NVN-HLE (the renderer Kirby uses on PC), built for the console by tools/ps5/n2den: NXRT_PS5_N2DEN_INCLUDE is
# the folder that holds nvnhle/embed.h (n2den's src/). The library itself is linked into the title (link-kar.sh).
set(NXRT_PS5_N2DEN_INCLUDE "" CACHE PATH "folder with nvnhle/embed.h (n2den's src/), empty: no n2den")
if(NXRT_PS5_N2DEN_INCLUDE)
    if(NOT EXISTS "${NXRT_PS5_N2DEN_INCLUDE}/nvnhle/embed.h")
        message(FATAL_ERROR "NXRT_PS5_N2DEN_INCLUDE=${NXRT_PS5_N2DEN_INCLUDE} has no nvnhle/embed.h")
    endif()
    set_property(SOURCE "${RUNTIME}/src/gfx/nvn/nvn_n2den.cpp" "${RUNTIME}/src/gfx/nvn/nvn_debug_tools.cpp"
                 APPEND PROPERTY INCLUDE_DIRECTORIES "${NXRT_PS5_N2DEN_INCLUDE}")
    target_compile_definitions(nxrt_ps5 PRIVATE NXRT_HAVE_N2DEN)
    message(STATUS "nxrt_ps5: n2den NVN-HLE from ${NXRT_PS5_N2DEN_INCLUDE}")
endif()
