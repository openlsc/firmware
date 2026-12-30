#!/bin/sh
# Runs overlay/bin/main.sh (test_main_inner.sh, test_rescue_inner.sh), the flash and rehearsal scripts and openlsc-ota
# (test_ota_inner.sh) under BusyBox ash in throwaway containers, with stubs for the camera's hardware. The inner
# scripts strip the container's BusyBox down to the camera's command set and write to /bin, /sbin and /etc, so they
# must only ever run in a throwaway container, never on a host. Usage: firmware/board/av100/test_main_sh.sh
# (TESTING.md has the details). Environment, all optional:
#   CONTAINER      container engine: podman (default) or docker
#   PLATFORM       container platform, e.g. linux/arm64 (default: the engine's native one)
#   BUSYBOX_IMAGE  image for the tests (default docker.io/library/busybox:1.37)
#   ALPINE_IMAGE   image that builds openlsc-verify and openlsc-sign (default docker.io/library/alpine:3.21)
#   OPENLSC_TEST_BIN  directory with static openlsc-verify and openlsc-sign for that platform; without it they are built
#                  here from firmware/verify with a static musl gcc in an alpine container
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
CT=${CONTAINER:-podman}
BUSYBOX_IMAGE=${BUSYBOX_IMAGE:-docker.io/library/busybox:1.37}
ALPINE_IMAGE=${ALPINE_IMAGE:-docker.io/library/alpine:3.21}
set -- --rm --pull=missing
[ -z "${PLATFORM:-}" ] || set -- "$@" --platform "$PLATFORM"
V=$(mktemp -d)
trap 'rm -rf "$V"' EXIT
if [ -n "${OPENLSC_TEST_BIN:-}" ]; then
  cp "$OPENLSC_TEST_BIN/openlsc-verify" "$OPENLSC_TEST_BIN/openlsc-sign" "$V/"
else
  [ -f "$REPO/firmware/verify/trailer.c" ] || { echo "no firmware/verify at $REPO"; exit 1; }
  # shellcheck disable=SC2016 # $M belongs to the container's shell
  "$CT" run "$@" -v "$REPO/firmware/verify:/s:ro" -v "$V:/o" "$ALPINE_IMAGE" \
    sh -c 'apk add -q gcc musl-dev >/dev/null && cd /s && M="monocypher/monocypher.c monocypher/monocypher-ed25519.c" &&
           gcc -std=c99 -D_POSIX_C_SOURCE=200809L -O2 -static -o /o/openlsc-verify openlsc_verify.c trailer.c fetch.c $M &&
           gcc -std=c99 -D_POSIX_C_SOURCE=200809L -O2 -static -o /o/openlsc-sign openlsc_sign.c trailer.c $M'
fi
rc=0
for t in test_main_inner.sh test_card_inner.sh test_rescue_inner.sh test_rehearsal_inner.sh test_ota_inner.sh; do
  echo "== $t"
  "$CT" run "$@" -i -v "$HERE:/t:ro" -v "$V:/v:ro" "$BUSYBOX_IMAGE" sh -s < "$HERE/$t" || rc=1
done
exit $rc
