#!/usr/bin/env bash
# repro_check.sh -- proves that the build is reproducible: builds OpenLSC twice from two fresh clones of HEAD that
# differ in directory, time of day, umask, time zone and locale, and compares every output byte for byte.
#
#   tools/ci/repro_check.sh [--keep] [--indoor-stock APP.bin] [--solar-partitions DIR]
#
# Always compared: ak_rtsp and flash_tool (indoor), ak_rtsp-av100 (solar), openlsc-verify, camera-relay, the aux
# helpers (hbfeed, osl, aic_ota) and the indoor release kit (openlsc-kit-*.tar.xz).
# With your own stock firmware (never in CI, never published) it also builds and compares the camera images:
#   --indoor-stock APP.bin       the indoor camera's stock APP partition (mtd7) -> build_firmware.sh image
#   --solar-partitions DIR       the solar camera's stock partitions (compose.py --partitions) -> APP2.bin
# --keep leaves the work directory for inspection (diffoscope A/out B/out).
#
# Needs tools/build/bootstrap.sh done in this checkout (Zig, Mbed TLS archive, SmolRTSP); downloads nothing.
# Builds the COMMITTED state of HEAD: uncommitted changes are not part of the check. Exit 0 identical, 1 differs.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
KEEP=0 INDOOR_STOCK='' SOLAR_PARTS=''
while [ $# -gt 0 ]; do
    case "$1" in
        --keep) KEEP=1 ;;
        --indoor-stock) INDOOR_STOCK=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); shift ;;
        --solar-partitions) SOLAR_PARTS=$(cd "$2" && pwd); shift ;;
        *) sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2 ;;
    esac
    shift
done
die() { echo "repro_check: $*" >&2; exit 1; }
for d in tools/.toolchain tools/.cache firmware/smolrtsp; do
    [ -d "$ROOT/$d" ] || die "run tools/build/bootstrap.sh first (missing $d)"
done
[ -z "$(git -C "$ROOT" status --porcelain --untracked-files=no)" ] ||
    echo "repro_check: note: uncommitted changes are not built; checking HEAD $(git -C "$ROOT" rev-parse --short HEAD)"

WORK=$(mktemp -d "${TMPDIR:-/tmp}/openlsc-repro.XXXXXX")
# shellcheck disable=SC2317,SC2329 # called by the EXIT trap
cleanup() { if [ "$KEEP" = 1 ]; then echo "work directory kept: $WORK"; else rm -rf "$WORK"; fi; }
trap cleanup EXIT

# One build in a fresh clone. $1 directory, $2 umask, $3 TZ, $4 locale.
build() {
    local dir=$1 out=$1/out
    git clone -q --no-hardlinks "$ROOT" "$dir/src"
    ln -s "$ROOT/tools/.toolchain" "$dir/src/tools/.toolchain"
    ln -s "$ROOT/tools/.cache" "$dir/src/tools/.cache"
    cp -R "$ROOT/firmware/smolrtsp" "$dir/src/firmware/smolrtsp"   # copied: the build writes objects into it
    printf '/tools/.toolchain\n/tools/.cache\n' >>"$dir/src/.git/info/exclude"   # symlinks: the dir/ ignore rules miss them
    mkdir -p "$out"
    (
        set -euo pipefail
        umask "$2"; export TZ=$3 LC_ALL=$4
        cd "$dir/src"
        # shellcheck source=tools/build/env.sh
        . tools/build/env.sh
        bash kit/make_kit.sh --out "$out/kit" >"$out/kit.log" 2>&1 || { tail -20 "$out/kit.log"; exit 1; }
        cp firmware/core/ak_rtsp firmware/core/flash_tool firmware/verify/openlsc-verify \
            dist/camera-relay/camera-relay "$out/"
        if [ -n "$INDOOR_STOCK" ]; then
            unsquashfs -q -n -d "$dir/app_extracted" "$INDOOR_STOCK" >/dev/null
            APP_EXTRACTED="$dir/app_extracted" FW_DIR="$dir/fw" \
                bash firmware/board/av130/build_firmware.sh --stock-app "$INDOOR_STOCK" >"$out/indoor.log" 2>&1 ||
                { tail -20 "$out/indoor.log"; exit 1; }
            cp "$dir"/fw/ak_rtsp_firmware_*.squashfs "$out/"
        fi
        make -C firmware/core av100 -j4 >"$out/av100.log" 2>&1 || { tail -20 "$out/av100.log"; exit 1; }
        cp firmware/core/ak_rtsp-av100 "$out/"
        bash firmware/aux/build.sh >"$out/aux.log" 2>&1 || { tail -20 "$out/aux.log"; exit 1; }
        cp dist/aux/hbfeed dist/aux/osl dist/aux/aic_ota "$out/"
        if [ -n "$SOLAR_PARTS" ]; then
            "$ZIG" objcopy --strip-all firmware/core/ak_rtsp-av100 "$dir/ak_rtsp-av100.stripped"
            python3 firmware/board/av100/compose.py --partitions "$SOLAR_PARTS" --fsck "" \
                --ak-rtsp "$dir/ak_rtsp-av100.stripped" --out "$dir/app2" >"$out/solar.log" 2>&1 ||
                { tail -20 "$out/solar.log"; exit 1; }
            cp "$dir/app2/APP2.bin" "$out/"
        fi
    )
}

echo "repro_check: build A (umask 022, UTC, C)"
build "$WORK/A" 022 UTC C
sleep 2   # a different second for anything that reads the clock
echo "repro_check: build B (other directory, umask 002, UTC+14, C.UTF-8)"
mkdir -p "$WORK/B-a-longer-directory-name"
build "$WORK/B-a-longer-directory-name" 002 Pacific/Kiritimati C.UTF-8

fail=0
printf '\n%-36s %-18s %s\n' file sha256 result
for a in "$WORK/A/out"/* "$WORK/A/out/kit"/*.tar.xz; do
    [ -f "$a" ] || continue
    case "$a" in *.log) continue ;; esac
    rel=${a#"$WORK/A/out/"}
    b="$WORK/B-a-longer-directory-name/out/$rel"
    ha=$(sha256sum "$a" | cut -c1-16)
    if [ -f "$b" ] && cmp -s "$a" "$b"; then
        printf '%-36s %-18s identical\n' "$rel" "$ha"
    else
        printf '%-36s %-18s DIFFERS\n' "$rel" "$ha"; fail=1
    fi
done
if [ "$fail" = 0 ]; then
    echo "repro_check: reproducible (HEAD $(git -C "$ROOT" rev-parse --short HEAD))"
else
    echo "repro_check: NOT reproducible; rerun with --keep and compare A/out and B-*/out (e.g. with diffoscope)" >&2
fi
exit "$fail"
