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
# The indoor model's stock APPs with both digests (kit/models/, format 2: app_md5 is field 9)
md5s=$(grep -vE '^(#|[a-z_]+=|$)' "$REPO/kit/models/lsc-indoor-1080p-ak3918.txt" | awk -F'|' '$9 != "-" { print $9 }')
# has_stocks FACTS: both registered stock APP digests (3215672.3 and .2) are in STOCK_MD5, each with its label
has_stocks() {
    local m
    [ "$(echo "$md5s" | wc -w)" = 2 ] || return 1
    for m in $md5s; do
        awk -F= -v m="$m" '$1 == "STOCK_MD5" && (" " $2 " ") ~ (" " m " ") { f = 1 } END { exit !f }' "$1" &&
            grep -q "^STOCK_$m=LSC Smart Indoor 1080p 3215672.[23], 6.2802." "$1" || return 1
    done
}
# in_stocks FACTS FILE: FILE's md5 is in STOCK_MD5
in_stocks() { awk -F= -v m="$(md5sum "$2" | cut -d' ' -f1)" '$1 == "STOCK_MD5" && (" " $2 " ") ~ (" " m " ") { f = 1 } END { exit !f }' "$1"; }

echo "== backup card"
mkdir "$W/b1"
check "--backup-only --dir builds" bc --dir "$W/b1" --backup-only "${COMMON[@]}"
F=$W/b1/installer/payload/indoor/facts
check "  indoor hook, maintenance flag, setupd, hostapd, scripts" bash -c "[ -f '$W/b1/hostapd' ] && [ -f '$W/b1/_ht_ap_mode.conf' ] && [ -f '$W/b1/OPENLSC_MAINTENANCE' ] && [ -f '$W/b1/installer/bin/setupd' ] && [ -f '$W/b1/installer/bin/hostapd' ] && [ -f '$W/b1/installer/scripts/backup-only.sh' ]"
check "  facts: CARD=backup, both pinned stock digests, no image, no features" bash -c "grep -qx CARD=backup '$F' && ! grep -q '^IMAGE_MD5=' '$F' && grep -qx 'features=' '$F'"
check "  facts: every registered stock digest with its label" has_stocks "$F"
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
outdoor=$(grep -vE '^(#|[a-z_]+=|$)' "$REPO/kit/models/lsc-outdoor-2k-ak3918.txt" | awk -F'|' '$9 != "-" { print $9 }')
check "  no stock APP of the outdoor 2K (LSC 3225728) in it, but in a backup card" bash -c "
    [ -n '$outdoor' ] && ! grep -q '$outdoor' '$F' && grep -q '^STOCK_$outdoor=LSC Smart Connect Outdoor 2K 3225728, 6.2023.79.159\$' '$W/b1/installer/payload/indoor/facts'"
mkdir "$W/i2"
if bc --dir "$W/i2" --indoor-only --indoor-stock "$W/in/other.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" "${COMMON[@]}" >"$W/i2.log" 2>&1; then ko "an unknown stock APP is refused"; else ok "an unknown stock APP is refused"; fi
check "  message: not a known stock APP" grep -q 'not a known stock APP' "$W/i2.log"
check "  install facts: the indoor model's registered stock APPs" has_stocks "$W/i1/installer/payload/indoor/facts"

echo "== one model per card (kit/models/: a card writes only over the stock APPs of its backup's model)"
# A second model in a copy of the registry, whose stock APP is other.bin.
mkdir -p "$W/models"
cp "$REPO/kit/models/lsc-indoor-1080p-ak3918.txt" "$W/models/"
{
    printf 'supported_hardware_format=2\nmodel=test-outdoor-2k-ak3918\n'
    printf 'untested|Test Outdoor 2K (board X)|AK3918AV130|-|-|-|%s|-|%s|1.2.3\n' \
        "$(sha256sum "$W/in/other.bin" | cut -d' ' -f1)" "$(md5sum "$W/in/other.bin" | cut -d' ' -f1)"
} >"$W/models/test-outdoor-2k-ak3918.txt"
bcm() { OPENLSC_TEST_MODELS_DIR=$W/models bc "$@"; }
mkdir "$W/m1" "$W/m2" "$W/m3"
check "a card from the second model's stock APP builds" bcm --dir "$W/m1" --indoor-only --indoor-stock "$W/in/other.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" "${COMMON[@]}"
F=$W/m1/installer/payload/indoor/facts
check "  it lists that model's stock APP, labelled, and nothing of the indoor model" bash -c "
    grep -q '=Test Outdoor 2K, 1.2.3\$' '$F' && [ \"\$(sed -n 's/^STOCK_MD5=//p' '$F' | wc -w)\" = 1 ]"
check "  the indoor stock APP is not in it" bash -c "! grep -q \"\$(md5sum '$W/in/stock.bin' | cut -d' ' -f1)\" '$F'"
check "a card from the indoor stock APP builds with the same registry" bcm --dir "$W/m2" --indoor-only --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/fw" --flash-tool "$W/in/flash_tool" "${COMMON[@]}"
check "  it does not list the second model's stock APP" bash -c "! grep -q \"\$(md5sum '$W/in/other.bin' | cut -d' ' -f1)\" '$W/m2/installer/payload/indoor/facts'"
check "a backup card lists the stock APPs of every model" bcm --dir "$W/m3" --backup-only "${COMMON[@]}"
check "  both models in its facts" bash -c "grep -q 'Test Outdoor 2K' '$W/m3/installer/payload/indoor/facts' && grep -q 'LSC Smart Indoor 1080p 3215672.3' '$W/m3/installer/payload/indoor/facts'"
for field in 7 9; do
    awk -F'|' -v field="$field" 'BEGIN { OFS="|"; print "supported_hardware_format=2"; print "model=bad" }
        /^validated\|/ { if (field == 7) $9 = "-"; else $7 = "-"; print; exit }' "$W/models/lsc-indoor-1080p-ak3918.txt" >"$W/models/bad.txt"
    if bcm --dir "$W/dup$field" --backup-only "${COMMON[@]}" >"$W/dup.log" 2>&1; then ko "duplicate digest $field"; else
        check "reject duplicate stock digest in field $field" grep -q 'duplicate APP' "$W/dup.log"
    fi
done
printf 'supported_hardware_format=2\nmodel=bad\nuntested|old format|x|-|-|-|-|-\n' >"$W/models/bad.txt"
mkdir "$W/m4"
if bcm --dir "$W/m4" --backup-only "${COMMON[@]}" >"$W/m4.log" 2>&1; then ko "a record without the 10 fields refused"; else ok "a record without the 10 fields refused"; fi
check "  message names the file" grep -q 'bad.txt: a record has 8 fields, format 2 has 10' "$W/m4.log"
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
check "  facts: every registered stock digest" has_stocks "$F"
check "  no kernel or system part: no uImage, no root.sqsh4" bash -c "[ -z \"\$(find '$W/r1' -name uImage -o -name root.sqsh4)\" ]"
check "  no backup folder on the card: no CONFIG, no other partition, no MD5SUMS, no INFO.txt" bash -c "[ ! -e '$W/r1/backup' ] && [ -z \"\$(find '$W/r1' -name 'mtd*' -o -name MD5SUMS -o -name INFO.txt)\" ] && ! find '$W/r1' -type f -exec cmp -s '$W/bk/indoor-0200005e1002/mtd6-CONFIG.bin' {} \\; -print | grep -q ."
check "  no flash_tool and no Linux-side restore script on the card" bash -c "[ -z \"\$(find '$W/r1' -name 'flash_tool*' -o -name 'restore*')\" ]"
check "  the APP is on the card once (usr.sqsh4 only)" bash -c "[ \"\$(find '$W/r1' -type f -exec cmp -s '$W/in/stock.bin' {} \\; -print | wc -l)\" = 1 ]"
check "  SETUP.txt: the camera, power-on, APP only, settings not restored, any camera, works once, UART" bash -c "grep -q 'MAC 02:00:00:5e:10:02' '$W/r1/SETUP.txt' && grep -q 'boot loader' '$W/r1/SETUP.txt' && grep -q 'settings (CONFIG) are not touched' '$W/r1/SETUP.txt' && grep -q 'whatever camera with this boot loader' '$W/r1/SETUP.txt' && grep -q 'works once' '$W/r1/SETUP.txt' && grep -q 'flash-and-restore.md' '$W/r1/SETUP.txt' && grep -q 'http://172.14.10.1/' '$W/r1/SETUP.txt'"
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

echo "== update card"
mkdir "$W/up1"
# An update card needs no flash_tool, setupd or hostapd: none of them exists here, and it still builds.
UP=(--flash-tool "$W/in/no-flash_tool" --setupd "$W/in/no-setupd" --hostapd "$W/in/no-hostapd")
check "--update-only builds (without flash_tool, setupd, hostapd)" bc --dir "$W/up1" --update-only --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/fw" "${UP[@]}"
conf_fields "$W/up1/ht_recover_fw.conf" >"$W/r1.conf" 2>&1 || true
UV=$(cf version)
check "  ht_recover_fw.conf: 80 bytes, HT_FW, type 100, sizes 0/0/5242880, check 0" bash -c "[ '$(cf len)' = 80 ] && [ '$(cf magic)' = HT_FW ] && [ '$(cf type)' = 100 ] && [ '$(cf kernel)' = 0 ] && [ '$(cf rootfs)' = 0 ] && [ '$(cf usrfs)' = 5242880 ] && [ '$(cf check)' = 0 ]"
check "  version u + 10 hex digits, NUL padded" bash -c "echo '$UV' | grep -Eqx 'u[0-9a-f]{10}' && [ '$(cf verpad)' = 1 ]"
check "  usr.sqsh4 is the image, byte for byte" cmp -s "$W/in/fw/ak_rtsp_firmware_20260101_000000.squashfs" "$W/up1/usr.sqsh4"
check "  nothing that runs on the camera: no hooks, no maintenance flag, no setup page, no flash_tool, no facts" bash -c "[ -z \"\$(find '$W/up1' -name hostapd -o -name '_ht_ap_mode.conf' -o -name '*_MAINTENANCE' -o -name setupd -o -name 'flash_tool*' -o -name facts -o -name '*.sh' -o -name test_shell)\" ]"
check "  exactly: ht_recover_fw.conf, usr.sqsh4, SETUP.txt, installer/MANIFEST.txt" bash -c "[ \"\$(cd '$W/up1' && find . -type f | sort | tr '\n' ' ')\" = './SETUP.txt ./ht_recover_fw.conf ./installer/MANIFEST.txt ./usr.sqsh4 ' ]"
check "  the stock APP itself is not on the card" bash -c "! find '$W/up1' -type f -exec cmp -s '$W/in/stock.bin' {} \\; -print | grep -q ."
check "  SETUP.txt: OpenLSC only, settings kept, any camera, works once, restore card, never share" bash -c "grep -q 'already runs OpenLSC' '$W/up1/SETUP.txt' && grep -q 'are not touched' '$W/up1/SETUP.txt' && grep -q 'whatever camera with this boot loader' '$W/up1/SETUP.txt' && grep -q 'works once' '$W/up1/SETUP.txt' && grep -q 'flash-and-restore.md' '$W/up1/SETUP.txt' && grep -q 'never share it' '$W/up1/SETUP.txt' && grep -q '$UV' '$W/up1/SETUP.txt'"
check "  MANIFEST: the image's md5, the version, every file" bash -c "grep -q \"md5 \$(md5sum '$W/up1/usr.sqsh4' | cut -d' ' -f1)\" '$W/up1/installer/MANIFEST.txt' && grep -q '$UV' '$W/up1/installer/MANIFEST.txt' && [ \"\$(grep -c '^[0-9a-f]\{64\}  ' '$W/up1/installer/MANIFEST.txt')\" = 3 ]"
mkdir "$W/up2"
check "a second update card builds" bc --dir "$W/up2" --update-only --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/fw" "${UP[@]}"
check "  with another version, the same image" bash -c "! cmp -s '$W/up1/ht_recover_fw.conf' '$W/up2/ht_recover_fw.conf' && cmp -s '$W/up1/usr.sqsh4' '$W/up2/usr.sqsh4'"
mkdir "$W/up3"
if bc --dir "$W/up3" --update-only --indoor-stock "$W/in/other.bin" --indoor-build "$W/in/fw" "${UP[@]}" >"$W/up3.log" 2>&1; then ko "update: an unknown stock APP is refused"; else ok "update: an unknown stock APP is refused"; fi
check "  message: not a known stock APP, nothing written" bash -c "grep -q 'not a known stock APP' '$W/up3.log' && [ -z \"\$(ls -A '$W/up3')\" ]"
mkdir "$W/up4"
if bc --dir "$W/up4" --update-only --indoor-build "$W/in/fw" "${UP[@]}" >"$W/up4.log" 2>&1; then ko "update without --indoor-stock refused"; else ok "update without --indoor-stock refused"; fi
mkdir -p "$W/in/short" "$W/up5"; head -c 5000000 /dev/urandom >"$W/in/short/ak_rtsp_firmware_20260101_000000.squashfs"
if bc --dir "$W/up5" --update-only --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/short" "${UP[@]}" >"$W/up5.log" 2>&1; then ko "update: an image that is not 5242880 bytes is refused"; else ok "update: an image that is not 5242880 bytes is refused"; fi
mkdir "$W/up6"
if bc --dir "$W/up6" --update-only --restore-only "$W/bk/indoor-0200005e1002" --indoor-build "$W/in/fw" "${UP[@]}" >"$W/up6.log" 2>&1; then ko "--update-only with --restore-only refused"; else ok "--update-only with --restore-only refused"; fi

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
    check "--image builds an update card" bc --image --out "$W/out/update.img.xz" --update-only --indoor-stock "$W/in/stock.bin" --indoor-build "$W/in/fw" "${UP[@]}"
    xz -dc "$W/out/update.img.xz" >"$W/out/update.img"
    mkdir -p "$W/out/u"; mcopy -i "$W/out/update.img@@1048576" ::/ht_recover_fw.conf ::/usr.sqsh4 "$W/out/u/" 2>/dev/null || true
    check "  the FAT root holds ht_recover_fw.conf and usr.sqsh4 (the image), no hook" bash -c "mdir -i '$W/out/update.img@@1048576' -b ::/ | grep -qx '::/ht_recover_fw.conf' && ! mdir -i '$W/out/update.img@@1048576' -b ::/ | grep -q -e hostapd -e _ht_ap_mode && cmp -s '$W/in/fw/ak_rtsp_firmware_20260101_000000.squashfs' '$W/out/u/usr.sqsh4'"
else
    echo "skip-part: no mtools/xz (the dev container has them)"
fi

echo
echo "installer_card_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
