#!/usr/bin/env bash
# installer/build-card.py on synthetic inputs: which files each card kind carries, what it refuses, the card image.
# The real stock APP cannot be in the repository: OPENLSC_TEST_INDOOR_STOCK makes a synthetic file one more accepted
# stock APP. The camera-side scripts are tested on fake flash by installer/dev/test_scripts.sh.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
BC=$REPO/installer/build-card.py
command -v python3 >/dev/null 2>&1 || { echo "skip: python3 not installed"; exit 0; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
PASS=0 FAIL=0
ok() { PASS=$((PASS + 1)); echo "ok   $1"; }
ko() { FAIL=$((FAIL + 1)); echo "FAIL $1"; }
check() { local d=$1; shift; if "$@"; then ok "$d"; else ko "$d"; fi; }

# synthetic inputs
mkdir -p "$W/in/fw"
printf 'fake setupd\n' >"$W/in/setupd"
printf 'fake hostapd\n' >"$W/in/hostapd"
printf 'fake flash_tool\n' >"$W/in/flash_tool"
head -c 5242880 /dev/urandom >"$W/in/fw/ak_rtsp_firmware_20260101_000000.squashfs"
head -c 5242880 /dev/urandom >"$W/in/stock.bin"
head -c 5242880 /dev/urandom >"$W/in/other.bin"
COMMON=(--setupd "$W/in/setupd" --hostapd "$W/in/hostapd")
bc() { OPENLSC_TEST_INDOOR_STOCK=$W/in/stock.bin python3 -I "$BC" "$@"; }
md5s=$(awk -F'"' '/^INDOOR2?_STOCK_APP_MD5 = / { print $2 }' "$BC")
# has_stocks FACTS: both pinned stock APP digests are in STOCK_MD5, each with its label
has_stocks() {
    local m
    [ "$(echo "$md5s" | wc -w)" = 2 ] || return 1
    for m in $md5s; do
        awk -F= -v m="$m" '$1 == "STOCK_MD5" && (" " $2 " ") ~ (" " m " ") { f = 1 } END { exit !f }' "$1" &&
            grep -q "^STOCK_$m=LSC 3215672" "$1" || return 1
    done
}

echo "== backup card"
mkdir "$W/b1"
check "--backup-only --dir builds" bc --dir "$W/b1" --backup-only "${COMMON[@]}"
F=$W/b1/installer/payload/indoor/facts
check "  indoor hook, maintenance flag, setupd, hostapd, scripts" bash -c "[ -f '$W/b1/hostapd' ] && [ -f '$W/b1/_ht_ap_mode.conf' ] && [ -f '$W/b1/OPENLSC_MAINTENANCE' ] && [ -f '$W/b1/installer/bin/setupd' ] && [ -f '$W/b1/installer/bin/hostapd' ] && [ -f '$W/b1/installer/scripts/backup-only.sh' ]"
check "  facts: CARD=backup, both pinned stock digests, no image, no features" bash -c "grep -qx CARD=backup '$F' && ! grep -q '^IMAGE_MD5=' '$F' && grep -qx 'features=' '$F'"
check "  facts: both pinned stock digests with their labels" has_stocks "$F"
check "  no image, no flash_tool, no solar hook or payload" bash -c "[ ! -e '$W/b1/installer/payload/indoor/app.squashfs' ] && [ ! -e '$W/b1/installer/payload/indoor/flash_tool' ] && [ ! -e '$W/b1/test_shell' ] && [ ! -e '$W/b1/installer/payload/solar' ]"
check "  SETUP.txt: backup only, the page, the network" bash -c "grep -q 'only makes a backup' '$W/b1/SETUP.txt' && grep -q 'http://172.14.10.1/' '$W/b1/SETUP.txt' && grep -q 'camera-setup-' '$W/b1/SETUP.txt'"
check "  no *.bin anywhere on the card" bash -c "[ -z \"\$(find '$W/b1' -name '*.bin')\" ]"
check "  MANIFEST lists every file" bash -c "cd '$W/b1' && [ \"\$(find . -type f ! -name MANIFEST.txt | wc -l)\" = \"\$(grep -c '^[0-9a-f]\{64\}  ' installer/MANIFEST.txt)\" ]"
if bc --dir "$W/b1" --backup-only "${COMMON[@]}" >"$W/b1x.log" 2>&1; then ko "a card that is not empty is refused"; else ok "a card that is not empty is refused"; fi
mkdir "$W/b2"
if bc --dir "$W/b2" --backup-only --indoor-stock "$W/in/stock.bin" "${COMMON[@]}" >"$W/b2.log" 2>&1; then ko "--backup-only with --indoor-stock refused"; else ok "--backup-only with --indoor-stock refused"; fi
check "  nothing written" bash -c "[ -z \"\$(ls -A '$W/b2')\" ]"

echo "== install card"
mkdir "$W/i0"
if bc --dir "$W/i0" --indoor-only --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" "${COMMON[@]}" >"$W/i0.log" 2>&1; then ko "install card without --indoor-stock refused"; else ok "install card without --indoor-stock refused"; fi
check "  message names --indoor-stock" grep -q -- '--indoor-stock is needed' "$W/i0.log"
mkdir "$W/i1"
check "--indoor-only install card builds" bc --dir "$W/i1" --indoor-only --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" "${COMMON[@]}"
F=$W/i1/installer/payload/indoor/facts
check "  facts: CARD=install, image, flash_tool, features, the test stock listed" bash -c "grep -qx CARD=install '$F' && grep -q '^IMAGE_MD5=' '$F' && grep -q '^FLASH_TOOL_MD5=' '$F' && grep -q '^features=wifi,' '$F' && grep -q '=test stock\$' '$F'"
check "  image and flash_tool on the card, no solar hook" bash -c "cmp -s '$W/in/fw/ak_rtsp_firmware_20260101_000000.squashfs' '$W/i1/installer/payload/indoor/app.squashfs' && [ -f '$W/i1/installer/payload/indoor/flash_tool' ] && [ ! -e '$W/i1/test_shell' ]"
check "  the stock APP itself is not on the card" bash -c "! find '$W/i1' -type f -exec cmp -s '$W/in/stock.bin' {} \\; -print | grep -q ."
check "  SETUP.txt: no solar address" bash -c "! grep -q 192.168.66.1 '$W/i1/SETUP.txt'"
mkdir "$W/i2"
if bc --dir "$W/i2" --indoor-only --indoor-stock "$W/in/other.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" "${COMMON[@]}" >"$W/i2.log" 2>&1; then ko "an unknown stock APP is refused"; else ok "an unknown stock APP is refused"; fi
check "  message: not a known stock APP" grep -q 'not a known stock APP' "$W/i2.log"
mkdir "$W/i3"
if bc --dir "$W/i3" --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" --solar-build "$W/nosolar" "${COMMON[@]}" >"$W/i3.log" 2>&1; then ko "both cameras without a solar build refused"; else ok "both cameras without a solar build refused"; fi
check "  message points to --indoor-only" grep -q -- '--indoor-only' "$W/i3.log"

echo "== card image"
if command -v mformat >/dev/null 2>&1 && command -v mcopy >/dev/null 2>&1 && command -v xz >/dev/null 2>&1; then
    check "--image --out writes the image and its .sha256" bc --image --out "$W/out/backup.img.xz" --backup-only "${COMMON[@]}"
    check "  .sha256 matches" bash -c "cd '$W/out' && [ \"\$(sha256sum backup.img.xz | cut -d' ' -f1)\" = \"\$(cut -d' ' -f1 backup.img.xz.sha256)\" ]"
    xz -dc "$W/out/backup.img.xz" >"$W/out/backup.img"
    check "  256 MiB image, FAT partition at 1 MiB holds SETUP.txt and the hooks" bash -c "[ \"\$(stat -c %s '$W/out/backup.img')\" = 268435456 ] && mdir -i '$W/out/backup.img@@1048576' -b ::/ | grep -q SETUP.txt && mdir -i '$W/out/backup.img@@1048576' -b ::/ | grep -q _ht_ap_mode.conf"
else
    echo "skip-part: no mtools/xz (the dev container has them)"
fi

echo
echo "installer_card_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
