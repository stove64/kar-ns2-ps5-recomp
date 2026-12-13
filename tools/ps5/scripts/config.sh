# kar-ps5 settings shared by the scripts. Override any of them with environment variables
# (docker run -e NAME=value ...).

# The template every PS5 Vulkan title is made from, at the commit these scripts were written
# against. bootstrap.sh then clones PS5_Vulkan, PS5_Mesa and PS5_PayloadSDK beside it.
TEMPLATE_REPO=${TEMPLATE_REPO:-https://github.com/mihawk-99/PS5_VulkanTemplate.git}
TEMPLATE_COMMIT=${TEMPLATE_COMMIT:-91179df}

STACK=${STACK:-/work/stack}
TEMPLATE_DIR=$STACK/PS5_VulkanTemplate
VULKAN_DIR=$STACK/PS5_Vulkan

# The probe title. The ID has to be unique on your console (PPSA and five digits).
TITLE_ID=${TITLE_ID:-PPSA97291}
TITLE_NAME=${TITLE_NAME:-KAR Recomp Probe}
TITLE_DIR=$STACK/kar-ps5-probe

# Where finished title folders are copied for you to send with ps5upload.
OUT=${OUT:-/work/out}

# The PC that listens for the probe's log (tools/log_server.py), baked into the build.
# A log-host.txt file in the title folder on the console overrides it.
LOG_HOST=${LOG_HOST:-}
LOG_PORT=${LOG_PORT:-9944}

step() { printf '\n==> %s\n' "$*"; }
