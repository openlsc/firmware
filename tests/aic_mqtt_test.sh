#!/usr/bin/env bash
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
SRC="$HERE/../firmware/core"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
flags=()
if [[ $(uname -s) == Linux ]]; then
    flags=(-ffunction-sections -fdata-sections '-Wl,--gc-sections' -pthread)
else
    echo 'Linux-only power transition test skipped; running portable config and sequencing tests'
fi
"${HOST_CC:-cc}" -std=gnu99 -Wall -Wextra -Werror -DAK_BOARD_AV100 "${flags[@]}" -I"$SRC" \
    -o "$WORK/test" "$HERE/native/aic_mqtt_test.c" "$SRC/aic_mqtt.c" "$SRC/power_logic.c"
"$WORK/test" "$WORK/aic_mqtt"
