#!/bin/sh
# container-build.sh: builds and tests the installer's camera binaries in a throwaway Linux container (alpine 3.21:
# BusyBox ash for the camera scripts, zig, qemu-arm, gcc, xxd). Outputs go to installer/out/. Runs: the camera script
# tests (test_scripts.sh), the setupd host unit tests, a native smoke test of setupd, the static ARM build, and a smoke
# test of the ARM binary under qemu-arm. Mounts the whole repository: setupd uses firmware/core/http_srv.c and
# firmware/common/time32_shim.c, and the script tests read firmware/board/av100/overlay/bin/main.sh.
#   CONTAINER  podman (default) or docker
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(cd "$HERE/.." && pwd)
mkdir -p "$HERE/out"
exec "${CONTAINER:-podman}" run --rm -v "$REPO:/r" -w /r/installer docker.io/library/alpine:3.21 sh -euc '
apk add -q zig qemu-arm gcc musl-dev xxd >/dev/null
sh /r/installer/dev/test_scripts.sh
cd /r/installer/setupd
gcc -Wall -Wextra -O1 -o /tmp/t test/test_setupd.c form.c fields.c dhcp.c && /tmp/t
CC=gcc sh build.sh /tmp/setupd-host >/dev/null
sh /r/installer/dev/smoke.sh /tmp/setupd-host
CC="zig cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft" LDFLAGS="-static -s" \
    SHIM=/r/firmware/common/time32_shim.c sh build.sh /r/installer/out/setupd
sh /r/installer/dev/smoke.sh "qemu-arm /r/installer/out/setupd"
'
