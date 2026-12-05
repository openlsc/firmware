#!/usr/bin/env bash
# Host test of the migration from an Akam install on the indoor camera: openlsc_hostname.sh migrate (also run by show
# and apply at boot) copies /etc/config/akam to /etc/config/openlsc once, keeps the old directory, and pins what the
# camera showed the network (hostname, MQTT base topic, Home Assistant node prefix). Runs under BusyBox ash when
# available, in a fake root. Nothing here touches hardware.
# shellcheck disable=SC2016  # single quotes on purpose: literal $ in generated stub scripts
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
HN=$REPO/firmware/board/av130/openlsc_hostname.sh

if [ -z "${SH_UNDER_TEST:-}" ]; then
    if [ -n "${OPENLSC_BUSYBOX:-}" ]; then SH_UNDER_TEST="$OPENLSC_BUSYBOX sh"
    elif command -v busybox >/dev/null 2>&1; then SH_UNDER_TEST="busybox sh"
    else SH_UNDER_TEST="sh"; fi
fi
read -r -a SHCMD <<<"$SH_UNDER_TEST"
echo "shell under test: $SH_UNDER_TEST"

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
check() { local d=$1; shift; if "$@" >/dev/null 2>&1; then ok "$d"; else ko "$d"; fi; }
eq() { if [ "$2" = "$3" ]; then ok "$1"; else ko "$1 (got '$2', want '$3')"; fi; }

R=$WORK/root
OLD=$R/etc/config/akam
NEW=$R/etc/config/openlsc
mkdir -p "$WORK/bin"
printf '#!/bin/sh\nif [ $# -gt 0 ]; then echo "$1" > "%s/kernel"; fi\n' "$WORK" >"$WORK/bin/hostname"
printf '#!/bin/sh\nexit 0\n' >"$WORK/bin/logger"
chmod +x "$WORK/bin/hostname" "$WORK/bin/logger"
hn() { env -i PATH="$PATH" OPENLSC_ROOT="$R" OPENLSC_HOSTNAME_CMD="$WORK/bin/hostname" OPENLSC_LOGGER="$WORK/bin/logger" "${SHCMD[@]}" "$HN" "$@"; }
fresh() {   # a fake root with a MAC and an empty /tmp
    rm -rf "$R"
    mkdir -p "$R/sys/class/net/wlan0" "$R/etc/config" "$R/tmp"
    echo "AA:BB:CC:DD:0E:F1" >"$R/sys/class/net/wlan0/address"
}
snapshot() { (cd "$1" && find . -type f -exec md5sum {} + | sort; find . -exec ls -ld {} + | awk '{ print $1, $NF }' | sort); }

echo "== a fresh install: nothing to migrate"
fresh
eq "show: the OpenLSC default name" "$(hn show)" "openlsc-0ef1"
check "no settings directory is created" test ! -e "$NEW"
eq "migrate alone: exit 0" "$(hn migrate >/dev/null 2>&1; echo $?)" 0
check "still nothing" test ! -e "$NEW"

echo "== an Akam install without a hostname: the Akam default name, base topic and node prefix kept"
fresh
mkdir -p "$OLD"; chmod 700 "$OLD"
printf 'enabled=1\nhost=broker.lan\nport=1883\nuser=cam\n' >"$OLD/mqtt"; chmod 600 "$OLD/mqtt"
printf 'pw\n' >"$OLD/mqtt_pass"; chmod 600 "$OLD/mqtt_pass"
printf 'viewer:akam:0123456789abcdef0123456789abcdef\n' >"$OLD/rtsp_auth"; chmod 600 "$OLD/rtsp_auth"
printf 'server=pool.ntp.org\n' >"$OLD/ntp"
before=$(snapshot "$OLD")
eq "show: the Akam default name is kept" "$(hn show)" "akam-0ef1"
check "the new directory exists" test -d "$NEW" -a ! -L "$NEW"
eq "the hostname is pinned" "$(cat "$NEW/hostname")" "akam-0ef1"
eq "mqtt: old base topic and node prefix appended" "$(cat "$NEW/mqtt")" "$(printf 'enabled=1\nhost=broker.lan\nport=1883\nuser=cam\nbase_topic=akam/akam-0ef1\nnode_prefix=akam')"
eq "mqtt keeps mode 0600" "$(stat -c %a "$NEW/mqtt")" 600
eq "the RTSP file keeps its realm akam" "$(cat "$NEW/rtsp_auth")" "viewer:akam:0123456789abcdef0123456789abcdef"
eq "the directory keeps mode 0700" "$(stat -c %a "$NEW")" 700
eq "mqtt_pass copied with its mode" "$(stat -c %a "$NEW/mqtt_pass")" 600
eq "the old directory is unchanged" "$(snapshot "$OLD")" "$before"
check "no staging directory left" test ! -e "$NEW.new"
check "no lock left" test ! -e "$R/tmp/openlsc_migrate.lock"
check "logged" grep -q "copied" "$R/tmp/openlsc_migrate.log"

echo "== idempotent: a later boot copies nothing again"
hn set garage >/dev/null
echo changed >"$OLD/ntp"
hn apply
eq "the name set after the migration stays" "$(hn show)" "garage"
eq "the old directory is not copied again" "$(cat "$NEW/ntp")" "server=pool.ntp.org"
eq "mqtt pinned only once" "$(grep -c '^node_prefix=' "$NEW/mqtt")" 1

echo "== an Akam install with a hostname and its own base topic"
fresh
mkdir -p "$OLD"
echo Porch >"$OLD/hostname"
printf 'enabled=1\nhost=b\nbase_topic=home/porch' >"$OLD/mqtt"     # no final newline
hn apply
eq "the kernel gets the old name" "$(cat "$WORK/kernel")" "porch"
eq "the stored name is unchanged" "$(cat "$NEW/hostname")" "Porch"
eq "base topic kept, node prefix on a line of its own" "$(cat "$NEW/mqtt")" "$(printf 'enabled=1\nhost=b\nbase_topic=home/porch\nnode_prefix=akam')"

echo "== an Akam install without MQTT: no mqtt file is created"
fresh
mkdir -p "$OLD"; echo cam1 >"$OLD/hostname"
hn show >/dev/null
check "no mqtt" test ! -e "$NEW/mqtt"
eq "hostname copied" "$(cat "$NEW/hostname")" "cam1"

echo "== both directories already there: nothing is touched"
fresh
mkdir -p "$OLD" "$NEW"; echo old >"$OLD/hostname"; echo new1 >"$NEW/hostname"
eq "show: the new directory wins" "$(hn show)" "new1"
check "no mqtt invented" test ! -e "$NEW/mqtt"

echo "== a copy that fails: the boot goes on with the old settings, and the copy is tried again"
fresh
mkdir -p "$OLD"; echo cam2 >"$OLD/hostname"; printf 'enabled=1\nhost=b\n' >"$OLD/mqtt"
mkdir -p "$WORK/failbin"
printf '#!/bin/sh\necho called >> "%s/cp.calls"; exit 1\n' "$WORK" >"$WORK/failbin/cp"; chmod +x "$WORK/failbin/cp"
rm -f "$WORK/cp.calls"
out=$(env -i PATH="$WORK/failbin:$PATH" OPENLSC_ROOT="$R" OPENLSC_HOSTNAME_CMD="$WORK/bin/hostname" OPENLSC_LOGGER="$WORK/bin/logger" "${SHCMD[@]}" "$HN" show 2>/dev/null)
if [ ! -f "$WORK/cp.calls" ]; then
    echo "  skip - this shell runs its own cp applet: the failure case is not testable here"
else
    eq "show still answers, with the old name" "$out" "cam2"
    check "the new name is a symlink to the old directory" test -L "$NEW"
    eq "...pointing at akam" "$(readlink "$NEW")" "akam"
    check "the old mqtt is not pinned (left as it was)" bash -c "! grep -q node_prefix '$OLD/mqtt'"
    check "the failure is logged" grep -q "could not copy" "$R/tmp/openlsc_migrate.log"
    check "no staging directory left" test ! -e "$NEW.new"
    hn show >/dev/null
    check "next boot: a real directory replaces the symlink" test -d "$NEW" -a ! -L "$NEW"
    check "...and it is pinned" grep -qx node_prefix=akam "$NEW/mqtt"
    check "...the old directory is untouched" bash -c "! grep -q node_prefix '$OLD/mqtt' && [ -d '$OLD' ] && [ ! -L '$OLD' ]"
fi

echo "== the boot wrapper migrates before ak_rtsp and its helpers"
W=$REPO/firmware/board/av130/ak_rtsp_wrapper.sh
a=$(grep -n 'openlsc_hostname.sh apply' "$W" | head -n 1 | cut -d: -f1)
b=$(grep -n 'openlsc_net.sh start' "$W" | head -n 1 | cut -d: -f1)
check "hostname apply (which migrates) comes before the helpers" test -n "$a" -a -n "$b" -a "${a:-0}" -lt "${b:-0}"

echo "openlsc_migrate_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
