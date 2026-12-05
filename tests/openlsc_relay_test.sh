#!/usr/bin/env bash
# Host tests for openlsc_relay.sh (camera relay supervisor), run under the pinned BusyBox sh when available.
# camera-relay, sleep and logger are stubs: nothing touches the network.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
RELAY=$REPO/firmware/board/av130/openlsc_relay.sh
WRAP=$REPO/firmware/board/av130/ak_rtsp_wrapper.sh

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
eq() { if [ "$2" = "$3" ]; then ok "$1"; else ko "$1 (got '$2', want '$3')"; fi; }

ROOT=$WORK/root
FAKE=$WORK/fake
mkdir -p "$ROOT/tmp" "$ROOT/proc" "$ROOT/usr/bin" "$FAKE"
echo "100.00 50.00" >"$ROOT/proc/uptime"
# the client stub records its arguments, advances the fake uptime by $FAKE/runs_for seconds and exits 1
cat >"$ROOT/usr/bin/camera-relay" <<'EOF'
#!/bin/sh
echo "$*" >>"$FAKE/calls"
read -r up _ <"$OPENLSC_PROC_DIR/uptime"; up=${up%%.*}
echo "$((up + $(cat "$FAKE/runs_for" 2>/dev/null || echo 1))).00 0" >"$OPENLSC_PROC_DIR/uptime"
echo "client output line"
exit 1
EOF
chmod 755 "$ROOT/usr/bin/camera-relay"
cat >"$WORK/sleep" <<'EOF'
#!/bin/sh
echo "$1" >>"$FAKE/sleeps"
EOF
chmod 755 "$WORK/sleep"

run_relay() { # CYCLES ARGS...
    local cycles=$1; shift
    FAKE=$FAKE OPENLSC_ROOT=$ROOT OPENLSC_PROC_DIR=$ROOT/proc OPENLSC_SLEEP=$WORK/sleep OPENLSC_LOGGER=/nonexistent \
        OPENLSC_RELAY_MAX_CYCLES=$cycles "${SHCMD[@]}" "$RELAY" "$@"
}
reset() { rm -f "$FAKE"/calls "$FAKE"/sleeps "$ROOT/tmp/relay.log"; rm -rf "$ROOT/tmp/openlsc_relay.lock"; }

echo "no identity: nothing starts, checked every 60 s"
reset
run_relay 3 run
eq "client never started" "$([ -f "$FAKE/calls" ] && echo started || echo none)" "none"
eq "sleeps" "$(tr '\n' ' ' <"$FAKE/sleeps")" "60 60 60 "
eq "said once" "$(grep -c 'no identity' "$ROOT/tmp/relay.log")" "1"
eq "lock released" "$([ -e "$ROOT/tmp/openlsc_relay.lock" ] && echo held || echo free)" "free"

echo "identity without an address: nothing starts (there is no built-in relay)"
D=$ROOT/etc/config/openlsc/relay
mkdir -p "$D"
for f in ca.pem cert.pem key.pem; do echo x >"$D/$f"; done
reset
run_relay 2 run
eq "client never started" "$([ -f "$FAKE/calls" ] && echo started || echo none)" "none"
eq "sleeps" "$(tr '\n' ' ' <"$FAKE/sleeps")" "60 60 "
eq "said once" "$(grep -c 'no relay address' "$ROOT/tmp/relay.log")" "1"

echo "identity and address: the client gets them"
printf 'relay.example:443\n' >"$D/address"
reset
run_relay 1 run
eq "arguments" "$(cat "$FAKE/calls")" "camera -address relay.example:443 -rtsp-port 554 -ca $D/ca.pem -cert $D/cert.pem -key $D/key.pem"
if grep -q "client output line" "$ROOT/tmp/relay.log"; then ok "client output in the log"; else ko "client output in the log"; fi

echo "time-key and address files"
printf 'ABCdef0123\n' >"$D/time-key"
printf 'relay.example:7443 trailing\n' >"$D/address"
reset
run_relay 1 run
eq "arguments" "$(cat "$FAKE/calls")" "camera -address relay.example:7443 -rtsp-port 554 -time-key-sha256 ABCdef0123 -ca $D/ca.pem -cert $D/cert.pem -key $D/key.pem"
printf 'relay.example\n' >"$D/server-name"
printf '192.0.2.7:443\n' >"$D/address"
reset
run_relay 1 run
eq "server name" "$(cat "$FAKE/calls")" "camera -address 192.0.2.7:443 -rtsp-port 554 -server-name relay.example -time-key-sha256 ABCdef0123 -ca $D/ca.pem -cert $D/cert.pem -key $D/key.pem"
rm -f "$D/server-name"
for bad in '-evil' 'relay.example' ':443' 'relay.example:' 'a;b:1'; do
    printf '%s\n' "$bad" >"$D/address"
    reset
    run_relay 1 run
    eq "bad address '$bad': not started" "$([ -f "$FAKE/calls" ] && echo started || echo none)" "none"
done
eq "bad address logged" "$(grep -c 'address file ignored' "$ROOT/tmp/relay.log")" "1"
printf 'relay.example:443\n' >"$D/address"
printf 'not;hex\n' >"$D/time-key"
printf -- '-x\n' >"$D/server-name"
reset
run_relay 1 run
eq "bad time-key and server-name ignored" "$(cat "$FAKE/calls")" "camera -address relay.example:443 -rtsp-port 554 -ca $D/ca.pem -cert $D/cert.pem -key $D/key.pem"
rm -f "$D/time-key" "$D/server-name"

echo "backoff: 5 10 30 60 60, reset after a stable run"
reset
echo 1 >"$FAKE/runs_for"
run_relay 5 run
eq "short runs" "$(tr '\n' ' ' <"$FAKE/sleeps")" "5 10 30 60 60 "
reset
echo 700 >"$FAKE/runs_for"
run_relay 3 run
eq "stable runs" "$(tr '\n' ' ' <"$FAKE/sleeps")" "5 5 5 "
rm -f "$FAKE/runs_for"

echo "log trimmed at start"
reset
head -c 100000 /dev/zero | tr '\0' 'a' >"$ROOT/tmp/relay.log"
run_relay 1 run
size=$(wc -c <"$ROOT/tmp/relay.log")
if [ "$size" -lt 34000 ]; then ok "log trimmed ($size bytes)"; else ko "log not trimmed ($size bytes)"; fi

echo "single instance"
reset
mkdir -p "$ROOT/tmp/openlsc_relay.lock"
echo $$ >"$ROOT/tmp/openlsc_relay.lock/pid"
out=$(run_relay 1 run 2>&1)
eq "second loop refuses" "$out" "openlsc_relay: already running"
eq "client not started twice" "$([ -f "$FAKE/calls" ] && echo started || echo none)" "none"
echo 999999 >"$ROOT/tmp/openlsc_relay.lock/pid"
run_relay 1 run
eq "stale lock taken over" "$([ -f "$FAKE/calls" ] && echo started || echo none)" "started"

echo "usage and status"
run_relay 1 bogus >/dev/null 2>&1; eq "usage exit" "$?" "2"
out=$(run_relay 1 status)
case "$out" in *"identity: present"*"loop: not running"*) ok "status" ;; *) ko "status: $out" ;; esac

echo "wrapper starts the helper detached"
if grep -q '/usr/sbin/openlsc_relay.sh start </dev/null >/dev/null 2>&1 &' "$WRAP"; then ok "wrapper launch line"; else ko "wrapper launch line"; fi

echo "openlsc_relay: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
