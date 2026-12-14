#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Link Kirby Air Riders for the PS5 and make its eboot.bin, param.json and icon (build-kar.sh runs it).
#
#   link-kar.sh BUILD PS5_VULKAN_DIR SDK REPO TITLE_ID TITLE_NAME
#
# The link is PS5_VulkanTemplate's (ps5/tools/link-title.sh) with the game's objects in place of the samples: PS5_Vulkan's
# CRT, the AGC link stubs, RADV through PS5_Vulkan's link recipe (tools/radv-link.sh: the platform layer of the SDK pin,
# the heap and thread wraps, the libc names bound to ps5_*), the native tool's conversion and signing.
#   BUILD/lift/objects.rsp       the lifted game code (build-kar.sh, lift_ninja.py)
#   BUILD/runtime/libnxrt_ps5.a  the runtime (third_party/fefw-recomp/runtime/ps5)
#   BUILD/n2den/lib*.a           n2den's NVN-HLE renderer and its libraries (tools/ps5/n2den)
# and, compiled here, the title's start (tools/ps5/title/kar_main.cpp) and the module table (xc2/src/xc2_stub.cpp).
set -euo pipefail
build=$1 vulkan=$2 sdk=$3 repo=$4 title_id=$5 title_name=$6
work="$build/link"
archive="$vulkan/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a"
tool="$vulkan/build/host/ps5-native-tool"
native="$vulkan/tooling/native"
compat="$repo/third_party/fefw-recomp/runtime/ps5/compat"
for file in "$archive" "$tool" "$sdk/bin/prospero-lld" "$vulkan/tools/radv-link.sh" "$build/lift/objects.rsp" \
        "$build/runtime/libnxrt_ps5.a"; do
    [[ -e $file ]] || { echo "missing: $file" >&2; exit 2; }
done
mkdir -p "$work/obj" "$work/stubs"
# n2den's NVN-HLE and what it needs (build-kar.sh's n2den step, tools/ps5/n2den), and libc++'s experimental part (its
# std::jthread). One group: the libraries reference each other.
n2den_libs=()
for library in n2den_nvnhle n2den_nvnhle_host_defaults gpu_logging shader_recompiler sirit common fmt stb bc_decoder; do
    [[ -f $build/n2den/lib$library.a ]] || { echo "missing: $build/n2den/lib$library.a" >&2; exit 2; }
    n2den_libs+=("$build/n2den/lib$library.a")
done
cc() { PS5_PAYLOAD_SDK="$sdk" sh "$vulkan/tooling/prospero-clang18" "$@"; }

# The CRT, and the AGC imports RADV makes (link-title.sh does the same).
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$native/app_crt.cpp" -o "$work/obj/app_crt.o"
stub() {
    local library=$1 source=$2
    cc -std=c11 -O2 -fPIC -c "$vulkan/$source" -o "$work/obj/${library}_stub.o"
    "$sdk/bin/prospero-lld" --shared -soname "${library}.prx" -o "$work/stubs/${library}.so" "$work/obj/${library}_stub.o"
}
stub libSceAgc vendor/ps5/sdk/stubs/agc_canary_link_stub.c
stub libSceAgcDriver vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c

# The title's start and the module table (xc2_stub.cpp's main becomes xc2_stub_main, which kar_main.cpp calls).
flags=(-std=c++20 -O2 -mcx16 -march=znver2 -fno-omit-frame-pointer -I"$compat" -include "$compat/ps5_prelude.h"
    -I"$repo/third_party/fefw-recomp/runtime/include" -I"$repo/third_party/fefw-recomp/recomp/include" -I"$repo/xc2/src")
PS5_PAYLOAD_SDK="$sdk" "$sdk/bin/prospero-clang++" "${flags[@]}" -c "$repo/tools/ps5/title/kar_main.cpp" -o "$work/obj/kar_main.o"
PS5_PAYLOAD_SDK="$sdk" "$sdk/bin/prospero-clang++" "${flags[@]}" -DNXRT_PS5=1 -DKAR_MODULES=1 -Dmain=xc2_stub_main \
    -c "$repo/xc2/src/xc2_stub.cpp" -o "$work/obj/xc2_stub.o"

# shellcheck source=/dev/null
source "$vulkan/tools/radv-link.sh"
radv_link_recipe "$vulkan" "$sdk" "$archive" || exit 2
# localeconv in the C locale, '.' the decimal point (link-title.sh: the console's gives none).
platform_has_localeconv=false
grep -q " T ps5_localeconv$" <<<"$("$sdk/bin/llvm-nm" --defined-only "$sdk/target/lib/libps5platform.a" 2>/dev/null)" &&
    platform_has_localeconv=true
if $platform_has_localeconv && [[ " ${radv_link_flags[*]} " != *" --defsym=localeconv=ps5_localeconv "* ]]; then
    printf '{\n    local:\n        localeconv;\n};\n' > "$work/localeconv-local.map"
    radv_link_flags+=(--defsym=localeconv=ps5_localeconv --version-script "$work/localeconv-local.map")
fi
# --no-dependent-libraries: the runtime's #pragma comment(lib, ...) names Windows libraries.
# --wrap=pthread_create: every thread gets at least NXRT_PS5_PTHREAD_STACK_MB of stack (compat/ps5_pthread_stack.cpp).
"$sdk/bin/prospero-lld" "${radv_linker_script[@]}" --eh-frame-hdr "${radv_link_flags[@]}" \
    --version-script "$native/app-symbols.map" --exclude-libs=ALL --no-dependent-libraries --gc-sections \
    --wrap=pthread_create \
    -e _start -o "$work/llvm-pie.elf" \
    "$work/obj/app_crt.o" "$work/obj/kar_main.o" "$work/obj/xc2_stub.o" @"$build/lift/objects.rsp" \
    "$build/runtime/libnxrt_ps5.a" "$build/runtime/libnxrt_ps5_vorbis.a" \
    --start-group "${n2den_libs[@]}" --end-group "$sdk/target/lib/libc++experimental.a" "$build/libvpx/libvpx.a" \
    "$work/stubs/libSceAgc.so" "$work/stubs/libSceAgcDriver.so" \
    "${radv_link_inputs[@]}" \
    --as-needed "$sdk"/target/lib/*.so

# An import no module a title loads exports would be null at run time (link-title.sh).
# Weak ones too: the title converter refuses an undefined weak import as well (n2den's thread_local init functions).
null_imports=$(comm -23 \
    <("$sdk/bin/llvm-nm" -D --undefined-only "$work/llvm-pie.elf" | awk '$1 == "U" || $1 == "w" { sub(/@.*/, "", $2); print $2 }' | sort -u) \
    <(for library in "$sdk"/target/lib/*.so "$work/stubs/libSceAgc.so" "$work/stubs/libSceAgcDriver.so"; do
        case ${library##*/} in libkernel_sys.so | libScePosixForWebKit.so) continue ;; esac
        "$sdk/bin/llvm-nm" -D --defined-only "$library" 2>/dev/null | awk '{ print $NF }'
    done | sort -u))
if [[ -n $null_imports ]]; then
    echo "link-kar.sh: imports that no module a title loads exports (null at run time): ${null_imports//$'\n'/ }" >&2
    exit 1
fi

"$tool" link --in "$work/llvm-pie.elf" --out "$work/eboot.elf" \
    --stub-dir "$sdk/target/lib" --stub "$work/stubs/libSceAgc.so" --stub "$work/stubs/libSceAgcDriver.so" \
    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf
"$tool" self --sign --in "$work/eboot.elf" --out "$work/eboot.bin" --magic 0x1D3D154F
"$tool" self --inspect --file "$work/eboot.bin" > /dev/null
python3 -I "$repo/tools/ps5/scripts/title_files.py" --title-id "$title_id" --name "$title_name" \
    --icon "$repo/launcher/public/icon.png" --out "$work"
printf '  eboot.bin %s MB\n' "$(( $(stat -c %s "$work/eboot.bin") >> 20 ))"
