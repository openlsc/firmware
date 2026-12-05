#!/usr/bin/env bash
# Host test of firmware/core/power_logic.c (way into sleep, AIC recovery reboot, network watch while awake). No camera.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
CC=${HOST_CC:-cc}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

"$CC" -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$REPO/firmware/core" \
    -o "$WORK/power_logic_test" \
    "$REPO/tests/native/power_logic_test.c" "$REPO/firmware/core/power_logic.c"
"$WORK/power_logic_test"
