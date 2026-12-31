#!/usr/bin/env bash
# End-to-end test of firmware/board/av130/build_firmware.sh on the synthetic fixture,
# with stub ak_rtsp / camera-relay binaries. Nothing here touches hardware,
# the repository tree, or a real APP dump. Sizes in the reports are fixture
# sizes, NOT representative of the real free space.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
BUILD=$REPO/firmware/board/av130/build_firmware.sh
FIXTURE_SRC=$REPO/tests/fixtures/app_fake
TARGET=5242880

# shellcheck source=tools/lib/host.sh
. "$REPO/tools/lib/host.sh"

for t in mksquashfs unsquashfs sha256sum; do
    command -v "$t" >/dev/null || { echo "missing tool: $t"; exit 1; }
done

WORK=$(mktemp -d)
unset OPENLSC_OTA_PUB OPENLSC_OTA_NEXT_PUB     # the caller's own key must not leak in
# The repository tracks no symlink: build the fixture's lib/libfake.so link in a throw-away copy.
FIXTURE=$WORK/app_fake
cp -a "$FIXTURE_SRC" "$FIXTURE"
mkdir -p "$FIXTURE/modules"
printf 'stub driver\n' >"$FIXTURE/modules/sensor_gc20c3.ko"
ln -s libfake.so.1 "$FIXTURE/lib/libfake.so"
trap '[ -n "${KEEP:-}" ] || rm -rf "$WORK"' EXIT
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
check() {
    local d=$1
    shift
    if "$@"; then ok "$d"; else ko "$d"; fi
}

# Stub binaries (text, so nothing binary is stored in the repository).
mkdir -p "$WORK/stub"
printf '#!/bin/sh\n# OPENLSC_SENSORS=sensor_gc20c3\necho stub ak_rtsp\n' >"$WORK/stub/ak_rtsp"
mkdir -p "$WORK/stub/relay"
printf '#!/bin/sh\necho stub camera-relay\n' >"$WORK/stub/relay/camera-relay"
printf '#!/bin/sh\necho stub flash_tool\n' >"$WORK/stub/flash_tool"
printf '#!/bin/sh\necho stub openlsc-verify\n' >"$WORK/stub/openlsc-verify"
chmod 755 "$WORK/stub/flash_tool" "$WORK/stub/openlsc-verify"
printf 'Mbed TLS stub licence\n' >"$WORK/stub/relay/LICENSE.mbedtls"
chmod 755 "$WORK/stub/ak_rtsp" "$WORK/stub/relay/camera-relay"
# Stub licence sources (the real build copies the pinned ones).
mkdir -p "$WORK/stub/smol/build/_deps"
printf 'smolrtsp stub licence\n' >"$WORK/stub/smol/LICENSE"
for d in slice99 metalang99 datatype99 interface99; do
    mkdir -p "$WORK/stub/smol/build/_deps/$d-src"
    printf '%s stub licence\n' "$d" >"$WORK/stub/smol/build/_deps/$d-src/LICENSE"
done
printf 'musl stub copyright\n' >"$WORK/stub/COPYRIGHT"
printf 'zig stub licence\n' >"$WORK/stub/ZIGLICENSE"
export AK_RTSP_BIN=$WORK/stub/ak_rtsp CAMERA_RELAY_BIN=$WORK/stub/relay/camera-relay FLASH_TOOL_BIN=$WORK/stub/flash_tool OPENLSC_VERIFY_BIN=$WORK/stub/openlsc-verify
# The stubs are not ARM ELF files: skip the time64 machine code gate (section 5b tests it).
export OPENLSC_ALLOW_UNCHECKED_TIME64=1
export SMOLRTSP_DIR=$WORK/stub/smol MUSL_COPYRIGHT=$WORK/stub/COPYRIGHT ZIG_LICENSE=$WORK/stub/ZIGLICENSE

# run_build <outdir> [VAR=val ...]: build from another cwd, as the flasher does.
run_build() {
    local out=$1
    shift
    mkdir -p "$out"
    (cd "$WORK" && env APP_EXTRACTED="${APP:-$FIXTURE}" FW_DIR="$out" "$@" bash "$BUILD") >"$out.log" 2>&1
}

# with_app <tree> <outdir> [VAR=val ...]: like run_build with another APP tree.
with_app() { APP=$1 run_build "${@:2}"; }

echo "== 1. nominal build (xz, the default)"
O=$WORK/o1
check "build exits 0" run_build "$O" SOURCE_DATE_EPOCH=1700000000
IMG=$(find "$O" -maxdepth 1 -name 'ak_rtsp_firmware_*.squashfs' | head -1)
check "image found by flasher pattern" test -n "$IMG"
check "image is exactly $TARGET bytes" test "$(stat -c %s "$IMG")" = "$TARGET"
check "name matches ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs" bash -c "basename '$IMG' | grep -Eq '^ak_rtsp_firmware_[0-9]{8}_[0-9]{6}\.squashfs\$'"
check "sha256 file valid" bash -c "cd '$O' && sha256sum -c '$(basename "$IMG").sha256' >/dev/null"
check "unsquashfs -s: xz" bash -c "unsquashfs -s '$IMG' | grep -qi '^Compression xz'"
check "xz default: no BCJ filter (like stock)" bash -c "! unsquashfs -s '$IMG' | grep -qi 'filter'"
check "unsquashfs -s: block 131072" bash -c "unsquashfs -s '$IMG' | grep -q '^Block size 131072'"
check "report says fixture/free space" grep -q 'free in mtd7' "$O/build_report.txt"
echo "--- resource report (fixture; not representative of the real APP) ---"
cat "$O/build_report.txt"
echo "---"
unsquashfs -no-xattrs -d "$WORK/x1" "$IMG" >/dev/null 2>&1 || true
X=$WORK/x1
check "bin/anyka_ipc removed" test ! -e "$X/bin/anyka_ipc"
check "bin/ak_rtsp present, 755" test "$(stat -c %a "$X/bin/ak_rtsp")" = 755
check "sbin/openlsc_rtsp_auth.sh 755" test "$(stat -c %a "$X/sbin/openlsc_rtsp_auth.sh")" = 755
check "sbin/openlsc_hostname.sh 755" test "$(stat -c %a "$X/sbin/openlsc_hostname.sh")" = 755
check "sbin/openlsc_debug.sh 755" test "$(stat -c %a "$X/sbin/openlsc_debug.sh")" = 755
check "sbin/openlsc_net.sh 755" test "$(stat -c %a "$X/sbin/openlsc_net.sh")" = 755
check "sbin/openlsc_ntp.sh 755" test "$(stat -c %a "$X/sbin/openlsc_ntp.sh")" = 755
check "sbin/openlsc_mqtt.sh 755" test "$(stat -c %a "$X/sbin/openlsc_mqtt.sh")" = 755
check "sbin/openlsc_relay.sh 755" test "$(stat -c %a "$X/sbin/openlsc_relay.sh")" = 755
check "bin/camera-relay present, 755" test "$(stat -c %a "$X/bin/camera-relay")" = 755
check "bin/openlsc-ota 755" test "$(stat -c %a "$X/bin/openlsc-ota")" = 755
check "bin/flash_tool and bin/openlsc-verify 755" test "$(stat -c %a "$X/bin/flash_tool")$(stat -c %a "$X/bin/openlsc-verify")" = 755755
check "no network update key by default (no local/openlsc/keys)" test ! -e "$X/local/openlsc/keys"
check "  ... and the report says network updates are off" grep -q '^network update key: none' "$O/build_report.txt"
# the builder's own key (--ota-pub, here through OPENLSC_OTA_PUB) and a next key
printf '%064d\n' 1 | tr 0 a >"$WORK/own.pub"
printf '%064d\n' 2 | tr 0 b >"$WORK/next.pub"
check "build with OPENLSC_OTA_PUB and OPENLSC_OTA_NEXT_PUB exits 0" run_build "$WORK/ok1" SOURCE_DATE_EPOCH=1700000000 OPENLSC_OTA_PUB="$WORK/own.pub" OPENLSC_OTA_NEXT_PUB="$WORK/next.pub"
unsquashfs -no-xattrs -d "$WORK/xk1" "$(find "$WORK/ok1" -maxdepth 1 -name 'ak_rtsp_firmware_*.squashfs' | head -1)" >/dev/null 2>&1 || true
check "  the given key at local/openlsc/keys/release.pub, 644" bash -c "cmp -s '$WORK/xk1/local/openlsc/keys/release.pub' '$WORK/own.pub' && [ \$(stat -c %a '$WORK/xk1/local/openlsc/keys/release.pub') = 644 ]"
check "  the next key at local/openlsc/keys/release.next.pub" cmp -s "$WORK/xk1/local/openlsc/keys/release.next.pub" "$WORK/next.pub"
check "  the project key is not in the image" bash -c "! grep -rqF \"\$(head -c 64 '$REPO/keys/release-ed25519.pub')\" '$WORK/xk1/local/openlsc/keys'"
check "  the report names the key" grep -q "^network update key: $(head -c 64 "$WORK/own.pub") (next: " "$WORK/ok1/build_report.txt"
printf 'not a key\n' >"$WORK/bad.pub"
check "a file that is not a public key is refused" bash -c "! (cd '$WORK' && env APP_EXTRACTED='$FIXTURE' FW_DIR='$WORK/ok2' bash '$BUILD' --ota-pub '$WORK/bad.pub' >'$WORK/ok2.log' 2>&1) && grep -q 'is not a public key' '$WORK/ok2.log'"
# the secret key has the same 64 hex digits: told apart by its name (.key) and its mode (0600, as openlsc-sign keygen makes it)
key_refused() {   # key_refused FILE LOG: the build stops, names the secret key, and never prints the file's content
    ! (cd "$WORK" && env APP_EXTRACTED="$FIXTURE" FW_DIR="$WORK/$2" bash "$BUILD" --ota-pub "$1" >"$WORK/$2.log" 2>&1) &&
        grep -q 'looks like the SECRET key' "$WORK/$2.log" && ! grep -qF "$(head -c 64 "$1")" "$WORK/$2.log" && [ ! -e "$WORK/$2/app_patched" ]
}
printf '%064d\n' 3 | tr 0 d >"$WORK/own.key"; chmod 600 "$WORK/own.key"
check "the secret key as keygen writes it (.key, 0600) is refused, not printed, nothing built" key_refused "$WORK/own.key" ok4
cp "$WORK/own.pub" "$WORK/quiet.pub"; chmod 600 "$WORK/quiet.pub"
check "a key file only its owner can read is refused (mode alone)" key_refused "$WORK/quiet.pub" ok5
cp "$WORK/own.pub" "$WORK/loud.key"; chmod 644 "$WORK/loud.key"
check "a key file named .key is refused (name alone)" key_refused "$WORK/loud.key" ok6
check "--ota-next-pub without --ota-pub is refused" bash -c "! (cd '$WORK' && env APP_EXTRACTED='$FIXTURE' FW_DIR='$WORK/ok3' bash '$BUILD' --ota-next-pub '$WORK/next.pub' >'$WORK/ok3.log' 2>&1) && grep -q 'needs --ota-pub' '$WORK/ok3.log'"
check "MANIFEST has openlsc_verify_sha256" grep -q '^openlsc_verify_sha256=' "$X/local/openlsc/MANIFEST.txt"
check "MANIFEST has camera_relay_sha256" grep -q '^camera_relay_sha256=' "$X/local/openlsc/MANIFEST.txt"
check "wrapper starts openlsc_relay.sh" grep -q 'openlsc_relay.sh start' "$X/sbin/ak_rtsp_wrapper.sh"
check "drop_caches.sh slowed to 60 s, still valid, mode kept" bash -c "grep -q '^[[:space:]]*sleep 60\$' '$X/sbin/drop_caches.sh' && ! grep -q 'sleep 5\$' '$X/sbin/drop_caches.sh' && sh -n '$X/sbin/drop_caches.sh' && test \"\$(stat -c %a '$X/sbin/drop_caches.sh')\" = 755"
check "main.sh runs the kernel log filter with klogd as fallback, still valid, mode kept" bash -c "grep -q '^{ _k=0; while .*/usr/bin/ak_rtsp klog; .*-ge 128.*klogd -n; } & #' '$X/sbin/main.sh' && ! grep -q '^klogd -n &' '$X/sbin/main.sh' && grep -q '^syslogd ' '$X/sbin/main.sh' && sh -n '$X/sbin/main.sh' && test \"\$(stat -c %a '$X/sbin/main.sh')\" = 755"
check "ethernet.sh: DHCP hostname patched, valid shell" bash -c "grep -q 'openlsc_hostname.sh show' '$X/sbin/ethernet.sh' && ! grep -q IPCamera '$X/sbin/ethernet.sh' && sh -n '$X/sbin/ethernet.sh'"
check "sbin/ak_rtsp_wrapper.sh 755" test "$(stat -c %a "$X/sbin/ak_rtsp_wrapper.sh")" = 755
for l in mbedtls musl smolrtsp slice99 metalang99 datatype99 interface99; do
    check "LICENSE.$l shipped, 644, listed in MANIFEST" bash -c "[ -s '$X/local/openlsc/LICENSE.$l' ] && [ \$(stat -c %a '$X/local/openlsc/LICENSE.$l') = 644 ] && grep -q '^licence: LICENSE.$l ' '$X/local/openlsc/MANIFEST.txt'"
done
check "LICENSE.zig shipped, 644, listed in MANIFEST" bash -c "[ -s '$X/local/openlsc/LICENSE.zig' ] && [ \$(stat -c %a '$X/local/openlsc/LICENSE.zig') = 644 ] && grep -q '^licence: LICENSE.zig ' '$X/local/openlsc/MANIFEST.txt'"
check "LICENSE.openlsc is the repo LICENSE" cmp -s "$REPO/LICENSE" "$X/local/openlsc/LICENSE.openlsc"
check "THIRD_PARTY_NOTICES.md shipped (flasher MIT notice)" cmp -s "$REPO/THIRD_PARTY_NOTICES.md" "$X/local/openlsc/THIRD_PARTY_NOTICES.md"
if run_build "$WORK/o_nozig" ZIG_LICENSE="$WORK/nonexistent"; then ko "build fails without Zig LICENSE"; else ok "build fails without Zig LICENSE"; fi
if run_build "$WORK/o_nomusl" MUSL_COPYRIGHT="$WORK/nonexistent"; then ko "build fails without musl COPYRIGHT"; else ok "build fails without musl COPYRIGHT"; fi
if run_build "$WORK/o_nosmol" SMOLRTSP_DIR="$WORK/nonexistent"; then ko "build fails without SmolRTSP licences"; else ok "build fails without SmolRTSP licences"; fi
check "MANIFEST has ak_rtsp sha256" grep -q "^ak_rtsp_sha256=$(sha256sum "$WORK/stub/ak_rtsp" | cut -d' ' -f1)" "$X/local/openlsc/MANIFEST.txt"
check "fixture symlink preserved" test "$(readlink "$X/lib/libfake.so")" = libfake.so.1
check "ini has a single ak_rtsp_wrapper.sh entry" bash -c "[ \$(grep -c '^\[process_' '$X/local/_ht_process.ini') = 1 ] && grep -q 'ak_rtsp_wrapper.sh' '$X/local/_ht_process.ini'"
check "service.sh: no active telnetd/ftpd launch" bash -c "! grep -v '^[[:space:]]*:[[:space:]]*# OPENLSC-DISABLED' '$X/sbin/service.sh' | grep -vE '^[[:space:]]*#' | grep -Eq 'telnetd|ftpd'"
check "service.sh: disabled markers present" grep -q 'OPENLSC-DISABLED:' "$X/sbin/service.sh"
check "service.sh: valid shell" sh -n "$X/sbin/service.sh"
check "service.sh: SD hook guarded" grep -q 'OPENLSC_MAINTENANCE' "$X/sbin/service.sh"
check "service.sh: card hook intact" sh "$REPO/firmware/board/av130/check_card_hook.sh" "$X"
check "report: card hook" grep -q '^card hook: *intact' "$O/build_report.txt"
check "image passes the no-remote-shell gate" sh "$REPO/firmware/board/av130/check_no_remote_shell.sh" "$X"
check "report: no remote shell" grep -q '^remote shell: *none' "$O/build_report.txt"
check "report: unsigned" grep -q '^signature: *none' "$O/build_report.txt"
check "signature trailer area is erased" bash -c "[ \"\$(tail -c 4096 '$IMG' | LC_ALL=C tr -d '\\377' | wc -c)\" -eq 0 ]"
check "no private key / host key in image" bash -c "! grep -rlE 'PRIVATE KEY' '$X' && [ -z \"\$(find '$X' -name '*_host_key*' -o -name 'authorized_keys*')\" ]"
check "fixture tree not modified" test ! -e "$FIXTURE/sbin/ak_rtsp_wrapper.sh"
check "no temp dirs left in /tmp by the build" bash -c "! ls /tmp/rt_check >/dev/null 2>&1"

echo "== 2. reproducible content"
run_build "$WORK/o2" SOURCE_DATE_EPOCH=1700000000 || true
s1=$(grep '^squashfs sha256' "$O/build_report.txt" | awk '{print $3}')
s2=$(grep '^squashfs sha256' "$WORK/o2/build_report.txt" | awk '{print $3}')
check "same SOURCE_DATE_EPOCH -> same squashfs sha256" test -n "$s1" -a "$s1" = "$s2"

echo "== 3. gzip (opt-in)"
check "gzip build exits 0" run_build "$WORK/o3" OPENLSC_SQUASHFS_COMP=gzip
IMGX=$(find "$WORK/o3" -name 'ak_rtsp_firmware_*.squashfs' | head -1)
check "gzip image is exactly $TARGET bytes" test "$(stat -c %s "$IMGX")" = "$TARGET"
check "gzip recorded" bash -c "unsquashfs -s '$IMGX' | grep -qi '^Compression gzip'"

echo "== 4. size guard (oversize, nothing padded)"
cp -a "$FIXTURE" "$WORK/big"
head -c 5500000 /dev/urandom >"$WORK/big/lib/blob.bin"
if APP=$WORK/big run_build "$WORK/o4"; then ko "oversize image refused"; else ok "oversize image refused"; fi
check "oversize: message" grep -q 'larger than' "$WORK/o4.log"
check "oversize: counts the signature trailer" grep -q 'signature trailer' "$WORK/o4.log"
check "oversize: no padded image written" test -z "$(find "$WORK/o4" -name 'ak_rtsp_firmware_*' | head -1)"
head -c 5150000 /dev/urandom >"$WORK/big/lib/blob.bin"
if APP=$WORK/big run_build "$WORK/o4b"; then ko "tight image (< 1 block free) refused"; else ok "tight image (< 1 block free) refused"; fi
check "tight accepted with OPENLSC_ALLOW_TIGHT=1" with_app "$WORK/big" "$WORK/o4c" OPENLSC_ALLOW_TIGHT=1

echo "== 5. refusals"
mkdir -p "$WORK/nosbin"
cp -a "$FIXTURE/bin" "$FIXTURE/local" "$WORK/nosbin/"
if APP=$WORK/nosbin run_build "$WORK/o5a"; then ko "tree without sbin/ refused"; else ok "tree without sbin/ refused"; fi
cp -a "$FIXTURE" "$WORK/key"
printf -- '-----BEGIN OPENSSH PRIVATE KEY-----\nxx\n-----END OPENSSH PRIVATE KEY-----\n' >"$WORK/key/lib/oops.txt"
if APP=$WORK/key run_build "$WORK/o5b"; then ko "planted private key refused"; else ok "planted private key refused"; fi
check "private key: message" grep -q 'private key' "$WORK/o5b.log"
cp -a "$FIXTURE" "$WORK/binkey"
printf 'xx-----BEGIN RSA PRIVATE KEY-----\000\001\002' >"$WORK/binkey/lib/libstring.so"
check "marker inside a binary (e.g. stock wpa_supplicant) is not a key" with_app "$WORK/binkey" "$WORK/o5d"
if AK_RTSP_BIN=$WORK/nonexistent run_build "$WORK/o5c"; then ko "missing ak_rtsp refused"; else ok "missing ak_rtsp refused"; fi
check "missing ak_rtsp: clear message" grep -q 'ak_rtsp binary not found' "$WORK/o5c.log"

echo "== 5a. image sensor: the stock APP's sensor driver must be one ak_rtsp knows (firmware/core/sensor.h)"
check "the report names the driver" grep -q '^image sensor: *sensor_gc20c3 (supported)' "$WORK/o1/build_report.txt"
cp -a "$FIXTURE" "$WORK/other"
mv "$WORK/other/modules/sensor_gc20c3.ko" "$WORK/saved.ko"
if with_app "$WORK/other" "$WORK/o5s1"; then ko "missing sensor driver refused"; else ok "missing sensor driver refused"; fi
check "missing driver diagnostic" grep -q '0 sensor drivers' "$WORK/o5s1.log"
mv "$WORK/saved.ko" "$WORK/other/modules/sensor_gc20c3.ko"
mv "$WORK/other/modules/sensor_gc20c3.ko" "$WORK/other/modules/sensor_ov9999.ko"
if (cd "$WORK" && env APP_EXTRACTED="$WORK/other" FW_DIR="$WORK/o5s2" bash "$BUILD" \
    --i-understand-untested) >"$WORK/o5s2.log" 2>&1; then
    ko "an unknown sensor driver refused, even with --i-understand-untested"
else ok "an unknown sensor driver refused, even with --i-understand-untested"; fi
check "  message names the sensor and the known ones" grep -q 'image sensor (sensor_ov9999) is not supported by this ak_rtsp (it knows: sensor_gc20c3)' "$WORK/o5s2.log"
mv "$WORK/other/modules/sensor_ov9999.ko" "$WORK/other/modules/sensor_sc3332.ko"
mkdir -p "$WORK/stub2"
printf '#!/bin/sh\n# OPENLSC_SENSORS=sensor_gc20c3 sensor_sc3332\necho stub ak_rtsp\n' >"$WORK/stub2/ak_rtsp"
chmod 755 "$WORK/stub2/ak_rtsp"
check "a second sensor of the list accepted" with_app "$WORK/other" "$WORK/o5s5" AK_RTSP_BIN="$WORK/stub2/ak_rtsp"
check "  the report names it" grep -q '^image sensor: *sensor_sc3332 (supported)' "$WORK/o5s5/build_report.txt"
if with_app "$FIXTURE" "$WORK/o5s3" AK_RTSP_BIN="$WORK/stub/flash_tool"; then ko "an ak_rtsp without the sensor list refused"; else ok "an ak_rtsp without the sensor list refused"; fi
cp "$FIXTURE/modules/sensor_gc20c3.ko" "$WORK/other/modules/"
if with_app "$WORK/other" "$WORK/o5s4"; then ko "two sensor drivers refused"; else ok "two sensor drivers refused"; fi

echo "== 5b. time64 machine code gate on the installed binaries"
if AK_RTSP_BIN=$WORK/stub/ak_rtsp run_build "$WORK/o5e" OPENLSC_ALLOW_UNCHECKED_TIME64=0; then
    ko "stub binaries refused by the time64 gate"
else
    ok "stub binaries refused by the time64 gate"
fi
check "gate: clear message" grep -q 'time64 check failed on the installed binaries' "$WORK/o5e.log"
check "override: stub build accepted" with_app "$FIXTURE" "$WORK/o5f"
check "override warning recorded" grep -q 'time64 machine code check SKIPPED' "$WORK/o5f/build_report.txt"
RA=$REPO/firmware/core/ak_rtsp
RD=$REPO/dist/camera-relay/camera-relay
if host_arm_gdb >/dev/null 2>&1 && [ -f "$RA" ] && [ -f "$RD" ]; then
    check "real ak_rtsp + camera-relay pass the gate" \
        with_app "$FIXTURE" "$WORK/o5g" AK_RTSP_BIN="$RA" CAMERA_RELAY_BIN="$RD" OPENLSC_ALLOW_UNCHECKED_TIME64=0
    check "gate ran on the installed files" grep -q 'check_time32: .*bin/camera-relay: ok' "$WORK/o5g.log"
else
    echo "  skip - needs gdb, firmware/core/ak_rtsp and dist/camera-relay/camera-relay"
fi

echo "== 6. service.sh layouts: unknown is fatal (no override), commented-only (.3) builds, hidden launch refused"
mkdir -p "$WORK/nosvc"
cp -a "$FIXTURE/." "$WORK/nosvc/"
printf '#!/bin/sh\necho nothing to see\n' >"$WORK/nosvc/sbin/service.sh"
if with_app "$WORK/nosvc" "$WORK/o6a"; then ko "unpatchable service.sh is fatal"; else ok "unpatchable service.sh is fatal"; fi
check "unpatchable: patcher exit named" grep -q 'patch_service_sh.sh exit 3' "$WORK/o6a.log"
# The former OPENLSC_ALLOW_UNPATCHED_SERVICE override is gone: setting it changes nothing.
mkdir -p "$WORK/nosvc2"
cp -a "$FIXTURE/." "$WORK/nosvc2/"
printf '#!/bin/sh\nif [ -f /mnt/OPENLSC_MAINTENANCE ] && [ -f /mnt/_ht_ap_mode.conf ]; then /mnt/hostapd; fi\n' >"$WORK/nosvc2/sbin/service.sh"
if with_app "$WORK/nosvc2" "$WORK/o6b" OPENLSC_ALLOW_UNPATCHED_SERVICE=1; then ko "old override variable is ignored"; else ok "old override variable is ignored"; fi
# LSC 3215672.3 shape: launch lines already commented out, SD hook through AP_MODE_FILE.
mkdir -p "$WORK/svc3"
cp -a "$FIXTURE/." "$WORK/svc3/"
cp "$REPO/tests/fixtures/app_fake_variants/d/sbin/service.sh" "$WORK/svc3/sbin/service.sh"
chmod 775 "$WORK/svc3/sbin/service.sh"   # the stock APP ships it group-writable (rwxrwxr-x, uid 1000)
check "commented-only launches (.3 layout) build" with_app "$WORK/svc3" "$WORK/o6c"
check "stock group-writable service.sh ends up mode 755" test "$(stat -c %a "$WORK/o6c/app_patched/sbin/service.sh" 2>/dev/null)" = 755
check ".3 layout: NOTE from the patcher" grep -q 'commented mention' "$WORK/o6c.log"
check ".3 layout: report says no remote shell" grep -q '^remote shell: *none' "$WORK/o6c/build_report.txt"
# A launch outside service.sh is not patched, and the gate refuses the image.
mkdir -p "$WORK/hidden"
cp -a "$FIXTURE/." "$WORK/hidden/"
mkdir -p "$WORK/hidden/local"
printf '#!/bin/sh\nbusybox telnetd -p 24 -l /bin/sh &\n' >"$WORK/hidden/local/foo.sh"
if with_app "$WORK/hidden" "$WORK/o6d"; then ko "telnetd hidden in local/foo.sh is fatal"; else ok "telnetd hidden in local/foo.sh is fatal"; fi
check "hidden launch: file and line named" grep -q 'local/foo.sh:2: busybox telnetd' "$WORK/o6d.log"

echo "== 6b. card hook guard"
H=$REPO/firmware/board/av130/check_card_hook.sh
hook_tree() {   # hook_tree DIR SERVICE_SH_TEXT
    mkdir -p "$1/sbin"
    printf '%s\n' "$2" >"$1/sbin/service.sh"
}
# the guard also names the flag of Akam installs (cards prepared for them)
G='{ [ -f /mnt/OPENLSC_MAINTENANCE ] || [ -f /mnt/AKAM_MAINTENANCE ]; } &&'
hook_tree "$WORK/h1" "AP_MODE_FILE=_ht_ap_mode.conf
$G dd if=\"/mnt/\${AP_MODE_FILE}\" of=\"/tmp/\${AP_MODE_FILE}\" bs=1024 count=1
$G cp /mnt/hostapd /tmp/"
check "hook: stock layout (AP_MODE_FILE variable) accepted" sh "$H" "$WORK/h1"
hook_tree "$WORK/h2" "$G dd if=/mnt/_ht_ap_mode.conf of=/tmp/x
: # OPENLSC-DISABLED: $G cp /mnt/hostapd /tmp/"
if sh "$H" "$WORK/h2" >"$WORK/h2.out"; then ko "hook: disabled hostapd line refused"; else ok "hook: disabled hostapd line refused"; fi
check "hook: says hostapd" grep -q '/mnt/hostapd' "$WORK/h2.out"
hook_tree "$WORK/h3" "dd if=/mnt/_ht_ap_mode.conf of=/tmp/x
$G cp /mnt/hostapd /tmp/"
if sh "$H" "$WORK/h3" >/dev/null; then ko "hook: unguarded config read refused"; else ok "hook: unguarded config read refused"; fi
hook_tree "$WORK/h4" "$G dd if=\"/mnt/\${AP_MODE_FILE}\" of=/tmp/x
$G cp /mnt/hostapd /tmp/"
if sh "$H" "$WORK/h4" >/dev/null; then ko "hook: AP_MODE_FILE without its value refused"; else ok "hook: AP_MODE_FILE without its value refused"; fi
hook_tree "$WORK/h5" "# $G cp /mnt/_ht_ap_mode.conf /tmp
# $G cp /mnt/hostapd /tmp/"
if sh "$H" "$WORK/h5" >/dev/null; then ko "hook: commented-out hook refused"; else ok "hook: commented-out hook refused"; fi
hook_tree "$WORK/h6" "$G cp /mnt/_ht_ap_mode.conf /tmp
$G cp /mnt/hostapd /tmp/
if then"
if sh "$H" "$WORK/h6" >/dev/null; then ko "hook: invalid shell refused"; else ok "hook: invalid shell refused"; fi

echo "== 7. stale app_patched/ is not reused by default"
mkdir -p "$WORK/o7/app_patched/sbin"
echo stale >"$WORK/o7/app_patched/sbin/stale.sh"
run_build "$WORK/o7" || true
check "stale file gone" test ! -e "$WORK/o7/app_patched/sbin/stale.sh"
check "patch applied" grep -q 'OPENLSC-DISABLED' "$WORK/o7/app_patched/sbin/service.sh"

echo "== 8. the stock APP dump instead of a tree (unpacked by the build)"
if [ -d "$REPO/firmware/board/av130/app_extracted" ] && [ ! -f "$REPO/firmware/board/av130/.app_extracted.auto" ]; then
    echo "  skip-part: firmware/board/av130/app_extracted/ exists in the checkout (a tree given by hand wins)"
else
    # A stand-in for the stock APP partition: the fixture as xz squashfs, padded with 0xFF to the partition size.
    mksquashfs "$FIXTURE" "$WORK/stock.sq" -comp xz -b 131072 -all-root -noappend -no-xattrs >/dev/null
    { cat "$WORK/stock.sq"; head -c $((TARGET - $(stat -c %s "$WORK/stock.sq"))) /dev/zero | tr '\000' '\377'; } >"$WORK/stockapp.bin"
    # run_auto <outdir> [build args]: no APP_EXTRACTED in the environment
    run_auto() {
        local out=$1
        shift
        mkdir -p "$out"
        (cd "$WORK" && env -u APP_EXTRACTED FW_DIR="$out" bash "$BUILD" "$@") >"$out.log" 2>&1
    }
    check "--stock-app without a tree: build exits 0" run_auto "$WORK/o8" --stock-app "$WORK/stockapp.bin" --i-understand-untested
    check "  tree unpacked into FW_DIR/app_extracted" test -f "$WORK/o8/app_extracted/sbin/service.sh"
    check "  marker written" test -f "$WORK/o8/.app_extracted.auto"
    check "  image built" test -n "$(find "$WORK/o8" -maxdepth 1 -name 'ak_rtsp_firmware_*.squashfs' | head -1)"
    check "  log names the unpack" grep -q 'Unpacking the stock APP' "$WORK/o8.log"
    echo stale >"$WORK/o8/app_extracted/stale.txt"
    check "second run exits 0" run_auto "$WORK/o8" --stock-app "$WORK/stockapp.bin" --i-understand-untested
    check "  the unpacked tree is made afresh (stale file gone)" test ! -e "$WORK/o8/app_extracted/stale.txt"
    mkdir -p "$WORK/o8b"
    (cd "$WORK" && env APP_EXTRACTED="$FIXTURE" FW_DIR="$WORK/o8b" bash "$BUILD" --stock-app "$WORK/stockapp.bin" --i-understand-untested) >"$WORK/o8b.log" 2>&1 || true
    check "APP_EXTRACTED wins over --stock-app (nothing unpacked)" bash -c "[ ! -e '$WORK/o8b/app_extracted' ] && ! grep -q 'Unpacking' '$WORK/o8b.log' && grep -q '^stock APP sha256' '$WORK/o8b/build_report.txt'"
    check "a short stock APP is refused before unpacking" bash -c "head -c 4096 '$WORK/stockapp.bin' >'$WORK/short.bin'; ! (cd '$WORK' && env -u APP_EXTRACTED FW_DIR='$WORK/o8c' bash '$BUILD' --stock-app '$WORK/short.bin' --i-understand-untested) >'$WORK/o8c.log' 2>&1 && grep -q 'MTD layout differs' '$WORK/o8c.log' && [ ! -e '$WORK/o8c/app_extracted' ]"

    echo "== 9. --backup-dir in the installer card's naming (mtdN-NAME.bin + MD5SUMS)"
    BKI=$WORK/bk_inst
    mkdir -p "$BKI"
    n=0
    for p in UBOOT:8 ENV:4 ENVBK:4 DTB:4 KERNEL:16 ROOTFS:16 CONFIG:8; do
        head -c $((${p##*:} * 1024)) /dev/urandom >"$BKI/mtd$n-${p%%:*}.bin"
        n=$((n + 1))
    done
    cp "$WORK/stockapp.bin" "$BKI/mtd7-APP.bin"
    (cd "$BKI" && md5sum mtd*.bin >MD5SUMS)
    check "installer naming: build exits 0" run_auto "$WORK/o9" --backup-dir "$BKI" --i-understand-untested
    check "  APP taken from mtd7-APP.bin" grep -q '(from mtd7-APP.bin)' "$WORK/o9/build_report.txt"
    check "  tree unpacked from it" test -f "$WORK/o9/app_extracted/sbin/service.sh"
    cp -a "$BKI" "$WORK/bk_bad"
    printf 'x' | dd of="$WORK/bk_bad/mtd6-CONFIG.bin" bs=1 seek=10 conv=notrunc 2>/dev/null
    if run_auto "$WORK/o9a" --backup-dir "$WORK/bk_bad" --i-understand-untested; then ko "damaged file (MD5SUMS) refused"; else ok "damaged file (MD5SUMS) refused"; fi
    check "  message names MD5SUMS" grep -q 'does not match its MD5SUMS' "$WORK/o9a.log"
    cp -a "$BKI" "$WORK/bk_nosums"
    rm "$WORK/bk_nosums/MD5SUMS"
    if run_auto "$WORK/o9b" --backup-dir "$WORK/bk_nosums" --i-understand-untested; then ko "installer backup without MD5SUMS refused"; else ok "installer backup without MD5SUMS refused"; fi
    check "  message: incomplete" grep -q 'incomplete' "$WORK/o9b.log"
    cp -a "$BKI" "$WORK/bk_mixed"
    cp "$BKI/mtd0-UBOOT.bin" "$WORK/bk_mixed/mtdblock0.bin"
    if run_auto "$WORK/o9c" --backup-dir "$WORK/bk_mixed" --i-understand-untested; then ko "mixed namings refused"; else ok "mixed namings refused"; fi
    cp -a "$BKI" "$WORK/bk_seven"
    rm "$WORK/bk_seven/mtd3-DTB.bin"
    (cd "$WORK/bk_seven" && md5sum mtd*.bin >MD5SUMS)
    if run_auto "$WORK/o9d" --backup-dir "$WORK/bk_seven" --i-understand-untested; then ko "7 partitions refused"; else ok "7 partitions refused"; fi
    check "  message: expected 8" grep -q 'expected 8' "$WORK/o9d.log"
    mkdir -p "$WORK/bk_block"
    for i in 0 1 2 3 4 5 6 7; do cp "$BKI/mtd$i-"*.bin "$WORK/bk_block/mtdblock$i.bin"; done
    check "mtdblockN.bin naming still builds" run_auto "$WORK/o9e" --backup-dir "$WORK/bk_block" --i-understand-untested
    check "  APP taken from mtdblock7.bin" grep -q '(from mtdblock7.bin)' "$WORK/o9e/build_report.txt"
fi

echo
echo "passed: $PASS  failed: $FAIL"
[ "$FAIL" -eq 0 ]
