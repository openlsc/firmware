#!/usr/bin/env bash
# firmware/verify: RFC 8032 vectors and trailer parsing (tests/native/verify_test.c), then openlsc-sign and
# openlsc-verify end to end on full-size images of both boards: what is accepted, what is refused, and that the
# secret key never shows up in any output. Host compiler only; the ARM build is checked when the pinned Zig is
# installed. Nothing here touches the repository tree.
set -euo pipefail
export LC_ALL=C   # byte-wise tr/printf (macOS tr writes \377 as UTF-8 otherwise)
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
SRC=$REPO/firmware/verify
CC=${CC:-cc}
command -v "$CC" >/dev/null || { echo "skip: no host C compiler"; exit 0; }
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
PASS=0; FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
MONO="$SRC/monocypher/monocypher.c $SRC/monocypher/monocypher-ed25519.c"
FL="-std=c99 -D_POSIX_C_SOURCE=200809L -O1 -Wall -Wextra -Werror -I$SRC"

# shellcheck disable=SC2086
$CC $FL -o "$WORK/verify_test" "$REPO/tests/native/verify_test.c" "$SRC/trailer.c" $MONO
if "$WORK/verify_test"; then ok "RFC 8032 vectors, SHA-512, trailer parser"; else ko "RFC 8032 vectors, SHA-512, trailer parser"; fi
# shellcheck disable=SC2086
$CC $FL -o "$WORK/openlsc-sign" "$SRC/openlsc_sign.c" "$SRC/trailer.c" $MONO
# shellcheck disable=SC2086
$CC $FL -o "$WORK/openlsc-verify" "$SRC/openlsc_verify.c" "$SRC/trailer.c" "$SRC/fetch.c" $MONO
S=$WORK/openlsc-sign
V=$WORK/openlsc-verify
cd "$WORK"

# expect NAME RC PATTERN -- CMD...: exit code and output pattern
expect() {
    local name=$1 rc=$2 pat=$3 out got
    shift 4
    set +e; out=$("$@" 2>&1); got=$?; set -e
    printf '%s\n' "$out" >>all.out
    if [ "$got" -eq "$rc" ] && printf '%s' "$out" | grep -qE -- "$pat"; then ok "$name"; else ko "$name (exit $got: $out)"; fi
}
unsigned() {   # unsigned BOARD_SIZE OUT: random content, then 4096 bytes of 0xFF
    head -c $(($1 - 4096)) /dev/urandom >"$2"
    head -c 4096 /dev/zero | tr '\0' '\377' >>"$2"
}
flip() {   # flip FILE OFFSET: invert the lowest bit of one byte
    local b
    b=$(printf '%03o' $(( $(od -An -tu1 -j "$2" -N1 "$1") ^ 1 )))
    # shellcheck disable=SC2059  # the octal escape is the point
    printf "\\$b" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null
}
check() { local name=$1; shift; if "$@"; then ok "$name"; else ko "$name"; fi; }

expect "keygen" 0 "key id [0-9a-f]{16}" -- "$S" keygen release.key release.pub
expect "keygen refuses to overwrite" 1 "already exists" -- "$S" keygen release.key x.pub
expect "keygen second key" 0 "written" -- "$S" keygen other.key other.pub
check "secret key file is 0600" [ "$(stat -c %a release.key 2>/dev/null || stat -f %Lp release.key)" = 600 ]
SECRET=$(head -c 64 release.key)
check "pub derives the public key" [ "$("$S" pub release.key)" = "$(cat release.pub)" ]

unsigned 5242880 indoor.raw
unsigned 4374528 solar.raw
expect "sign indoor" 0 "^signed board=av130 version=1.0.0 counter=3 " -- "$S" sign --board av130 --version 1.0.0 --counter 3 --key release.key indoor.raw indoor.img
expect "sign solar, key from stdin" 0 "^signed board=av100 " -- sh -c "\"$S\" sign --board av100 --version v33 --counter 1 --key - solar.raw solar.img <release.key"
expect "verify indoor" 0 "^ok board=av130 version=1.0.0 counter=3 key=" -- "$V" --board av130 --pub release.pub indoor.img
expect "verify solar from stdin" 0 "^ok board=av100 version=v33" -- sh -c "\"$V\" --board av100 --pub release.pub - <solar.img"
expect "a second (next) key is accepted" 0 "^ok " -- "$V" --board av130 --pub other.pub --pub release.pub indoor.img
check "signing leaves the covered part unchanged" cmp -n $((5242880 - 4096)) indoor.raw indoor.img

cp indoor.img t1.img; flip t1.img 123456
expect "flipped content bit" 1 "^refused: image content does not match" -- "$V" --board av130 --pub release.pub t1.img
cp indoor.img t2.img; flip t2.img $((5242880 - 4096 + 24))   # "1.0.0" -> "0.0.0"
expect "flipped version byte in the trailer" 1 "^refused: bad signature" -- "$V" --board av130 --pub release.pub t2.img
cp indoor.img t3.img; flip t3.img $((5242880 - 4096 + 140))
expect "flipped signature byte" 1 "^refused: bad signature" -- "$V" --board av130 --pub release.pub t3.img
cp indoor.img t4.img; flip t4.img $((5242880 - 100))
expect "non-zero trailer tail" 1 "^refused: trailer tail not zero" -- "$V" --board av130 --pub release.pub t4.img
cp indoor.img t5.img; flip t5.img $((5242880 - 4096 + 70))
expect "flipped hash byte" 1 "^refused: bad signature" -- "$V" --board av130 --pub release.pub t5.img
expect "unknown key" 1 "^refused: signed by unknown key" -- "$V" --board av130 --pub other.pub indoor.img
expect "indoor image on the solar board" 1 "^refused: image is .*av100 image is 4374528" -- "$V" --board av100 --pub release.pub indoor.img
expect "unsigned image" 1 "^refused: no signature trailer" -- "$V" --board av130 --pub release.pub indoor.raw
head -c 5000000 indoor.img >short.img
expect "truncated image" 1 "^refused: image is 5000000 bytes" -- "$V" --board av130 --pub release.pub short.img
{ cat indoor.img; printf x; } >long.img
expect "image with an extra byte" 1 "^refused: image is over" -- "$V" --board av130 --pub release.pub long.img
expect "counter equal to the minimum" 0 "^ok " -- "$V" --board av130 --pub release.pub --min-counter 3 indoor.img
expect "lower counter (downgrade)" 1 "^refused: release counter 3 is below 4" -- "$V" --board av130 --pub release.pub --min-counter 4 indoor.img
expect "--info reads an unverified trailer" 0 "^board=av130 version=1.0.0 counter=3 .*\(not verified\)" -- "$V" --board av130 --info t1.img
expect "--info on an unsigned image" 1 "^refused: no signature trailer" -- "$V" --board av130 --info indoor.raw
expect "verify needs a key" 2 "usage" -- "$V" --board av130 indoor.img
expect "unknown board" 2 "usage" -- "$V" --board av999 --pub release.pub indoor.img

expect "sign refuses a signed image" 1 "not erased padding" -- "$S" sign --board av130 --version 1 --counter 1 --key release.key indoor.img x.img
head -c 5242880 /dev/urandom >full.raw
expect "sign refuses content in the trailer area" 1 "not erased padding" -- "$S" sign --board av130 --version 1 --counter 1 --key release.key full.raw x.img
expect "sign refuses the wrong size" 1 "a av130 image is 5242880|IN is 4374528 bytes" -- "$S" sign --board av130 --version 1 --counter 1 --key release.key solar.raw x.img
chmod 644 release.key
expect "sign refuses a readable secret key file" 1 "readable by group or others" -- "$S" sign --board av130 --version 1 --counter 1 --key release.key indoor.raw x.img
chmod 600 release.key
expect "sign refuses a version with spaces" 1 "printable ASCII" -- "$S" sign --board av130 --version "1 0" --counter 1 --key release.key indoor.raw x.img
expect "sign refuses a bad secret" 1 "not 64 hex digits" -- sh -c "echo nothex | \"$S\" sign --board av130 --version 1 --counter 1 --key - indoor.raw x.img"

# tools/release/sign_image.sh with the key from a file (OPENLSC_RELEASE_KEY) and a test public key
SI=$REPO/tools/release/sign_image.sh
cp release.key k2.key && chmod 600 k2.key
unsigned 4374528 solar2.raw
expect "sign_image.sh signs and verifies" 0 "signed image: .*solar2.signed.raw" -- env OPENLSC_RELEASE_KEY=k2.key OPENLSC_RELEASE_PUB=release.pub HOME="$WORK" bash "$SI" --board av100 --version v34 --counter 2 solar2.raw
expect "sign_image.sh output verifies" 0 "^ok board=av100 version=v34 counter=2" -- "$V" --board av100 --pub release.pub solar2.signed.raw
expect "sign_image.sh refuses a key that is not the committed one" 1 "does not match" -- env OPENLSC_RELEASE_KEY=other.key OPENLSC_RELEASE_PUB=release.pub HOME="$WORK" bash "$SI" --board av100 --version v34 --counter 2 solar2.raw x.raw
chmod 640 k2.key
expect "sign_image.sh refuses a readable key file" 1 "readable by group" -- env OPENLSC_RELEASE_KEY=k2.key OPENLSC_RELEASE_PUB=release.pub HOME="$WORK" bash "$SI" --board av100 --version v34 --counter 2 solar2.raw x.raw
expect "sign_image.sh without the public key" 1 "must be committed" -- env OPENLSC_RELEASE_KEY=release.key OPENLSC_RELEASE_PUB="$WORK/none.pub" HOME="$WORK" bash "$SI" --board av100 --version v34 --counter 2 solar2.raw x.raw
check "nothing written on refusal" [ ! -e x.raw ]

if grep -q "$SECRET" all.out; then ko "the secret key never appears in any output"; else ok "the secret key never appears in any output"; fi

# ARM build (camera): only with the pinned Zig; run it under qemu-arm when that is installed too.
if command -v zig >/dev/null; then
    mkdir arm && cp -a "$SRC"/. arm/ && mkdir -p common && cp "$REPO/firmware/common/time32_shim.c" common/
    if make -s -C arm openlsc-verify SHIM=../common/time32_shim.c >arm.log 2>&1; then
        ok "ARM build ($(wc -c <arm/openlsc-verify) bytes)"
        if command -v qemu-arm >/dev/null; then
            expect "ARM binary verifies under qemu-arm" 0 "^ok board=av130" -- qemu-arm arm/openlsc-verify --board av130 --pub release.pub indoor.img
        fi
    else ko "ARM build: $(tail -5 arm.log)"; fi
else
    echo "  skip - ARM build: pinned Zig not installed (run tools/build/bootstrap.sh)"
fi

echo "verify_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
