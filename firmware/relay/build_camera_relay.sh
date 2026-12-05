#!/usr/bin/env bash
# Build the camera relay client (relay.c + Mbed TLS, trimmed to a TLS 1.3 client with P-256 certificates) as one
# static ARMv5 binary with the pinned Zig toolchain.
#
#   tools/build/bootstrap.sh                 # once: Zig + verified Mbed TLS archive
#   firmware/relay/build_camera_relay.sh
#
# Output (git-ignored): dist/camera-relay/{camera-relay,BUILDINFO.txt,LICENSE.mbedtls}
# Work tree (git-ignored, wiped on every run): build/camera_relay/
#
# The client dials the camera relay (TLS 1.3, client certificate) and connects the relay's streams to the local
# control port (8091), RTSP (8554) and clip server (8092); see the header of relay.c for the protocol. The relay
# server is a separate component; specs/relay-protocol.md documents what the client speaks.
# firmware/common/time32_shim.c is linked in: the camera's kernel does not execute musl's time64 clock syscalls
# (docs/how-it-works.md). The final binary's machine code is checked for it (gdb required, hard failure).
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
# shellcheck source=tools/build/env.sh
. "$root/tools/build/env.sh"
# env.sh also sources deps.lock (MBEDTLS_* and ZIG_* variables).

archive="$root/tools/.cache/$(basename "$MBEDTLS_URL")"
work="$root/build/camera_relay"
src="$work/mbedtls"
obj="$work/obj"
dist="$root/dist/camera-relay"

die() { echo "build_camera_relay: error: $*" >&2; exit 1; }
log() { echo "build_camera_relay: $*"; }

[ -f "$archive" ] || die "$archive missing; run tools/build/bootstrap.sh"
got="$(sha256sum "$archive" | cut -d' ' -f1)"
[ "$got" = "$MBEDTLS_SHA256" ] || die "sha256 mismatch for $archive: expected $MBEDTLS_SHA256, got $got"

rm -rf "$work"
mkdir -p "$src" "$obj" "$dist"
tar -xjf "$archive" -C "$src" --strip-components=1

cc=("$ZIG" cc -target "$OPENLSC_TARGET" -mcpu="$OPENLSC_MCPU")
# Strip absolute build paths from the binary (reproducibility).
flags=(-std=gnu99 -Os -mfloat-abi=soft -ffunction-sections -fdata-sections
    "-ffile-prefix-map=$src=mbedtls" "-ffile-prefix-map=$root=openlsc"
    "-I$here" "-I$src/include" '-DMBEDTLS_CONFIG_FILE="relay_mbedtls_config.h"')

log "Mbed TLS $MBEDTLS_VERSION"
objs=()
for c in "$src"/library/*.c; do
    o="$obj/$(basename "$c" .c).o"
    "${cc[@]}" "${flags[@]}" -c "$c" -o "$o" || die "cannot compile $(basename "$c")"
    objs+=("$o")
done
log "relay.c and the time32 shim"
"${cc[@]}" "${flags[@]}" -Wall -Wextra -Werror -c "$here/relay.c" -o "$obj/relay-main.o" || die "cannot compile relay.c"
"${cc[@]}" "${flags[@]}" -Wall -c "$root/firmware/common/time32_shim.c" -o "$obj/time32_shim.o" || die "cannot compile the time32 shim"
"${cc[@]}" "${flags[@]}" -static -o "$work/camera-relay" "$obj/relay-main.o" "$obj/time32_shim.o" "${objs[@]}" \
    -pthread -Wl,--gc-sections || die "link failed"

if [ "${OPENLSC_ALLOW_UNCHECKED_TIME64:-0}" = 1 ]; then
    log "warning: time64 machine code check SKIPPED (OPENLSC_ALLOW_UNCHECKED_TIME64=1)"
else
    "$root/tools/build/check_time32.sh" --require-263 "$work/camera-relay" \
        || die "time64 check failed for camera-relay (gdb is required; OPENLSC_ALLOW_UNCHECKED_TIME64=1 skips it)"
fi
rm -f "$dist/camera-relay"
"$ZIG" objcopy --strip-all "$work/camera-relay" "$dist/camera-relay"
chmod 755 "$dist/camera-relay"
cp "$src/LICENSE" "$dist/LICENSE.mbedtls"
{
    echo "mbedtls_version=$MBEDTLS_VERSION"
    echo "mbedtls_archive_sha256=$MBEDTLS_SHA256"
    echo "relay_c_sha256=$(sha256sum "$here/relay.c" | cut -d' ' -f1)"
    echo "mbedtls_config_sha256=$(sha256sum "$here/relay_mbedtls_config.h" | cut -d' ' -f1)"
    echo "zig_version=$ZIG_VERSION"
    echo "camera_relay_sha256=$(sha256sum "$dist/camera-relay" | cut -d' ' -f1)"
} >"$dist/BUILDINFO.txt"
log "dist/camera-relay/camera-relay: $(stat -c %s "$dist/camera-relay") bytes"
