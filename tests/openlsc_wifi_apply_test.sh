#!/usr/bin/env bash
# Host test of firmware/board/av130/openlsc_wifi_apply.sh (the Wi-Fi switch started by SET net.wifi_change):
# wpa_cli, ifconfig, route, ping, udhcpc, ps, sleep and killall are stubs; "$WORK/reachable" names the SSIDs that
# connect, "$WORK/relay_ok" those from which the relay client registers again after a restart (killall).
set -uo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
SCRIPT=$REPO/firmware/board/av130/openlsc_wifi_apply.sh
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
eq() { if [ "$2" = "$3" ]; then ok "$1"; else ko "$1 (got '$2', want '$3')"; fi; }

R=$WORK/root
B=$WORK/bin
mkdir -p "$B"
export WORK R
# wpa_cli status: associated to the configured SSID when it is listed in $WORK/reachable
cat >"$B/wpa_cli" <<'EOF'
#!/bin/sh
case "$*" in
    *status*) s=$(sed -n 's/^[[:space:]]*ssid="\(.*\)"[[:space:]]*$/\1/p' "$R/etc/config/wpa_supplicant.conf" | head -1)
              if grep -qxF "$s" "$WORK/reachable" 2>/dev/null; then printf 'wpa_state=COMPLETED\nssid=%s\n' "$s"; else echo wpa_state=SCANNING; fi ;;
    *reconfigure*) echo "reconfigure" >>"$WORK/calls"; echo OK ;;
esac
EOF
cat >"$B/ifconfig" <<'EOF'
#!/bin/sh
[ "$#" -gt 1 ] && exit 0
echo "wlan0     Link encap:Ethernet"; echo "          inet addr:10.0.0.5  Bcast:10.0.0.255"
EOF
printf '#!/bin/sh\necho "0.0.0.0 10.0.0.1 0.0.0.0 UG 0 0 0 wlan0"\n' >"$B/route"
printf '#!/bin/sh\nexit 0\n' >"$B/ping"
printf '#!/bin/sh\nexit 0\n' >"$B/udhcpc"
printf '#!/bin/sh\nexit 0\n' >"$B/sleep"
printf '#!/bin/sh\necho "PID USER COMMAND"\n' >"$B/ps"
printf '#!/bin/sh\nexit 0\n' >"$B/sync"
# killall camera-relay: the restarted client registers when the active SSID is in $WORK/relay_ok
cat >"$B/killall" <<'EOF'
#!/bin/sh
echo "killall $*" >>"$WORK/calls"
s=$(sed -n 's/^[[:space:]]*ssid="\(.*\)"[[:space:]]*$/\1/p' "$R/etc/config/wpa_supplicant.conf" | head -1)
if grep -qxF "$s" "$WORK/relay_ok" 2>/dev/null; then echo "[relay] relay control ready" >>"$R/tmp/relay.log"; fi
EOF
chmod 755 "$B"/*

conf() { printf 'ctrl_interface=/var/run/wpa_supplicant\nnetwork={\n    ssid="%s"\n    psk=%s\n}\n' "$1" "$2"; }
setup() { # CURRENT NEW (with a relay identity; norelay removes it)
    rm -rf "$R"; mkdir -p "$R/etc/config/openlsc/relay" "$R/tmp" "$R/usr/bin"
    : >"$R/etc/config/openlsc/relay/cert.pem"; printf '#!/bin/sh\n' >"$R/usr/bin/camera-relay"; chmod 755 "$R/usr/bin/camera-relay"
    echo "[relay] relay control ready" >"$R/tmp/relay.log" # from before the change: must not count
    conf "$1" aaaa >"$R/etc/config/wpa_supplicant.conf"
    [ -z "$2" ] || conf "$2" bbbb >"$R/tmp/openlsc_wifi_new.conf"
    : >"$WORK/calls"
}
run() { PATH="$B:$PATH" OPENLSC_TEST_ROOT=$R sh "$SCRIPT" "$@"; }
res() { cat "$R/etc/config/openlsc/wifi_change_result" 2>/dev/null; }
active() { sed -n 's/^[[:space:]]*ssid="\(.*\)"[[:space:]]*$/\1/p' "$R/etc/config/wpa_supplicant.conf"; }

echo "new network comes up, relay reachable"
setup Home "Guest Net"; printf 'Home\nGuest Net\n' >"$WORK/reachable"; printf 'Home\nGuest Net\n' >"$WORK/relay_ok"
run r1 9; eq "exit 0" "$?" 0
eq "result" "$(res)" "id=r1 result=OK ssid=Guest Net ip=10.0.0.5"
eq "active is the new one" "$(active)" "Guest Net"
eq "previous kept" "$(sed -n 's/.*ssid="\(.*\)"/\1/p' "$R/etc/config/wpa_supplicant.conf.prev")" Home
eq "new file removed" "$([ -e "$R/tmp/openlsc_wifi_new.conf" ] && echo left || echo gone)" gone
eq "conf mode 600" "$(stat -c %a "$R/etc/config/wpa_supplicant.conf")" 600
eq "result mode 600" "$(stat -c %a "$R/etc/config/openlsc/wifi_change_result")" 600
eq "lock released" "$([ -e "$R/tmp/openlsc_wifi_change.lock" ] && echo held || echo free)" free

eq "relay client restarted once" "$(grep -c 'killall camera-relay' "$WORK/calls")" 1

echo "new network works but has no way to the relay: reverted"
setup Home Walled; printf 'Home\nWalled\n' >"$WORK/reachable"; printf 'Home\n' >"$WORK/relay_ok"
run r7 9; eq "exit 1" "$?" 1
eq "result" "$(res)" "id=r7 result=REVERTED ssid=Home ip=10.0.0.5"
eq "active is the old one" "$(active)" Home
if grep -q "the link works but the relay did not answer" "$R/tmp/openlsc_wifi_change.log"; then ok "logged why"; else ko "logged why"; fi

echo "neither network reaches the relay"
setup Home Walled; printf 'Home\nWalled\n' >"$WORK/reachable"; : >"$WORK/relay_ok"
run r8 9; eq "exit 1" "$?" 1
eq "result" "$(res)" "id=r8 result=REVERTED_NOT_YET_CONNECTED ssid=Home ip=10.0.0.5"

echo "no relay identity: the link alone decides"
setup Home "Guest Net"; rm "$R/etc/config/openlsc/relay/cert.pem"; printf 'Home\nGuest Net\n' >"$WORK/reachable"; : >"$WORK/relay_ok"
run r9 9; eq "exit 0" "$?" 0
eq "result" "$(res)" "id=r9 result=OK ssid=Guest Net ip=10.0.0.5"
eq "relay not touched" "$(grep -c killall "$WORK/calls")" 0

echo "new network does not come up: reverted"
setup Home Nowhere; printf 'Home\n' >"$WORK/reachable"; printf 'Home\n' >"$WORK/relay_ok"
run r2 9; eq "exit 1" "$?" 1
eq "result" "$(res)" "id=r2 result=REVERTED ssid=Home ip=10.0.0.5"
eq "active is the old one" "$(active)" Home
eq "reconfigured twice" "$(grep -c reconfigure "$WORK/calls")" 2

echo "neither comes up"
setup Home Nowhere; : >"$WORK/reachable"
run r3 6; eq "exit 1" "$?" 1
eq "result" "$(res)" "id=r3 result=REVERTED_NOT_YET_CONNECTED ssid=Home ip=10.0.0.5"
eq "active is the old one" "$(active)" Home

echo "refusals"
setup Home ""; run r4 6; eq "no new file: exit 2" "$?" 2
eq "no result written" "$(res)" ""
setup Home Guest; run 'r;5' 6; eq "bad run id: exit 2" "$?" 2
eq "bad run id: new file removed (it holds the key)" "$([ -e "$R/tmp/openlsc_wifi_new.conf" ] && echo left || echo gone)" gone
setup Home Guest; mkdir "$R/tmp/openlsc_wifi_change.lock"; run r6 6; eq "busy: exit 1" "$?" 1
eq "busy: config unchanged" "$(active)" Home
eq "busy: lock of the other run kept" "$([ -d "$R/tmp/openlsc_wifi_change.lock" ] && echo held || echo free)" held

echo "openlsc_wifi_apply: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
