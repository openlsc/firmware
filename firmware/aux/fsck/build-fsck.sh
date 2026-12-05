#!/usr/bin/env bash
# build-fsck.sh: builds static fsck.fat (dosfstools 4.2) and fsck.exfat (exfatprogs 1.2.6) for the LSC 3225730
# image (firmware/board/av100/compose.py --fsck). Build only: the GPL sources are downloaded at build time from
# their upstream releases, checked against the pinned SHA-256s below, and never stored in this repository.
#
# Usage: firmware/aux/fsck/build-fsck.sh [OUT_DIR]       (default OUT_DIR: dist/aux/fsck)
#   Needs the pinned Zig (tools/build/bootstrap.sh, then tools/build/env.sh), curl, tar, xz and make.
#   WORK_DIR (default build/fsck) holds the downloads and the build trees.
# Static ARMv5 (zig cc, arm-linux-musleabi, arm926ej_s, -Os, stripped), linked with firmware/common/time32_shim.c
# like every static binary on these cameras.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=$(mkdir -p "${1:-$REPO/dist/aux/fsck}" && cd "${1:-$REPO/dist/aux/fsck}" && pwd)
WORK=${WORK_DIR:-$REPO/build/fsck}
# shellcheck source=/dev/null
. "$REPO/tools/build/env.sh"

DOSFS=dosfstools-4.2
DOSFS_URL=https://github.com/dosfstools/dosfstools/releases/download/v4.2/$DOSFS.tar.gz
DOSFS_SHA256=64926eebf90092dca21b14259a5301b7b98e7b1943e8a201c7d726084809b527
EXFAT=exfatprogs-1.2.6
EXFAT_URL=https://github.com/exfatprogs/exfatprogs/releases/download/1.2.6/$EXFAT.tar.xz
EXFAT_SHA256=89d05b7a9537f2413079b724ec8d02d7a2e291c29c52e7256303e9456200fb0f

mkdir -p "$WORK" && cd "$WORK"
fetch() { # URL SHA256
    local f=${1##*/}
    if [ ! -f "$f" ]; then curl -fsSLo "$f.part" "$1" && mv "$f.part" "$f"; fi
    echo "$2  $f" | sha256sum -c - >/dev/null || { echo "build-fsck: $f does not match its pinned SHA-256" >&2; exit 1; }
}
fetch "$DOSFS_URL" "$DOSFS_SHA256"
fetch "$EXFAT_URL" "$EXFAT_SHA256"

cat >zcc <<EOF
#!/bin/sh
exec "$ZIG" cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft -Os "\$@"
EOF
chmod +x zcc
rm -rf "$DOSFS" "$EXFAT"
./zcc -c "$REPO/firmware/common/time32_shim.c" -o shim.o
export LIBS=$PWD/shim.o
tar xzf "$DOSFS.tar.gz" && tar xJf "$EXFAT.tar.xz"
(cd "$DOSFS" && ./configure --host=arm-linux-musleabi CC="$PWD/../zcc" LDFLAGS=-static --without-udev >/dev/null && make -j4 >/dev/null)
(cd "$EXFAT" && ./configure --host=arm-linux-musleabi CC="$PWD/../zcc" LDFLAGS=-static >/dev/null && make -j4 >/dev/null)
"$ZIG" objcopy --strip-all "$DOSFS/src/fsck.fat" "$OUT/fsck.fat"
"$ZIG" objcopy --strip-all "$EXFAT/fsck/fsck.exfat" "$OUT/fsck.exfat"
chmod 755 "$OUT/fsck.fat" "$OUT/fsck.exfat"
ls -l "$OUT/fsck.fat" "$OUT/fsck.exfat"
sha256sum "$OUT/fsck.fat" "$OUT/fsck.exfat"
