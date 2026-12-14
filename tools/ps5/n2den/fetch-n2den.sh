#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Fetches what tools/ps5/n2den/CMakeLists.txt builds from, into <deps>: n2den's NVN-HLE source (the source zip attached to
# the kar-ns2-recomp release whose renderer the PC build uses), patched for the console (patch_n2den.py), and the
# libraries it needs at the versions n2den's cpmfile.json pins. Each archive is checked against its SHA-256; a folder
# already there is kept.
#
#   fetch-n2den.sh <deps>        then: N2DEN_SRC=<deps>/n2den-nvnhle-src-0.5.2, N2DEN_DEPS=<deps>
set -euo pipefail
deps=${1:?usage: fetch-n2den.sh <deps folder>}
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
mkdir -p "$deps"

N2DEN_VERSION=0.5.2
N2DEN_ZIP_URL=https://github.com/Duck912/kar-ns2-recomp/releases/download/v0.1.5/n2den-nvnhle-src-$N2DEN_VERSION.zip
N2DEN_ZIP_SHA256=32c16c2ac072d82f2c241d4327c51b690726c1336e78e29c79712b67473257b1
BOOST_URL=https://github.com/eden-emulator/ext-boost/releases/download/1.92.0/boost-1.92.0.tar.zst
BOOST_SHA256=a03f75d1f0fca2e325c36252ace4987ac155f70adb642c56fba47dfefbc4804f

fetch_file() {   # url sha256 file
    [[ -f $3 ]] && return
    curl -fsSL -o "$3.part" "$1"
    echo "$2  $3.part" | sha256sum --check --quiet
    mv "$3.part" "$3"
}
fetch_git() {    # repository tag folder
    [[ -d $deps/$3 ]] || git -c advice.detachedHead=false clone -q --depth 1 -b "$2" "https://github.com/$1" "$deps/$3"
}

# n2den's source, patched. The patch script recognises its own changes, so a second run changes nothing.
src="$deps/n2den-nvnhle-src-$N2DEN_VERSION"
if [[ ! -d $src ]]; then
    fetch_file "$N2DEN_ZIP_URL" "$N2DEN_ZIP_SHA256" "$deps/n2den-nvnhle-src-$N2DEN_VERSION.zip"
    unzip -q "$deps/n2den-nvnhle-src-$N2DEN_VERSION.zip" -d "$deps"
    rm "$deps/n2den-nvnhle-src-$N2DEN_VERSION.zip"
fi
python3 -I "$here/patch_n2den.py" "$src"

# The libraries (n2den's cpmfile.json versions).
fetch_git fmtlib/fmt 12.1.0 fmt
fetch_git eden-emulator/sirit v1.0.5 sirit
fetch_git KhronosGroup/SPIRV-Headers vulkan-sdk-1.4.341.0 spirv-headers
fetch_git KhronosGroup/Vulkan-Headers v1.4.345 vulkan-headers
fetch_git KhronosGroup/Vulkan-Utility-Libraries v1.4.345 vulkan-utility
# Its own folder name: build-kar.sh's deps already hold the runtime's VMA (3.4.0) as vma/, which the title's n2den uses.
fetch_git GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator v3.3.0 vma-3.3.0
fetch_git herumi/xbyak v7.40.1 xbyak
fetch_git nlohmann/json v3.12.0 json

# Boost (headers only): Eden's trimmed 1.92.0 archive, its per-library include folders merged into one.
if [[ ! -d $deps/boost-include/boost ]]; then
    fetch_file "$BOOST_URL" "$BOOST_SHA256" "$deps/boost-1.92.0.tar.zst"
    rm -rf "$deps/boost" "$deps/boost-include.part"
    mkdir -p "$deps/boost" "$deps/boost-include.part"
    tar --zstd -xf "$deps/boost-1.92.0.tar.zst" -C "$deps/boost" --strip-components=1
    for d in "$deps"/boost/libs/*/include "$deps"/boost/libs/numeric/*/include; do
        cp -r "$d"/. "$deps/boost-include.part/"
    done
    mv "$deps/boost-include.part" "$deps/boost-include"
    rm -rf "$deps/boost" "$deps/boost-1.92.0.tar.zst"
fi
echo "n2den $N2DEN_VERSION and its libraries in $deps"
