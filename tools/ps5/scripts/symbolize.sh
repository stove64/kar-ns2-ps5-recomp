#!/usr/bin/env bash
# Name the host frames of a crash report: each argument is an offset as the log prints it ("eboot.bin+0x1f9e263a" or
# "0x1f9e263a"), relative to the start of the image (__ehdr_start). Reads the unstripped link output of the last kar build.
#
#   docker compose run --rm --entrypoint bash kar-ps5 /repo/tools/ps5/scripts/symbolize.sh 0x1f9e263a 0x1f8eaee8 ...
set -uo pipefail
trap 'echo "symbolize.sh: failed at line $LINENO" >&2' ERR

elf=/work/build/kar/link/llvm-pie.elf
[[ -f $elf ]] || { echo "symbolize.sh: no $elf (run the kar build first)" >&2; exit 1; }
sym=$(command -v llvm-symbolizer || ls /work/stack/*/bin/llvm-symbolizer /opt/*/bin/llvm-symbolizer 2>/dev/null | head -1)
nm=$(command -v llvm-nm || true)
[[ -n $sym ]] || { echo "symbolize.sh: no llvm-symbolizer in the image" >&2; exit 1; }

# Read the whole list (an early exit would break the pipe). A PIE is usually linked at 0, which is the default.
base=$("$nm" "$elf" 2>/dev/null | awk '$3 == "__ehdr_start" && !b { b = $1 } END { print b }')
base=$((16#${base:-0}))
printf 'image base in the ELF: 0x%x\n\n' "$base"

for arg in "$@"; do
    off=${arg##*+}
    addr=$(printf '0x%x' $(( off + base )))
    printf '%s -> %s\n' "$arg" "$addr"
    # A return address points after the call; one byte back lands on the call itself.
    "$sym" --obj="$elf" --demangle --inlining --functions=linkage "$(printf '0x%x' $(( off + base - 1 )))" | sed '/^$/d; s/^/    /'
done
