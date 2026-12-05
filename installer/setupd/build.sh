#!/bin/sh
# build.sh OUT: builds setupd as one binary. The HTTP server is the firmware's (firmware/core/http_srv.c, .h); it is
# not copied here.
#   CC       compiler (default cc). Camera build: "zig cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft"
#   CFLAGS   extra flags; LDFLAGS extra link flags (camera build: -static -s)
#   SHIM     extra C file to link; the camera build MUST pass firmware/common/time32_shim.c (the kernel acks musl's
#            time64 clock syscalls without running them)
#   HTTP_SRV_DIR  directory with http_srv.c and http_srv.h (default: firmware/core of this repository)
# ui_html.h is generated from ui.html with xxd.
set -eu
OUT=${1:?usage: build.sh OUT}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
HTTP_SRV_DIR=${HTTP_SRV_DIR:-$REPO/firmware/core}
[ -f "$HTTP_SRV_DIR/http_srv.c" ] || { echo "build.sh: no http_srv.c in $HTTP_SRV_DIR" >&2; exit 1; }
CC=${CC:-cc}
xxd -i -n ui_html "$HERE/ui.html" > "$HERE/ui_html.h.tmp" 2>/dev/null || (cd "$HERE" && xxd -i ui.html | sed 's/ui_html_len/ui_html_len/' > ui_html.h.tmp)
mv "$HERE/ui_html.h.tmp" "$HERE/ui_html.h"
# shellcheck disable=SC2086 # CFLAGS, SHIM and LDFLAGS are lists of words, split on purpose
$CC -std=gnu99 -Os -Wall -Wextra -Werror ${CFLAGS:-} -I"$HERE" -I"$HTTP_SRV_DIR" -o "$OUT" \
    "$HERE/main.c" "$HERE/form.c" "$HERE/fields.c" "$HERE/dhcp.c" "$HTTP_SRV_DIR/http_srv.c" ${SHIM:-} -pthread ${LDFLAGS:-}
ls -l "$OUT"
