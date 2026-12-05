#!/usr/bin/env bash
# Signs a firmware image for OTA and the card installer (both boards). Separate from the build on purpose: the
# build machine never holds the release key.
#
#   tools/release/sign_image.sh --board av130|av100 --version V --counter N IN [OUT]
#
# IN is the padded image from build_firmware.sh (indoor, av130) or compose.py's APP2.bin (solar, av100); its last
# 4096 bytes must still be erased. OUT defaults to IN with .signed before the extension.
#
# The secret key comes from, in order:
#   OPENLSC_RELEASE_KEY=FILE       a 0600 file holding the 64-hex-digit seed
#   ~/.config/openlsc/release-ed25519.key, when it exists
#   the macOS Keychain item "openlsc-release-ed25519" (security find-generic-password -s openlsc-release-ed25519 -w)
#   for a key made under the Akam names: ~/.config/akam/release-ed25519.key, then the Keychain item
#   "akam-release-ed25519" (the same key; rename them at leisure)
# It is piped to openlsc-sign on stdin, never put on a command line or printed. The signed image is then checked
# with openlsc-verify against keys/release-ed25519.pub (the key the cameras carry), so a mismatched key cannot
# produce an image the cameras would refuse.
#
# --counter is the release counter: it must go up with every release of a board (cameras refuse a lower one).
# New key pair (run by the key owner, once):  make -C firmware/verify host
#   firmware/verify/openlsc-sign keygen ~/.config/openlsc/release-ed25519.key keys/release-ed25519.pub
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
SRC=$ROOT/firmware/verify
PUB=${OPENLSC_RELEASE_PUB:-$ROOT/keys/release-ed25519.pub}
die() { echo "sign_image: $*" >&2; exit 1; }

BOARD='' VERSION='' COUNTER='' IN='' OUT=''
while [ $# -gt 0 ]; do
    case $1 in
        --board) BOARD=${2:?}; shift 2 ;;
        --version) VERSION=${2:?}; shift 2 ;;
        --counter) COUNTER=${2:?}; shift 2 ;;
        -*) die "unknown option $1" ;;
        *) if [ -z "$IN" ]; then IN=$1; elif [ -z "$OUT" ]; then OUT=$1; else die "too many arguments"; fi; shift ;;
    esac
done
if [ -z "$BOARD" ] || [ -z "$VERSION" ] || [ -z "$COUNTER" ] || [ -z "$IN" ]; then
    die "usage: sign_image.sh --board av130|av100 --version V --counter N IN [OUT]"
fi
[ -f "$IN" ] || die "$IN: no such file"
[ -f "$PUB" ] || die "$PUB missing: the release public key must be committed before signing"
if [ -z "$OUT" ]; then
    case $IN in *.*) OUT=${IN%.*}.signed.${IN##*.} ;; *) OUT=$IN.signed ;; esac
fi

# Fresh build of the tools from this checkout, outside the tree (no stale or foreign binary is ever used).
BIN=$(mktemp -d)
trap 'rm -rf "$BIN"' EXIT
make -s -C "$SRC" host HOSTOUT="$BIN/" >/dev/null || die "cannot build openlsc-sign (make -C firmware/verify host)"

KEYFILE=${OPENLSC_RELEASE_KEY:-$HOME/.config/openlsc/release-ed25519.key}
# the key file of an Akam-era setup, when there is no OpenLSC one
[ -n "${OPENLSC_RELEASE_KEY:-}" ] || [ -f "$KEYFILE" ] || [ ! -f "$HOME/.config/akam/release-ed25519.key" ] ||
    KEYFILE=$HOME/.config/akam/release-ed25519.key
key_stream() {
    if [ -n "${OPENLSC_RELEASE_KEY:-}" ] || [ -f "$KEYFILE" ]; then cat -- "$KEYFILE"
    elif command -v security >/dev/null; then
        security find-generic-password -s openlsc-release-ed25519 -w 2>/dev/null ||
            security find-generic-password -s akam-release-ed25519 -w     # the Akam-era Keychain item
    else return 1; fi
}
if [ -f "$KEYFILE" ]; then
    case $(stat -c %a "$KEYFILE" 2>/dev/null || stat -f %Lp "$KEYFILE") in
        600 | 400) ;;
        *) die "$KEYFILE is readable by group or others: chmod 600 it" ;;
    esac
fi
[ "$(key_stream | "$BIN/openlsc-sign" pub -)" = "$(head -c 64 "$PUB")" ] ||
    die "the release key does not match $PUB (or could not be read)"
key_stream | "$BIN/openlsc-sign" sign --board "$BOARD" --version "$VERSION" --counter "$COUNTER" --key - "$IN" "$OUT"
"$BIN/openlsc-verify-host" --board "$BOARD" --pub "$PUB" "$OUT" || { rm -f "$OUT"; die "the signed image does not verify; removed"; }
echo "signed image: $OUT"
