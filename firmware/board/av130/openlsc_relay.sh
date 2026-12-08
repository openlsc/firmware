#!/bin/sh
# openlsc_relay.sh -- keeps the camera relay client running: optional remote access through a relay the owner runs.
#
# Installed as /usr/sbin/openlsc_relay.sh (mode 755):
#   openlsc_relay.sh start    start the loop below, detached (ak_rtsp_wrapper.sh does this at boot); a no-op when it runs
#   openlsc_relay.sh run      the loop itself, in the foreground
#   openlsc_relay.sh status   identity present or not, whether the loop runs, the last log lines
# Exit status: 0 ok, 1 failure, 2 usage.
#
# The client is /usr/bin/camera-relay (firmware/relay: static, ARMv5, mbedTLS TLS 1.3 client). It dials the relay
# with a client certificate; the relay pairs it with the owner's consumer, which reaches the control port (8091),
# RTSP (554 on this board: RTSP_SERVER_PORT of ak_rtsp.h; the client's default 8554 is the AV100's) and the clip
# server (8092, AV100 only) through it. ak_rtsp sees those connections as local (127.0.0.1), which is what lets the
# owner's server use the loopback-only commands (ota.start, net.wifi_change). Protocol: the header of firmware/relay/relay.c.
#
# Identity: /etc/config/openlsc/relay/ (CONFIG partition, persistent; directory 0700, keys 0600):
#   ca.pem cert.pem key.pem   required: the relay CA and this camera's certificate and key
#   time-key                  optional: SHA-256 (hex) of the relay's public key, so a camera whose clock is unset
#                             (no RTC) can take the time from the relay for its certificate checks
#   address                   required: HOST:PORT of the relay (there is no built-in relay)
#   server-name               optional: the name in the relay's certificate (default: HOST of the address)
# Without the three required files and an address nothing starts and nothing touches the network; the loop looks again every 60 s,
# so an identity installed later is picked up without a reboot.
#
# Restarts: the client reconnects by itself while it runs; when it exits the loop waits 5, 10, 30 then 60 s (a run of
# 10 minutes or more resets that) and starts it again. Log: /tmp/relay.log (RAM; the client's own output and one
# line per start and exit, trimmed to the last 32 KB at each start), and syslog when `logger` exists.
#
# POSIX sh for the camera's BusyBox 1.30.1. All paths are prefixed by $OPENLSC_ROOT (empty on the camera) and the
# commands are overridable, so tests/openlsc_relay_test.sh can run it with stubs.

OPENLSC_ROOT=${OPENLSC_ROOT:-}
RELAY_DIR=${OPENLSC_RELAY_DIR:-$OPENLSC_ROOT/etc/config/openlsc/relay}
TMP_DIR=${OPENLSC_TMP_DIR:-$OPENLSC_ROOT/tmp}
RELAY_BIN=${OPENLSC_RELAY_BIN:-$OPENLSC_ROOT/usr/bin/camera-relay}
LOG=${OPENLSC_RELAY_LOG:-$TMP_DIR/relay.log}
LOCKDIR=$TMP_DIR/openlsc_relay.lock
LOGGER=${OPENLSC_LOGGER:-logger}
SLEEP=${OPENLSC_SLEEP:-sleep}
PROC_DIR=${OPENLSC_PROC_DIR:-$OPENLSC_ROOT/proc}
MAX_CYCLES=${OPENLSC_RELAY_MAX_CYCLES:-0} # 0 = forever (the tests set a number)
STABLE_S=600
LOG_KEEP=32768
RTSP_PORT=554 # ak_rtsp on the AV130 (ak_rtsp.h); the client's default 8554 is the AV100's

log() {
    echo "openlsc_relay: $*" >>"$LOG" 2>/dev/null
    command -v "$LOGGER" >/dev/null 2>&1 && "$LOGGER" -t openlsc_relay "$*" 2>/dev/null
    return 0
}

usage() {
    echo "usage: $0 start | run | status" >&2
    exit 2
}

uptime_s() {
    _up=0
    read -r _up _ <"$PROC_DIR/uptime" 2>/dev/null
    _up=${_up%%.*}
    case "$_up" in '' | *[!0-9]*) _up=0 ;; esac
    echo "$_up"
}

# identity: 0 when the three required files are there and not empty.
identity() {
    [ -s "$RELAY_DIR/ca.pem" ] && [ -s "$RELAY_DIR/cert.pem" ] && [ -s "$RELAY_DIR/key.pem" ]
}

# first_word FILE: the first word of the file's first line, empty when missing.
first_word() {
    _w=
    [ -r "$1" ] && read -r _w _ <"$1" 2>/dev/null
    echo "$_w"
}

running() {
    [ -r "$LOCKDIR/pid" ] || return 1
    read -r _pid <"$LOCKDIR/pid" 2>/dev/null
    case "$_pid" in '' | *[!0-9]*) return 1 ;; esac
    kill -0 "$_pid" 2>/dev/null
}

trim_log() {
    [ -f "$LOG" ] || return 0
    _size=$(wc -c <"$LOG" 2>/dev/null)
    _size=${_size##* } # some wc pad with spaces
    case "$_size" in '' | *[!0-9]*) return 0 ;; esac
    if [ "$_size" -gt "$LOG_KEEP" ]; then
        tail -c "$LOG_KEEP" "$LOG" >"$LOG.tmp" 2>/dev/null && mv -f "$LOG.tmp" "$LOG"
    fi
    return 0
}

run() {
    if ! mkdir "$LOCKDIR" 2>/dev/null; then
        if running; then
            echo "openlsc_relay: already running" >&2
            return 0
        fi
        rm -rf "$LOCKDIR"
        if ! mkdir "$LOCKDIR" 2>/dev/null; then
            echo "openlsc_relay: cannot take $LOCKDIR" >&2
            return 1
        fi
    fi
    echo $$ >"$LOCKDIR/pid"
    trap 'rm -rf "$LOCKDIR"; exit 0' INT TERM
    _n=0
    _cycles=0
    _said_missing=
    while :; do
        _bad=
        _addr=
        if [ ! -x "$RELAY_BIN" ]; then
            _bad="no client at $RELAY_BIN: not started"
        elif ! identity; then
            _bad="no identity in $RELAY_DIR (ca.pem, cert.pem, key.pem): not started"
        else
            _addr=$(first_word "$RELAY_DIR/address")
            case "$_addr" in
                '') _bad="no relay address in $RELAY_DIR/address: not started" ;;
                -* | :* | *: | *[!A-Za-z0-9.:-]*) _bad="address file ignored (not HOST:PORT): not started" ;;
                *:*) ;;
                *) _bad="address file ignored (not HOST:PORT): not started" ;;
            esac
        fi
        if [ -n "$_bad" ]; then
            [ -n "$_said_missing" ] || log "$_bad"
            _said_missing=1
            "$SLEEP" 60
        else
            _said_missing=
            _name=$(first_word "$RELAY_DIR/server-name")
            case "$_name" in -* | *[!A-Za-z0-9.-]*) log "server-name ignored (not a host name)"; _name= ;; esac
            _tk=$(first_word "$RELAY_DIR/time-key")
            case "$_tk" in *[!0-9a-fA-F]*) log "time-key ignored (not hex)"; _tk= ;; esac
            trim_log
            log "starting the client (relay $_addr)"
            _t0=$(uptime_s)
            set -- camera -address "$_addr" -rtsp-port "$RTSP_PORT"
            [ -z "$_name" ] || set -- "$@" -server-name "$_name"
            [ -z "$_tk" ] || set -- "$@" -time-key-sha256 "$_tk"
            "$RELAY_BIN" "$@" -ca "$RELAY_DIR/ca.pem" -cert "$RELAY_DIR/cert.pem" -key "$RELAY_DIR/key.pem" \
                </dev/null >>"$LOG" 2>&1
            _rc=$?
            _ran=$(($(uptime_s) - _t0))
            [ "$_ran" -lt "$STABLE_S" ] || _n=0
            _n=$((_n + 1))
            case "$_n" in
                1) _delay=5 ;;
                2) _delay=10 ;;
                3) _delay=30 ;;
                *) _delay=60 ;;
            esac
            log "client exited (status $_rc after ${_ran}s), again in ${_delay}s"
            "$SLEEP" "$_delay"
        fi
        _cycles=$((_cycles + 1))
        if [ "$MAX_CYCLES" -gt 0 ] && [ "$_cycles" -ge "$MAX_CYCLES" ]; then
            break
        fi
    done
    rm -rf "$LOCKDIR"
    return 0
}

case "${1:-}" in
    start)
        running && exit 0
        ( "$0" run </dev/null >/dev/null 2>&1 & )
        exit 0
        ;;
    run)
        run
        exit $?
        ;;
    status)
        if identity; then echo "identity: present ($RELAY_DIR)"; else echo "identity: missing ($RELAY_DIR)"; fi
        if running; then echo "loop: running"; else echo "loop: not running"; fi
        [ -f "$LOG" ] && tail -n 5 "$LOG"
        exit 0
        ;;
    *) usage ;;
esac
