#!/usr/bin/env bash
# kar-ps5 container entry point.
#
#   setup   clone the PS5 Vulkan stack into /work/stack and build it (RADV: the long part)
#   title   make the probe title from the template and add the recomp probe to it
#   build   compile and package the probe title into /work/out/<TITLE_ID>
#   all     setup, title, build
#   kar     build Kirby Air Riders for the PS5 into /work/out/<KAR_TITLE_ID> (tools/ps5/scripts/build-kar.sh)
#   shell   an interactive shell in the container
set -euo pipefail

scripts=/opt/kar-ps5/scripts
case ${1:-help} in
    setup) exec bash "$scripts/setup-stack.sh" ;;
    title) exec bash "$scripts/make-title.sh" ;;
    build) exec bash "$scripts/build-title.sh" ;;
    all)
        bash "$scripts/setup-stack.sh"
        bash "$scripts/make-title.sh"
        exec bash "$scripts/build-title.sh"
        ;;
    kar) exec bash /repo/tools/ps5/scripts/build-kar.sh ;;
    shell) exec bash -l ;;
    *)
        sed -n '3,10p' "$0" | sed 's/^# \{0,1\}//'
        ;;
esac
