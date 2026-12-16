#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build Kirby Air Riders for the PS5 (docs/PS5-PORT.md, stage 1) into /work/out/<KAR_TITLE_ID>, inside the kar-ps5
# container. Every step is skipped when its result is already there and up to date, so a second run takes minutes.
#
#   deps      the third-party sources the runtime uses, at the versions the Windows build pins (runtime/cmake/gfx_deps.cmake)
#   runtime   libnxrt_ps5.a (third_party/fefw-recomp/runtime/ps5)
#   lift      the operator's lifted C++ (<install>/build/lift), compiled for the PS5: about 1,850 files, the long step
#   link      the title's executable, with RADV through PS5_Vulkan's link recipe
#   package   the title folder: eboot.bin, sce_sys, sce_module, launch.env, the ExeFS, the fonts
#
# Needs: /repo (this repository, read-only), /kar (the operator's release install folder, read-only: build/lift,
# third_party/nxrecomp/recomp/include, exefs, fonts), the PS5 Vulkan stack built by `setup` in /work/stack.
# The RomFS is not copied: it is large, and goes to the console once by itself (tools/ps5/README.md).
set -euo pipefail
source /opt/kar-ps5/scripts/config.sh

REPO=${REPO:-/repo}
KAR=${KAR:-/kar}
TITLE_ID=${KAR_TITLE_ID:-PPSA97292}
TITLE_NAME=${KAR_TITLE_NAME:-KAR Recomp}
JOBS=${JOBS:-$(nproc)}; [[ -n $JOBS ]] || JOBS=$(nproc)
BUILD=/work/build/kar
DEPS=/work/deps
APP="$OUT/$TITLE_ID"

[[ -f $REPO/third_party/fefw-recomp/runtime/ps5/CMakeLists.txt ]] || { echo "the repository is not at $REPO" >&2; exit 2; }
[[ -d $KAR/build/lift ]] || { echo "no $KAR/build/lift: set KAR_INSTALL to your release install folder" >&2; exit 2; }
[[ -f $VULKAN_DIR/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a ]] || { echo "run setup first (RADV)" >&2; exit 2; }
mkdir -p "$BUILD" "$DEPS"

# The template pins the SDK fork at 611893f; kar takes 55a2de0, the same upstream release (v0.42) with the platform
# layer's heap fixes: 2 MiB segments with gaps between them, so empty ones go back, and ps5_heap_trim (City Trial's
# renderer compiles left the malloc heap at 1.8 GB mapped). Installed beside the template's, the same way it installs its.
KAR_SDK_REVISION=${KAR_SDK_REVISION:-55a2de04e3364f0a6c8d6c337dc95436cf091ef0}
SDK="$STACK/kar-payload-sdk"
if [[ ! -f $SDK/.ps5-sdk-revision || $(<"$SDK/.ps5-sdk-revision") != "$KAR_SDK_REVISION" ]]; then
    fork="$STACK/PS5_PayloadSDK"
    git -C "$fork" cat-file -e "$KAR_SDK_REVISION^{commit}" 2>/dev/null || git -C "$fork" fetch -q origin
    tree=$(mktemp -d)
    git -C "$fork" archive "$KAR_SDK_REVISION" | tar -x -C "$tree"
    bash "$tree/platform/tools/setup-sdk.sh" "$SDK" "$KAR_SDK_REVISION" "$STACK/.kar-sdk-cache" >&2
    rm -rf -- "$tree"
fi
[[ -x $SDK/bin/prospero-clang++ && -d $SDK/target/include ]] || { echo "the payload SDK at $SDK is incomplete" >&2; exit 2; }
export PS5_PAYLOAD_SDK=$SDK PS5_CLANG=${PS5_CLANG:-$(command -v clang)}
CXX="$SDK/bin/prospero-clang++"
RECOMP_INCLUDE="$KAR/third_party/nxrecomp/recomp/include"
[[ -f $RECOMP_INCLUDE/nxrecomp/cxx.h ]] || RECOMP_INCLUDE="$REPO/third_party/fefw-recomp/recomp/include"
COMPAT="$REPO/third_party/fefw-recomp/runtime/ps5/compat"

# ---- deps -------------------------------------------------------------------------------------------------------------
step "deps"
fetch_tar() {   # url sha256 folder
    [[ -d $DEPS/$3 ]] && return
    curl -fsSL -o "$DEPS/$3.tar.gz" "$1"
    echo "$2  $DEPS/$3.tar.gz" | sha256sum --check --quiet
    tar -xzf "$DEPS/$3.tar.gz" -C "$DEPS" && rm "$DEPS/$3.tar.gz"
}
fetch_git() {   # url tag folder
    [[ -d $DEPS/$3 ]] || git clone -q --depth 1 -b "$2" "$1" "$DEPS/$3"
}
fetch_tar https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz \
    9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3 SDL3-3.4.18
fetch_tar https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz \
    eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3 zstd-1.5.7
fetch_git https://github.com/KhronosGroup/Vulkan-Headers vulkan-sdk-1.4.363.0 vulkan_headers
fetch_git https://github.com/zeux/volk vulkan-sdk-1.4.363.0 volk
fetch_git https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator v3.4.0 vma
fetch_git https://github.com/ocornut/imgui v1.92.9b imgui
# The movie decoders the PC build takes from vcpkg (runtime/cmake/media_deps.cmake): libvpx for VP9/VP8 (Kirby's films are
# VP9), libogg and libvorbis for their sound.
fetch_git https://github.com/webmproject/libvpx v1.16.0 libvpx
fetch_git https://github.com/xiph/ogg v1.3.6 libogg
fetch_git https://github.com/xiph/vorbis v1.3.7 libvorbis
echo "  ok"

# ---- libvpx -----------------------------------------------------------------------------------------------------------
# Its own configure script, not CMake: the x86-64 target with its SSE/AVX2 assembly when nasm is there (the image has it
# since 2026-12-14; an older image builds the plain C decoder, correct but slower). Built once into $BUILD/libvpx.
step "libvpx (VP9/VP8 movie decoder)"
if [[ ! -f $BUILD/libvpx/libvpx.a ]]; then
    rm -rf "$BUILD/libvpx" && mkdir -p "$BUILD/libvpx"
    if command -v nasm > /dev/null; then vpx_target=(--target=x86_64-linux-gcc --as=nasm --disable-avx512)
    else vpx_target=(--target=generic-gnu); echo "  no nasm in the image (docker compose build adds it): plain C decoder"; fi
    (cd "$BUILD/libvpx" && CC="$SDK/bin/prospero-clang" CXX="$SDK/bin/prospero-clang++" AR="$SDK/bin/llvm-ar" \
        LD="$SDK/bin/prospero-clang" STRIP=true "$DEPS/libvpx/configure" "${vpx_target[@]}" \
        --disable-examples --disable-tools --disable-docs --disable-unit-tests --disable-vp8-encoder --disable-vp9-encoder \
        --enable-vp8-decoder --enable-vp9-decoder --disable-webm-io --disable-libyuv --enable-static --disable-shared \
        --enable-pic --enable-multithread --extra-cflags=-mcx16 > configure.log 2>&1 &&
        make -j "$JOBS" libvpx.a > make.log 2>&1) || { echo "libvpx did not build: $BUILD/libvpx/*.log" >&2; exit 1; }
fi
echo "  $BUILD/libvpx/libvpx.a"

# ---- RADV, patched for Kirby --------------------------------------------------------------------------------------------
# tools/ps5/radv/patch_radv.py on PS5_Vulkan's RADV source tree, then its release build tree rebuilt (one file and the
# archive: a minute or two, not the hour of a first build) into $STACK/kar-radv. PS5_Vulkan's own install is left as it
# is; KAR_ASYNC_AGC=0 links that one instead.
RADV_ARCHIVE="$VULKAN_DIR/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a"
if [[ ${KAR_ASYNC_AGC:-1} == 1 ]]; then
    step "RADV with the AGC submission on its own thread"
    radv_src="$VULKAN_DIR/.deps/work/radv-src" radv_build="$VULKAN_DIR/.deps/work/radv-build-ps5-release"
    if [[ -f $radv_build/build.ninja && -d $radv_src/src/amd/vulkan/winsys/ps5 ]] &&
        python3 "$REPO/tools/ps5/radv/patch_radv.py" "$radv_src"; then
        PATH="$VULKAN_DIR/.deps/work/radv-clc-bin:$PATH" ninja -C "$radv_build" src/amd/vulkan/libvulkan_radeon.a \
            > "$BUILD/kar-radv.log" 2>&1 || { grep -E "error|FAILED" "$BUILD/kar-radv.log" | head -20 >&2; exit 1; }
        mkdir -p "$STACK/kar-radv"
        cp "$radv_build/src/amd/vulkan/libvulkan_radeon.a" "$STACK/kar-radv/libvulkan_radeon.ps5.a"
        RADV_ARCHIVE="$STACK/kar-radv/libvulkan_radeon.ps5.a"
        echo "  $RADV_ARCHIVE"
    else
        echo "  no RADV build tree to patch at $radv_build: PS5_Vulkan's archive, unpatched"
    fi
fi
export RADV_ARCHIVE

# ---- n2den ------------------------------------------------------------------------------------------------------------
# n2den's NVN-HLE, the renderer Kirby uses on PC (tools/ps5/n2den): its source from the kar-ns2-recomp release, patched for
# the console, and the libraries it needs; built as static libraries that link.sh puts into the title.
step "n2den (NVN-HLE renderer)"
N2DEN_SRC="$DEPS/n2den-nvnhle-src-0.5.2"
bash "$REPO/tools/ps5/n2den/fetch-n2den.sh" "$DEPS" | tail -1
cmake -S "$REPO/tools/ps5/n2den" -B "$BUILD/n2den" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$SDK/toolchain/prospero.cmake" -DCMAKE_BUILD_TYPE=Release -DN2DEN_PS5=ON \
    -DN2DEN_SRC="$N2DEN_SRC" -DN2DEN_DEPS="$DEPS" -DN2DEN_VMA_INCLUDE="$DEPS/vma-3.3.0/include" -DN2DEN_SHARED_VMA=OFF \
    -DN2DEN_LTO="$([[ ${KAR_N2DEN_LTO:-1} == 1 ]] && echo ON || echo OFF)" \
    > "$BUILD/n2den.configure.log"
ninja -C "$BUILD/n2den" -j "$JOBS" n2den_nvnhle n2den_nvnhle_host_defaults | grep -v "^\[" || true
[[ -f $BUILD/n2den/libn2den_nvnhle.a && -f $BUILD/n2den/libn2den_nvnhle_host_defaults.a ]] ||
    { echo "n2den did not build" >&2; exit 1; }

# ---- runtime ----------------------------------------------------------------------------------------------------------
step "runtime (libnxrt_ps5.a, against $RECOMP_INCLUDE)"
# Configured every time (a few seconds): a folder configured before n2den existed picks up NXRT_PS5_N2DEN_INCLUDE.
cmake -S "$REPO/third_party/fefw-recomp/runtime/ps5" -B "$BUILD/runtime" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$SDK/toolchain/prospero.cmake" -DCMAKE_BUILD_TYPE=Release \
    -DNXRT_PS5_DEPS="$DEPS" -DNXRT_RECOMP_INCLUDE="$RECOMP_INCLUDE" -DNXRT_PS5_N2DEN_INCLUDE="$N2DEN_SRC/src" \
    -DNXRT_PS5_MOVIE_CODECS=ON \
    -DCMAKE_VERBOSE_MAKEFILE=OFF > "$BUILD/runtime.configure.log"
ninja -C "$BUILD/runtime" -j "$JOBS" | grep -v "^\[" || true
[[ -f $BUILD/runtime/libnxrt_ps5.a ]] || { echo "the runtime did not build" >&2; exit 1; }

# ---- lift -------------------------------------------------------------------------------------------------------------
# The release's compile flags for the lift (tools/setup/xc2_setup.py, ZIG_FLAGS), for the console's CPU.
step "lift (the game code from $KAR/build/lift, $JOBS at a time)"
python3 -I "$REPO/tools/ps5/scripts/lift_ninja.py" --lift "$KAR/build/lift" --out "$BUILD/lift" --cxx "$CXX" \
    --include "$RECOMP_INCLUDE" --prelude "$COMPAT/ps5_prelude.h"
ninja -C "$BUILD/lift" -j "$JOBS" | grep -v "^\[" || true
[[ -f $BUILD/lift/objects.rsp ]] && ninja -C "$BUILD/lift" -n | grep -q "no work to do" || { echo "the lift did not compile" >&2; exit 1; }

# ---- link -------------------------------------------------------------------------------------------------------------
step "link"
bash "$REPO/tools/ps5/scripts/link-kar.sh" "$BUILD" "$VULKAN_DIR" "$SDK" "$REPO" "$TITLE_ID" "$TITLE_NAME"

# ---- package ----------------------------------------------------------------------------------------------------------
step "package $APP"
mkdir -p "$APP/sce_sys" "$APP/sce_module" "$APP/work/logs" "$APP/save"
cp "$BUILD/link/eboot.bin" "$APP/eboot.bin"
cp "$BUILD/link/param.json" "$APP/sce_sys/param.json"
cp "$BUILD/link/icon0.png" "$APP/sce_sys/icon0.png"
cp "$VULKAN_DIR/runtime/libc.prx" "$APP/sce_module/libc.prx"
cp "$REPO/tools/ps5/title/launch.env" "$APP/launch.env"
# What the lift was made from: the ExeFS (and the patched copy the lift read, which the runtime then prefers), the fonts.
rsync -a --delete "$KAR/exefs/" "$APP/exefs/"
if [[ -d $KAR/build/exefs-patched ]]; then
    mkdir -p "$APP/build"
    rsync -a --delete "$KAR/build/exefs-patched/" "$APP/build/exefs-patched/"
fi
[[ -d $KAR/fonts ]] && rsync -a --delete "$KAR/fonts/" "$APP/fonts/"
# A precomputed SPIR-V cache (<install>/shader_cache) exists only for the base project's Xenoblade ports: Kirby's PC build
# uses n2den, which translates shaders while the game runs. Stage 1's runtime back end draws nothing for Kirby without one,
# which is expected; stage 2 brings n2den (docs/PS5-PORT.md). Copied without --delete when there is one (append-only).
if [[ -d $KAR/shader_cache/spirv ]]; then
    rsync -a "$KAR/shader_cache/" "$APP/shader_cache/"
    echo "  shader cache: $(find "$APP/shader_cache/spirv" -name '*.spv' | wc -l) programs"
else
    echo "  no SPIR-V shader cache (expected for Kirby: n2den translates shaders in stage 2)"
fi
if [[ -n $LOG_HOST ]]; then
    printf '%s:%s\n' "$LOG_HOST" "$LOG_PORT" > "$APP/log-host.txt"
fi
echo "  $(du -sh "$APP" | cut -f1) in $APP (without romfs/)"
echo
echo "Done. Copy $TITLE_ID to /data/homebrew/$TITLE_ID with ps5upload, and the RomFS to /data/homebrew/$TITLE_ID/romfs once."
