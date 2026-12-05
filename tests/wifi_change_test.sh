#!/usr/bin/env bash
# Host test of firmware/core/wifi_change.c (ASan/UBSan). WIFI_HELPER is a stub script here; the real helper
# (firmware/board/av130/openlsc_wifi_apply.sh) has its own test (openlsc_wifi_apply_test.sh). No hardware.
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
cat >"$WORK/helper" <<EOF
#!/bin/sh
echo "\$@" >"$WORK/args"
EOF
chmod 755 "$WORK/helper"
"$CC" -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DWIFI_HELPER="\"$WORK/helper\"" -DWIFI_NEW_FILE="\"$WORK/new.conf\"" -DWIFI_RESULT_FILE="\"$WORK/result\"" \
    -DWIFI_LOCK_DIR="\"$WORK/lock\"" -DWIFI_ARGS_FILE="\"$WORK/args\"" \
    -I"$REPO/firmware/core" -o "$WORK/wifi_change_test" \
    "$REPO/tests/native/wifi_change_test.c" "$REPO/firmware/core/wifi_change.c"
"$WORK/wifi_change_test"
