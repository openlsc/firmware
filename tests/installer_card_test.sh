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
check "  SETUP.txt: no solar address" bash -c "! grep -q 'solar camera' '$W/i1/SETUP.txt'"
mkdir "$W/i2"
if bc --dir "$W/i2" --indoor-only --indoor-stock "$W/in/other.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" "${COMMON[@]}" >"$W/i2.log" 2>&1; then ko "an unknown stock APP is refused"; else ok "an unknown stock APP is refused"; fi
check "  message: not a known stock APP" grep -q 'not a known stock APP' "$W/i2.log"
mkdir "$W/i3"
if bc --dir "$W/i3" --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" --solar-build "$W/nosolar" "${COMMON[@]}" >"$W/i3.log" 2>&1; then ko "both cameras without a solar build refused"; else ok "both cameras without a solar build refused"; fi
check "  message points to --indoor-only" grep -q -- '--indoor-only' "$W/i3.log"

echo "== restore card"
# mkbackup DIR: an installer-card backup of the camera 02:00:00:5e:10:02 whose APP is the (test) stock APP
mkbackup() {
    mkdir -p "$1"
    local n=0 p
    for p in UBOOT:8 ENV:4 ENVBK:4 DTB:4 KERNEL:16 ROOTFS:16 CONFIG:8; do
        head -c $((${p##*:} * 1024)) /dev/urandom >"$1/mtd$n-${p%%:*}.bin"
        n=$((n + 1))
    done
    cp "$W/in/stock.bin" "$1/mtd7-APP.bin"
    (cd "$1" && md5sum mtd*.bin >MD5SUMS)
    printf '# flash backup\nmodel=indoor\nmac=02:00:00:5e:10:02\nmode=stock\n' >"$1/INFO.txt"
}
# A restore card needs no flash_tool: the default path does not exist in this test (none is built), and it still builds.
RS=(--flash-tool "$W/in/no-flash_tool" "${COMMON[@]}")
mkbackup "$W/bk/indoor-0200005e1002"
mkdir "$W/r1"
check "--restore-only builds (without a flash_tool)" bc --dir "$W/r1" --restore-only "$W/bk/indoor-0200005e1002" "${RS[@]}"
F=$W/r1/installer/payload/indoor/facts
# conf_fields FILE: the fields of ht_recover_fw.conf, one "name=value" per line (the layout U-Boot reads)
conf_fields() {
    python3 -I -c '
import struct, sys
d = open(sys.argv[1], "rb").read()
print("len=%d" % len(d))
magic, typ, ksz, rsz, usz, chk, bundle, ver = struct.unpack("<8sIIIII36s16s", d)
print("magic=%s" % magic.rstrip(b"\0").decode()); print("magicpad=%d" % (magic[5:] == b"\0" * 3))
print("type=%d" % typ); print("kernel=%d" % ksz); print("rootfs=%d" % rsz); print("usrfs=%d" % usz)
print("check=%d" % chk); print("bundle=%s" % bundle.hex()); print("version=%s" % ver.rstrip(b"\0").decode())
print("verpad=%d" % (ver[len(ver.rstrip(b"\0")):] == b"\0" * (16 - len(ver.rstrip(b"\0")))))
' "$1"
}
conf_fields "$W/r1/ht_recover_fw.conf" >"$W/r1.conf" 2>&1 || true
cf() { awk -F= -v k="$1" '$1 == k { print $2 }' "$W/r1.conf"; }
RV=$(awk -F= '$1 == "RECOVER_VERSION" { print $2 }' "$F")
check "  ht_recover_fw.conf: exactly 80 bytes, magic HT_FW (NUL padded)" bash -c "[ \"\$(stat -c %s '$W/r1/ht_recover_fw.conf')\" = 80 ] && [ '$(cf len)' = 80 ] && [ '$(cf magic)' = HT_FW ] && [ '$(cf magicpad)' = 1 ]"
check "  ht_recover_fw.conf: type 100 (APP only), kernel and rootfs sizes 0, usrfs size 5242880" bash -c "[ '$(cf type)' = 100 ] && [ '$(cf kernel)' = 0 ] && [ '$(cf rootfs)' = 0 ] && [ '$(cf usrfs)' = 5242880 ]"
check "  ht_recover_fw.conf: check bundle 0, bundle empty" bash -c "[ '$(cf check)' = 0 ] && [ '$(cf bundle)' = '$(printf '%072d' 0)' ]"
check "  ht_recover_fw.conf: version = RECOVER_VERSION (r + 10 hex digits, NUL padded)" bash -c "[ -n '$RV' ] && [ '$(cf version)' = '$RV' ] && [ '$(cf verpad)' = 1 ] && echo '$RV' | grep -Eqx 'r[0-9a-f]{10}'"
check "  usr.sqsh4 is the backup's APP, 5242880 bytes, md5 = RESTORE_MD5" bash -c "cmp -s '$W/in/stock.bin' '$W/r1/usr.sqsh4' && [ \"\$(stat -c %s '$W/r1/usr.sqsh4')\" = 5242880 ] && grep -qx \"RESTORE_MD5=\$(md5sum '$W/r1/usr.sqsh4' | cut -d' ' -f1)\" '$F'"
check "  facts: CARD=restore, RESTORE_MAC, no image, no flash_tool digest, no features" bash -c "grep -qx CARD=restore '$F' && grep -qx RESTORE_MAC=02:00:00:5e:10:02 '$F' && ! grep -q '^IMAGE_MD5=' '$F' && ! grep -q '^FLASH_TOOL_MD5=' '$F' && grep -qx 'features=' '$F'"
check "  facts: both pinned stock digests" has_stocks "$F"
check "  no kernel or system part: no uImage, no root.sqsh4" bash -c "[ -z \"\$(find '$W/r1' -name uImage -o -name root.sqsh4)\" ]"
check "  no backup folder on the card: no CONFIG, no other partition, no MD5SUMS, no INFO.txt" bash -c "[ ! -e '$W/r1/backup' ] && [ -z \"\$(find '$W/r1' -name 'mtd*' -o -name MD5SUMS -o -name INFO.txt)\" ] && ! find '$W/r1' -type f -exec cmp -s '$W/bk/indoor-0200005e1002/mtd6-CONFIG.bin' {} \\; -print | grep -q ."
check "  no flash_tool and no Linux-side restore script on the card" bash -c "[ -z \"\$(find '$W/r1' -name 'flash_tool*' -o -name 'restore*')\" ]"
check "  the APP is on the card once (usr.sqsh4 only)" bash -c "[ \"\$(find '$W/r1' -type f -exec cmp -s '$W/in/stock.bin' {} \\; -print | wc -l)\" = 1 ]"
check "  SETUP.txt: the camera, power-on, APP only, settings not restored, any camera, works once, UART" bash -c "grep -q 'MAC 02:00:00:5e:10:02' '$W/r1/SETUP.txt' && grep -q 'boot loader' '$W/r1/SETUP.txt' && grep -q 'settings (CONFIG) are not touched' '$W/r1/SETUP.txt' && grep -q 'whatever indoor camera' '$W/r1/SETUP.txt' && grep -q 'works once' '$W/r1/SETUP.txt' && grep -q 'flash-and-restore.md' '$W/r1/SETUP.txt' && grep -q 'http://172.14.10.1/' '$W/r1/SETUP.txt'"
check "  hooks and the page, no image, no solar, no *.bin at the root" bash -c "[ -f '$W/r1/hostapd' ] && [ -f '$W/r1/_ht_ap_mode.conf' ] && [ -f '$W/r1/OPENLSC_MAINTENANCE' ] && [ -f '$W/r1/installer/bin/setupd' ] && [ ! -e '$W/r1/installer/payload/indoor/app.squashfs' ] && [ ! -e '$W/r1/test_shell' ] && [ -z \"\$(find '$W/r1' -maxdepth 1 -name '*.bin')\" ]"
check "  MANIFEST lists every file" bash -c "cd '$W/r1' && [ \"\$(find . -type f ! -name MANIFEST.txt | wc -l)\" = \"\$(grep -c '^[0-9a-f]\{64\}  ' installer/MANIFEST.txt)\" ]"
mkdir "$W/r1b"
check "a second build of the same backup builds" bc --dir "$W/r1b" --restore-only "$W/bk/indoor-0200005e1002" "${RS[@]}"
RV2=$(awk -F= '$1 == "RECOVER_VERSION" { print $2 }' "$W/r1b/installer/payload/indoor/facts")
check "  two builds give different versions (a remade card is never skipped as the same version)" bash -c "[ -n '$RV2' ] && [ '$RV' != '$RV2' ] && ! cmp -s '$W/r1/ht_recover_fw.conf' '$W/r1b/ht_recover_fw.conf' && cmp -s '$W/r1/usr.sqsh4' '$W/r1b/usr.sqsh4'"
check "the install and backup cards carry no boot loader recovery files" bash -c "[ -z \"\$(find '$W/b1' '$W/i1' -name 'ht_recover_fw.conf' -o -name '*.sqsh4')\" ]"
cp -a "$W/bk/indoor-0200005e1002" "$W/bk/renamed"
mkdir "$W/r2"
check "a renamed folder with mac= in INFO.txt builds" bc --dir "$W/r2" --restore-only "$W/bk/renamed" "${RS[@]}"
# refused: refused NAME MESSAGE BACKUP_DIR
refused() {
    mkdir -p "$W/rx"
    rm -rf "${W:?}/rx/"*
    if bc --dir "$W/rx" --restore-only "$3" "${RS[@]}" >"$W/rx.log" 2>&1; then ko "$1"; else
        if grep -q -- "$2" "$W/rx.log" && [ -z "$(ls -A "$W/rx")" ]; then ok "$1"; else ko "$1 (message '$2', nothing written)"; cat "$W/rx.log"; fi
    fi
}
cp -a "$W/bk/indoor-0200005e1002" "$W/bk/nosums"; rm "$W/bk/nosums/MD5SUMS"
refused "restore: no MD5SUMS refused" "incomplete" "$W/bk/nosums"
cp -a "$W/bk/indoor-0200005e1002" "$W/bk/damaged"; printf 'x' | dd of="$W/bk/damaged/mtd6-CONFIG.bin" bs=1 seek=5 conv=notrunc 2>/dev/null
refused "restore: damaged file refused" "damaged or missing" "$W/bk/damaged"
mkbackup "$W/bk/other"; cp "$W/in/other.bin" "$W/bk/other/mtd7-APP.bin"; (cd "$W/bk/other" && md5sum mtd*.bin >MD5SUMS)
refused "restore: APP not a known stock refused" "not a known stock firmware" "$W/bk/other"
mkbackup "$W/bk/solar"; sed -i 's/^model=indoor/model=solar/' "$W/bk/solar/INFO.txt"
refused "restore: another model refused" "another camera model" "$W/bk/solar"
mkbackup "$W/bk/nomac"; rm "$W/bk/nomac/INFO.txt"
refused "restore: unknown camera (no INFO.txt, folder not indoor-<mac>) refused" "cannot tell which camera" "$W/bk/nomac"
mkbackup "$W/bk/seven"; rm "$W/bk/seven/mtd3-DTB.bin"; (cd "$W/bk/seven" && md5sum mtd*.bin >MD5SUMS)
refused "restore: 7 partitions refused" "8 partitions" "$W/bk/seven"
mkdir "$W/r3"
if bc --dir "$W/r3" --restore-only "$W/bk/indoor-0200005e1002" --indoor-stock "$W/in/stock.bin" "${RS[@]}" >"$W/r3.log" 2>&1; then ko "--restore-only with --indoor-stock refused"; else ok "--restore-only with --indoor-stock refused"; fi

echo "== card image"
if command -v mformat >/dev/null 2>&1 && command -v mcopy >/dev/null 2>&1 && command -v xz >/dev/null 2>&1; then
    check "--image --out writes the image and its .sha256" bc --image --out "$W/out/backup.img.xz" --backup-only "${COMMON[@]}"
    check "  .sha256 matches" bash -c "cd '$W/out' && [ \"\$(sha256sum backup.img.xz | cut -d' ' -f1)\" = \"\$(cut -d' ' -f1 backup.img.xz.sha256)\" ]"
    xz -dc "$W/out/backup.img.xz" >"$W/out/backup.img"
    check "  256 MiB image, FAT partition at 1 MiB holds SETUP.txt and the hooks" bash -c "[ \"\$(stat -c %s '$W/out/backup.img')\" = 268435456 ] && mdir -i '$W/out/backup.img@@1048576' -b ::/ | grep -q SETUP.txt && mdir -i '$W/out/backup.img@@1048576' -b ::/ | grep -q _ht_ap_mode.conf"
    check "--image builds a restore card" bc --image --out "$W/out/restore.img.xz" --restore-only "$W/bk/indoor-0200005e1002" "${RS[@]}"
    xz -dc "$W/out/restore.img.xz" >"$W/out/restore.img"
    mcopy -i "$W/out/restore.img@@1048576" ::/ht_recover_fw.conf ::/usr.sqsh4 "$W/out/" 2>/dev/null || true
    check "  the FAT root holds ht_recover_fw.conf (80 bytes, under that exact name) and usr.sqsh4 (the backup's APP)" bash -c "mdir -i '$W/out/restore.img@@1048576' -b ::/ | grep -qx '::/ht_recover_fw.conf' && [ \"\$(stat -c %s '$W/out/ht_recover_fw.conf')\" = 80 ] && cmp -s '$W/in/stock.bin' '$W/out/usr.sqsh4'"
else
    echo "skip-part: no mtools/xz (the dev container has them)"
fi

echo
echo "installer_card_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
