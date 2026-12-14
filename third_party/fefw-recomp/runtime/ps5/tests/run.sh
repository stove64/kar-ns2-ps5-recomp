#!/usr/bin/env bash
# Host tests of the PS5 compatibility layer (Linux, clang): the memory and fiber code against host
# stand-ins for the console's kernel calls (host_kernel.cpp: reservations are PROT_NONE mappings,
# direct memory a sparse memfd). Needs the PS5 payload SDK's ps5platform/kernel.h:
#   PS5_PAYLOAD_SDK=<sdk> runtime/ps5/tests/run.sh
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
compat="$here/../compat"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/ps5platform"
cp "${PS5_PAYLOAD_SDK:?set PS5_PAYLOAD_SDK}/target/include/ps5platform/kernel.h" "$work/ps5platform/"
flags=(-std=c++20 -O2 -DWIN32_COMPAT_NO_TRY -DNXRT_PS5_HOST_TEST -I"$work" -I"$compat" -I"$here/../../include" -include "$compat/ps5_prelude.h")
clang++ "${flags[@]}" -o "$work/memory_test" "$here/memory_test.cpp" "$here/host_kernel.cpp" "$compat/win32_memory.cpp"
clang++ "${flags[@]}" -o "$work/fiber_test" "$here/fiber_test.cpp" "$here/host_kernel.cpp" "$compat/win32_memory.cpp" "$compat/win32_fibers.cpp"
"$work/memory_test"
"$work/fiber_test"
