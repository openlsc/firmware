#!/usr/bin/env bash
# Host test of firmware/core/video_cfg.c + video_ctl.c (saved video settings: defaults, validation, atomic save, the
# 8091 keys, apply-at-start values). ASan/UBSan. No camera.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
CC=${HOST_CC:-cc}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
SRC=$REPO/firmware/core

"$CC" -std=gnu99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$SRC" "-DVIDEO_CFG_PATH=\"$WORK/video\"" -o "$WORK/video_cfg_test" \
    "$REPO/tests/native/video_cfg_test.c" "$SRC/video_cfg.c" "$SRC/sensor.c" "$SRC/video_ctl.c" "$SRC/cfg_file.c" -pthread
"$WORK/video_cfg_test" "$WORK"

for board in AV100 AV130; do
    "$CC" -std=gnu99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
        -I"$SRC" "-DAK_BOARD_$board" -o "$WORK/orient_test" \
        "$REPO/tests/native/orient_test.c" "$SRC/orient.c" "$SRC/ptz_logic.c" -pthread
    "$WORK/orient_test"
done
