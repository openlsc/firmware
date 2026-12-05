#!/usr/bin/env bash
# build.sh: builds the small camera-side helpers of the LSC 3225730 image into dist/aux/ (git-ignored):
#   hbfeed    keeps the OSLINK heartbeat to the AIC8800 while ak_rtsp is not running (bin/main.sh)
#   osl       sends one raw OSLINK frame (deep sleep fallback, GET_MAC, WIFI_IF)
#   aic_ota   the AIC8800 firmware update over OSLINK (not used by the image or the installer yet)
# Static ARMv5 with the pinned Zig and firmware/common/time32_shim.c, stripped.
# Usage: firmware/aux/build.sh [OUT_DIR]      (default dist/aux; needs tools/build/bootstrap.sh once)
#        firmware/aux/build.sh --test         host tests only (aic_ota's protocol test on a synthetic container;
#                                             needs cc and python3, no toolchain)
# fsck: fsck/build-fsck.sh. openlsc_npu: npu-av100/build.sh (needs a Bootlin toolchain).
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)

if [ "${1:-}" = --test ]; then
    T=$(mktemp -d)
    trap 'rm -rf "$T"' EXIT
    ${HOSTCC:-cc} -std=gnu99 -O1 -Wall -Wextra -DAIC_OTA_TEST -o "$T/test_aic_ota" "$HERE/aic_ota/aic_ota.c" \
        "$HERE/aic_ota/test_aic_ota.c"
    # A synthetic OEM container (IMGH header, body CRC at 12, whole-file CRC as the argument); no vendor image.
    crc=$(python3 -I - "$T/aic.ota" <<'EOF'
import struct, sys, zlib
crc = lambda b: zlib.crc32(b) ^ 0xffffffff      # aic_ota's CRC-32 has no final inversion
body = bytes((i * 7 + 3) & 0xff for i in range(0x5000 + 100))   # not a multiple of 1024
hdr = bytearray(0x1000)
hdr[0:4] = b"IMGH"
struct.pack_into("<III", hdr, 4, 0x08157000, len(body), crc(body))
struct.pack_into("<I", hdr, 32, 1)
data = bytes(hdr) + body
open(sys.argv[1], "wb").write(data)
print("%08x" % crc(data))
EOF
)
    "$T/test_aic_ota" "$T/aic.ota" "$crc" 2>"$T/log" || { cat "$T/log"; exit 1; }
    echo "aic_ota: OTA protocol tests passed"
    exit 0
fi

OUT=${1:-$REPO/dist/aux}
# shellcheck source=/dev/null
. "$REPO/tools/build/env.sh"
mkdir -p "$OUT"
CC=("$ZIG" cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft)
for p in hbfeed osl aic_ota; do
    "${CC[@]}" -std=gnu99 -Os -Wall -Wextra -static -o "$OUT/$p.tmp" "$HERE/$p/$p.c" "$REPO/firmware/common/time32_shim.c"
    "$ZIG" objcopy --strip-all "$OUT/$p.tmp" "$OUT/$p"
    rm -f "$OUT/$p.tmp"
    chmod 755 "$OUT/$p"
done
ls -l "$OUT/hbfeed" "$OUT/osl" "$OUT/aic_ota"
sha256sum "$OUT/hbfeed" "$OUT/osl" "$OUT/aic_ota"
