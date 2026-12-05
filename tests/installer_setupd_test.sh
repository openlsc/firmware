#!/usr/bin/env bash
# Host unit tests of the installer's setup daemon (installer/setupd: form parsing, field validation, DHCP pool).
# The camera build, the script tests on fake flash and the qemu smoke test run in installer/dev/container-build.sh.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
CC=${HOST_CC:-cc}
command -v "$CC" >/dev/null 2>&1 || { echo "skip: no host C compiler"; exit 0; }
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cd "$REPO/installer/setupd"
"$CC" -std=gnu99 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -o "$WORK/t" test/test_setupd.c form.c fields.c dhcp.c
"$WORK/t"
