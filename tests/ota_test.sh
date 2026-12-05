#!/usr/bin/env bash
# Host test of firmware/core/ota.c (ASan/UBSan), plain and AV100 builds. OTA_HELPER is a stub script here; the real
# helpers (the boards' openlsc-ota) have their own tests. Touches no hardware.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
CC=${HOST_CC:-cc}
if ! command -v "$CC" >/dev/null 2>&1; then
    echo "skip: no host C compiler ($CC)"
    exit 0
fi
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cat > "$WORK/helper" <<EOF
#!/bin/sh
echo "\$@" > "$WORK/args"
echo downloading > "$WORK/state"
sleep 1
EOF
chmod 755 "$WORK/helper"
for board in plain av100; do
    def=; [ $board = av100 ] && def=-DAK_BOARD_AV100
    "$CC" -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined $def \
        -DOTA_HELPER="\"$WORK/helper\"" -DOTA_STATE_FILE="\"$WORK/state\"" -DOTA_ARGS_FILE="\"$WORK/args\"" -DOTA_DOWNGRADE_FILE="\"$WORK/downgrade\"" \
        -I"$REPO/firmware/core" -o "$WORK/ota_test_$board" \
        "$REPO/tests/native/ota_test.c" "$REPO/firmware/core/ota.c" -pthread
    echo "== $board"
    "$WORK/ota_test_$board"
done
