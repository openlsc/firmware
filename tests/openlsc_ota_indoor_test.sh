#!/usr/bin/env bash
# Host tests for the indoor OTA script (firmware/board/av130/openlsc-ota, board av130): real openlsc-verify,
# openlsc-sign and flash_tool built for the host, a regular file standing in for mtd7 (OPENLSC_FLASH_FAKE_ERASESIZE), a
# BusyBox stub for the other applets, downloads from tests/http_test_server.py. Linux only (flash_tool needs <mtd/mtd-user.h>).
set -uo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
OTA=$REPO/firmware/board/av130/openlsc-ota
WORK=$(mktemp -d)
SRV=
trap '[ -z "$SRV" ] || kill "$SRV" 2>/dev/null; rm -rf "$WORK"' EXIT
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
eq() { if [ "$2" = "$3" ]; then ok "$1"; else ko "$1 (got '$2', want '$3')"; fi; }

B=$WORK/bin
mkdir -p "$B"
make -s -C "$REPO/firmware/verify" host HOSTOUT="$B/" >/dev/null || { echo "cannot build openlsc-verify for the host"; exit 1; }
${CC:-cc} -std=gnu99 -O1 -o "$B/flash_tool" "$REPO/firmware/core/flash_tool.c" || { echo "cannot build flash_tool"; exit 1; }
SIGN=$B/openlsc-sign
cp "$B/openlsc-verify-host" "$B/openlsc-verify"
export OPENLSC_FLASH_FAKE_ERASESIZE=4096
SIZE=5242880

# keys: the release key and a stranger's
umask 077
"$SIGN" keygen "$WORK/rel.key" "$WORK/rel.pub" >/dev/null
"$SIGN" keygen "$WORK/bad.key" "$WORK/bad.pub" >/dev/null
umask 022
KEYS=$WORK/keys; mkdir -p "$KEYS"; cp "$WORK/rel.pub" "$KEYS/release.pub"

# image VERSION COUNTER SEED [KEY]: a signed av130 image (content from SEED, trailer area erased before signing)
image() {
    local out=$WORK/img-$1 raw=$WORK/raw-$1
    { head -c $((SIZE - 4096)) /dev/zero | tr '\0' "$3"; head -c 4096 /dev/zero | tr '\0' '\377'; } >"$raw"
    printf 'hsqs%s' "$1" | dd of="$raw" conv=notrunc status=none
    "$SIGN" sign --board av130 --version "$1" --counter "$2" --key "${4:-$WORK/rel.key}" "$raw" "$out" >/dev/null
    echo "$out"
}
sha_of() { "$B/openlsc-verify" --board av130 --pub "$WORK/rel.pub" "$1" | sed 's/.*sha512=//'; }

# BusyBox stub: no wget (like the indoor camera's); the other applets are the host's
STUB=$WORK/busybox
cat >"$STUB" <<'EOF'
#!/bin/bash
a=${0##*/}; [ "$a" = busybox ] && { a=$1; shift; }
case "$a" in
    wget) echo "wget: applet not found" >&2; exit 127 ;;
    setsid) exec "$@" ;;
    reboot) echo reboot >>"$CALLS" ;;
    sleep | sync | true) ;;
    sh) exec /bin/sh "$@" ;;
    *) exec "/usr/bin/$a" "$@" ;;
esac
EOF
chmod 755 "$STUB"

T=$WORK/tmp WWW=$WORK/www CALLS=$WORK/calls
mkdir -p "$T" "$WWW"
printf 'dev:    size   erasesize  name\nmtd7: 00500000 00001000 "APP"\n' >"$WORK/mtd"
export WWW CALLS
python3 "$HERE/http_test_server.py" "$WWW" "$WORK/port" &
SRV=$!
for _ in $(seq 50); do [ -s "$WORK/port" ] && break; sleep 0.1; done
U=http://127.0.0.1:$(cat "$WORK/port")
run_ota() { # URL SIZE SHA
    rm -f "$CALLS"
    OPENLSC_TEST_TMP=$T OPENLSC_TEST_MTD=$WORK/mtd OPENLSC_TEST_DEV=$WORK/flash OPENLSC_TEST_KEYS=$KEYS OPENLSC_TEST_BIN=$B \
        OPENLSC_TEST_BUSYBOX=$STUB OPENLSC_TEST_REBOOT="$WORK/reboot" sh "$OTA" "$@"
}
cat >"$WORK/reboot" <<'EOF'
#!/bin/sh
echo reboot >>"$CALLS"
EOF
chmod 755 "$WORK/reboot"
st() { cat "$T/ota.state" 2>/dev/null; }
flash_is() { cmp -s "$1" "$WORK/flash" && echo yes || echo no; }

V1=$(image v1 1 a); V2=$(image v2 2 b); V0=$(image v0 0 c)
cp "$V1" "$WORK/flash"
cp "$V2" "$WWW/v2.bin"; cp "$V1" "$WWW/v1.bin"; cp "$V0" "$WWW/v0.bin"
H2=$(sha_of "$V2"); H1=$(sha_of "$V1"); H0=$(sha_of "$V0")
if [ ${#H2} -eq 128 ]; then ok "test images signed"; else ko "test images signed ($H2)"; fi

echo "arguments refused, nothing written"
run_ota ftp://x $SIZE "$H2"; eq "bad url" "$(st)" "error: bad url"
run_ota "$U/v2.bin" 123 "$H2"; eq "bad size" "$(st)" "error: bad size"
run_ota "$U/v2.bin" $SIZE abc; eq "bad hash" "$(st)" "error: bad hash"
eq "flash untouched" "$(flash_is "$V1")" yes
eq "lock released" "$([ -e "$T/ota.lock" ] && echo held || echo free)" free

echo "signature checks, nothing written"
head -c $SIZE /dev/urandom >"$WWW/random.bin"
run_ota "$U/random.bin" $SIZE "$H2"; eq "unsigned image" "$(st)" "error: signature"
BADIMG=$(image vb 9 d "$WORK/bad.key"); cp "$BADIMG" "$WWW/bad.bin"
run_ota "$U/bad.bin" $SIZE "$(sha_of "$V2")"; eq "stranger's key" "$(st)" "error: signature"
run_ota "$U/v2.bin" $SIZE "$H1"; eq "hash of another image" "$(st)" "error: hash mismatch"
run_ota "$U/v0.bin" $SIZE "$H0"; eq "older counter" "$(st)" "error: downgrade"
run_ota "$U/missing.bin" $SIZE "$H2"; eq "download failure" "$(st)" "error: download"
eq "flash untouched" "$(flash_is "$V1")" yes
eq "no reboot" "$([ -f "$CALLS" ] && echo called || echo none)" none

echo "the same image: current"
run_ota "$U/v1.bin" $SIZE "$H1"; eq "current" "$(st)" "current"
eq "no reboot" "$([ -f "$CALLS" ] && echo called || echo none)" none

echo "update"
run_ota "$U/v2.bin" $SIZE "$H2"; eq "state" "$(st)" "rebooting"
eq "flash holds the new image" "$(flash_is "$V2")" yes
eq "rebooted" "$(cat "$CALLS" 2>/dev/null)" "reboot"
if grep -q "writing 1/" "$T/openlsc_ota.log"; then ok "progress logged"; else ko "progress logged"; fi
if grep -q "staged in $T/openlsc_ota" "$T/openlsc_ota.log"; then ok "ran from RAM"; else ko "ran from RAM"; fi
eq "RAM stage PATH has only RAM links" "$(readlink "$T/openlsc_ota/bin/rm")" "../busybox"
eq "image removed from RAM" "$([ -e "$T/openlsc_ota/image" ] && echo left || echo gone)" gone

echo "downgrade allowed once"
touch "$T/ota.allow_downgrade"
run_ota "$U/v1.bin" $SIZE "$H1"; eq "state" "$(st)" "rebooting"
eq "flash holds v1 again" "$(flash_is "$V1")" yes
eq "allowance used up" "$([ -e "$T/ota.allow_downgrade" ] && echo left || echo gone)" gone

echo "download through a redirect, and one to https refused"
run_ota "$U/redirect-https/v2.bin" $SIZE "$H2"; eq "redirect to https" "$(st)" "error: download"
eq "flash untouched" "$(flash_is "$V1")" yes
run_ota "$U/redirect/v1.bin" $SIZE "$H1"; eq "relative redirect, same image" "$(st)" "current"

echo "a second update while one runs"
mkdir "$T/ota.lock"
run_ota "$U/v2.bin" $SIZE "$H2"; eq "refused" "$?" 1
rmdir "$T/ota.lock"
eq "flash untouched" "$(flash_is "$V1")" yes

echo "openlsc_ota_indoor: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
