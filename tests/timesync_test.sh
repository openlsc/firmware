#!/usr/bin/env bash
# Host test of firmware/core/timesync.c (ASan/UBSan): SNTP packets, a query against a local UDP server, the server
# file, and the AIC/NTP clock sequences with fake clocks. Touches no hardware and sets no real clock.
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
"$CC" -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DTIMESYNC_NTP_FILE="\"$WORK/ntp\"" -I"$REPO/firmware/core" -o "$WORK/timesync_test" \
    "$REPO/tests/native/timesync_test.c" "$REPO/firmware/core/timesync.c" -pthread
"$WORK/timesync_test" "$WORK/ntp"
