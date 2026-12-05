#!/bin/sh
# openlsc_wifi_apply.sh RUN_ID [TIMEOUT_SECONDS] -- switch Wi-Fi to the configuration ak_rtsp wrote to
# /tmp/openlsc_wifi_new.conf (SET net.wifi_change, firmware/core/wifi_change.c) and go back to the previous network
# when the new one does not come up within TIMEOUT (ak_rtsp passes 120 s; default 90 s). Started by ak_rtsp in its own session.
# Result (one line, kept in /etc/config so the client can read it after reconnecting, as GET net.wifi_change_result):
#   id=RUN_ID result=OK|REVERTED|REVERTED_NOT_YET_CONNECTED|FAILED_BACKUP|FAILED_WRITE ssid=S ip=A
# "Connected" means: associated to the SSID, an address on wlan0, the default gateway answers a ping and, when the
# camera has a relay identity (/etc/config/openlsc/relay/cert.pem and /usr/bin/camera-relay), the relay client has
# registered again over the new network: the client is restarted once the gateway answers and the change counts only
# when it logs "relay control ready" after that restart. A network without a way to the relay (a guest network
# without internet, a firewall rule) is therefore reverted like a dead one: a camera managed through
# the relay would be unreachable there, and a camera stranded on such a network would need its card or UART.
# BusyBox 1.30.1 sh: no tr, no mktemp, no pgrep. Test hook: OPENLSC_TEST_ROOT prefixes every path
# (tests/openlsc_wifi_apply_test.sh).
RUN_ID=${1:-}
TIMEOUT=${2:-90}
R=${OPENLSC_TEST_ROOT:-}
CONF=$R/etc/config/wpa_supplicant.conf
PREV=$R/etc/config/wpa_supplicant.conf.prev
NEW=$R/tmp/openlsc_wifi_new.conf
RESULT=$R/etc/config/openlsc/wifi_change_result
LOG=$R/tmp/openlsc_wifi_change.log
LOCK=$R/tmp/openlsc_wifi_change.lock
RELAY_DIR=$R/etc/config/openlsc/relay
RELAY_BIN=$R/usr/bin/camera-relay
RELAY_LOG=$R/tmp/relay.log
PATH=$PATH:/bin:/sbin:/usr/bin:/usr/sbin
umask 077

exec </dev/null >>"$LOG" 2>&1
log() { echo "[$(date +%H:%M:%S)] $*"; }

conf_ssid() { sed -n 's/^[[:space:]]*ssid="\(.*\)"[[:space:]]*$/\1/p' "$1" | head -n 1; }

result() {
    _ip=$(ifconfig wlan0 2>/dev/null | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p')
    mkdir -p "${RESULT%/*}"
    printf 'id=%s result=%s ssid=%s ip=%s\n' "$RUN_ID" "$1" "$(conf_ssid "$CONF")" "$_ip" >"$RESULT.tmp"
    chmod 600 "$RESULT.tmp"
    mv -f "$RESULT.tmp" "$RESULT"
    sync
    log "result: $1"
}

# install FILE: make FILE the active configuration, durably.
install_conf() {
    cp "$1" "$CONF.tmp" && chmod 600 "$CONF.tmp" && mv -f "$CONF.tmp" "$CONF" && sync
}

# shellcheck disable=SC2009
dhcp_pids() { ps | grep '[u]dhcpc.*wlan0' | awk '{print $1}'; }

activate() {
    wpa_cli -i wlan0 reconfigure
    for p in $(dhcp_pids); do kill "$p" 2>/dev/null; done
    ifconfig wlan0 0.0.0.0
    udhcpc -i wlan0 -x "hostname:$(openlsc_hostname.sh show 2>/dev/null || echo openlsc)" >/dev/null 2>&1 &
}

relay_on() { [ -f "$RELAY_DIR/cert.pem" ] && [ -x "$RELAY_BIN" ]; }

# kick_relay PHASE: mark the relay log and restart the client (openlsc_relay.sh starts it again within seconds), so
# that it connects over the network just brought up.
kick_relay() {
    relay_on || return 0
    echo "[wifi] mark $RUN_ID $1" >>"$RELAY_LOG"
    killall camera-relay 2>/dev/null
    log "relay client restarted ($1 network)"
}

# relay_back PHASE: the client registered with the relay after the PHASE mark.
relay_back() {
    relay_on || return 0
    awk -v m="[wifi] mark $RUN_ID $1" 'index($0, m) == 1 { s = 1; f = 0; next } s && /relay control ready/ { f = 1 } END { exit !f }' "$RELAY_LOG" 2>/dev/null
}

# connected SSID: associated to SSID, has a fresh lease and the gateway answers.
connected() {
    _st=$(wpa_cli -i wlan0 status 2>/dev/null)
    echo "$_st" | grep -q '^wpa_state=COMPLETED$' || return 1
    [ "$(echo "$_st" | sed -n 's/^ssid=//p')" = "$1" ] || return 1
    ifconfig wlan0 | grep -q 'inet addr:[0-9]' || return 1
    _gw=$(route -n | awk '$1 == "0.0.0.0" {print $2; exit}')
    [ -n "$_gw" ] && ping -c 1 -W 2 "$_gw" >/dev/null 2>&1
}

# wait_connected SSID TIMEOUT PHASE: the link (connected) and then the relay (relay_back), within TIMEOUT seconds.
wait_connected() {
    _n=0
    _kicked=
    while [ "$_n" -lt "$2" ]; do
        if [ -z "$_kicked" ]; then
            if connected "$1"; then
                kick_relay "$3"
                _kicked=1
                relay_on || return 0
            fi
        elif relay_back "$3"; then
            log "relay connected again ($3 network)"
            return 0
        fi
        sleep 3
        _n=$((_n + 3))
    done
    [ -n "$_kicked" ] && log "the link works but the relay did not answer within ${2}s ($3 network)"
    return 1
}

case "$RUN_ID" in '' | *[!A-Za-z0-9._-]*) log "no or bad run id"; rm -f "$NEW"; exit 2 ;; esac
case "$TIMEOUT" in '' | *[!0-9]*) TIMEOUT=90 ;; esac
mkdir "$LOCK" 2>/dev/null || { log "run $RUN_ID: a change is already running"; exit 1; }
trap 'rm -rf "$LOCK"' EXIT
if ! [ -s "$NEW" ] || [ -z "$(conf_ssid "$NEW")" ]; then log "no usable $NEW"; rm -f "$NEW"; exit 2; fi
[ -s "$CONF" ] || { log "no current $CONF"; rm -f "$NEW"; exit 2; }

log "run $RUN_ID: '$(conf_ssid "$CONF")' -> '$(conf_ssid "$NEW")', timeout ${TIMEOUT}s"
if ! { cp "$CONF" "$PREV" && chmod 600 "$PREV" && sync; }; then rm -f "$NEW"; result FAILED_BACKUP; exit 1; fi
install_conf "$NEW" || { cp "$PREV" "$CONF"; sync; rm -f "$NEW"; result FAILED_WRITE; exit 1; }
rm -f "$NEW"
activate

if wait_connected "$(conf_ssid "$CONF")" "$TIMEOUT" new; then
    result OK
    exit 0
fi

log "new network did not come up: going back to '$(conf_ssid "$PREV")'"
install_conf "$PREV"
activate
if wait_connected "$(conf_ssid "$CONF")" "$TIMEOUT" old; then
    result REVERTED
else
    # The previous configuration is in place; openlsc_net.sh keeps retrying it.
    result REVERTED_NOT_YET_CONNECTED
fi
exit 1
