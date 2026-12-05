#!/usr/bin/env bash
# Host test of firmware/core/hostname.c (ASan/UBSan): the hostname rules, the stored name and the fallbacks. No camera.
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
    -I"$REPO/firmware/core" -o "$WORK/hostname_c_test" \
    "$REPO/tests/native/hostname_c_test.c" "$REPO/firmware/core/hostname.c" -pthread
mkdir "$WORK/d"
"$WORK/hostname_c_test" "$WORK/d"
