#!/usr/bin/env bash
# Host test of firmware/core/cred.c (ASan/UBSan): credentials file format and permissions, reload,
# the shared failure limiter, the per-peer lockout and the HTTP Digest hook.
# Needs a host C compiler; touches no hardware.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
CC=${HOST_CC:-cc}
if ! command -v "$CC" >/dev/null 2>&1; then
    echo "skip: no host C compiler ($CC)"
    exit 0
fi
WORK=$(mktemp -d)
trap 'chmod -R u+rwx "$WORK" 2>/dev/null; rm -rf "$WORK"' EXIT
SRC=$REPO/firmware/core

"$CC" -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -I"$SRC" \
    -o "$WORK/cred_test" \
    "$REPO/tests/native/cred_test.c" "$SRC/cred.c" "$SRC/rtsp_auth.c" "$SRC/md5.c" -pthread
mkdir "$WORK/d"
"$WORK/cred_test" "$WORK/d"

# The password must never reach a log: the module does not print at all.
if grep -nE '\b(printf|fprintf|puts|fputs|perror|syslog)\b' "$SRC/cred.c"; then
    echo "FAIL: cred.c prints"
    exit 1
fi
echo "  ok   - cred.c never prints anything"
