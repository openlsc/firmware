#!/usr/bin/env bash
# Host test of src/ak_rtsp/ptz_logic.c (pan/tilt ranges, directions, parsing, saved position). No camera.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
CC=${HOST_CC:-cc}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

"$CC" -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$REPO/src/ak_rtsp" \
    -o "$WORK/ptz_logic_test" \
    "$REPO/tests/native/ptz_logic_test.c" "$REPO/src/ak_rtsp/ptz_logic.c"
"$WORK/ptz_logic_test"
