#!/usr/bin/env bash
# Clone and build the PS5 Vulkan stack in /work/stack. Safe to run again: the template's
# bootstrap only builds what is missing, so a second run takes seconds.
set -euo pipefail
source /opt/kar-ps5/scripts/config.sh

mkdir -p "$STACK"

step "PS5_VulkanTemplate at $TEMPLATE_COMMIT"
if [[ ! -d $TEMPLATE_DIR/.git ]]; then
    git clone -q "$TEMPLATE_REPO" "$TEMPLATE_DIR"
fi
git -C "$TEMPLATE_DIR" fetch -q origin
git -C "$TEMPLATE_DIR" checkout -q "$TEMPLATE_COMMIT"

# bootstrap.sh refuses to finish without a console address in PS5_Vulkan's .env. Its own
# deploy and run tools read it; this project sends files with ps5upload instead, so any
# address will do here.
step "PS5_Vulkan's .env"
mkdir -p "$VULKAN_DIR"
if [[ ! -d $VULKAN_DIR/.git ]]; then
    git clone -q https://github.com/mihawk-99/PS5_Vulkan.git "$VULKAN_DIR"
fi
if ! grep -q '^PS5_HOST=' "$VULKAN_DIR/.env" 2>/dev/null; then
    echo "PS5_HOST=${PS5_HOST:-192.0.2.1}" >> "$VULKAN_DIR/.env"
fi

# Clones PS5_Mesa and PS5_PayloadSDK beside the template, installs both payload SDKs, builds
# the native packaging tool and libc.prx, and builds RADV (the hour-long step on the first run).
step "bootstrap (the first run builds RADV: expect an hour or more)"
bash "$TEMPLATE_DIR/ps5/tools/bootstrap.sh"

step "revisions"
for repo in PS5_VulkanTemplate PS5_Vulkan PS5_Mesa PS5_PayloadSDK; do
    printf '  %-20s %s\n' "$repo" "$(git -C "$STACK/$repo" rev-parse --short HEAD)"
done | tee "$STACK/REVISIONS.txt"
