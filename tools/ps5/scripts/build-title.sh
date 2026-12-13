#!/usr/bin/env bash
# Build the probe title and copy it to /work/out/<TITLE_ID>, the folder to send to the
# console with ps5upload (to /data/homebrew/<TITLE_ID>).
set -euo pipefail
source /opt/kar-ps5/scripts/config.sh

[[ -f $TITLE_DIR/ps5/src/recomp_probe.cpp ]] || { echo "run title first" >&2; exit 2; }

# The probe's sources as this image has them; only changed files are copied, so ninja
# rebuilds only what really changed.
for file in recomp_probe.h recomp_probe.cpp log_sink.h log_sink.cpp; do
    cmp -s "/opt/kar-ps5/probe/$file" "$TITLE_DIR/ps5/src/$file" ||
        cp "/opt/kar-ps5/probe/$file" "$TITLE_DIR/ps5/src/$file"
done

# The log address is baked in at build time; a log-host.txt in the title folder on the
# console overrides it without a rebuild.
config="$TITLE_DIR/ps5/src/kar_probe_config.h"
new=$(printf '#pragma once\n#define KAR_LOG_HOST "%s"\n#define KAR_LOG_PORT %d\n' "$LOG_HOST" "$LOG_PORT")
[[ -f $config && $(< "$config") == "$new" ]] || printf '%s\n' "$new" > "$config"

step "build $TITLE_ID"
bash "$TITLE_DIR/ps5/tools/build.sh"

step "copy to $OUT/$TITLE_ID"
mkdir -p "$OUT"
rsync -a --delete "$TITLE_DIR/dist/$TITLE_ID/" "$OUT/$TITLE_ID/"
if [[ -n $LOG_HOST ]]; then
    echo "  logs go to $LOG_HOST:$LOG_PORT"
else
    echo "  no LOG_HOST set: put your PC's address in $OUT/$TITLE_ID/log-host.txt before sending"
fi
ls -la "$OUT/$TITLE_ID"
