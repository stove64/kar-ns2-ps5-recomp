#!/usr/bin/env bash
# Make the probe title: the template's foundation with its 3D starter (which proves RADV
# draws on the console), plus the recomp probe, which runs first and checks what the
# Kirby recomp's runtime needs from the console (memory layout, aliasing, faults,
# threads, file reads).
set -euo pipefail
source /opt/kar-ps5/scripts/config.sh

[[ -f $TEMPLATE_DIR/ps5/tools/new-title.py ]] || { echo "run setup first" >&2; exit 2; }

step "new title $TITLE_ID ($TITLE_NAME) in $TITLE_DIR"
# A run that stopped part way leaves a folder without a commit: start that one again.
if [[ -d $TITLE_DIR ]] && ! git -C "$TITLE_DIR" rev-parse -q --verify HEAD > /dev/null 2>&1; then
    echo "  $TITLE_DIR is incomplete (an earlier run stopped): making it again"
    rm -rf "$TITLE_DIR"
fi
if [[ -d $TITLE_DIR ]]; then
    echo "  $TITLE_DIR exists: kept (delete it to make the title again)"
else
    # --refresh 60: the probe has no use for 120 Hz, and the game runs at 60.
    python3 "$TEMPLATE_DIR/ps5/tools/new-title.py" "$TITLE_DIR" \
        --title-id "$TITLE_ID" --name "$TITLE_NAME" --refresh 60
fi

step "add the recomp probe"
cp /opt/kar-ps5/probe/recomp_probe.h /opt/kar-ps5/probe/recomp_probe.cpp \
   /opt/kar-ps5/probe/log_sink.h /opt/kar-ps5/probe/log_sink.cpp "$TITLE_DIR/ps5/src/"
python3 -I /opt/kar-ps5/scripts/patch_title.py "$TITLE_DIR"
echo "  done"
