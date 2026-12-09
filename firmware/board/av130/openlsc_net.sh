#!/bin/sh
# openlsc_net.sh -- keep Wi-Fi alive: supervise wpa_supplicant and udhcpc on wlan0 (G03), and restart a frozen ak_rtsp.
#
# Installed as /usr/sbin/openlsc_net.sh (mode 755) and launched detached by ak_rtsp_wrapper.sh, like
# the other helpers. It must NEVER delay or break ak_rtsp: it only sleeps, looks, and (when something is
# really down) restarts a daemon, with a growing delay between two repair attempts.
#
# Usage: openlsc_net.sh [start|status]      (default: start; "start" runs the loop in the foreground,
#                                          the wrapper detaches it)
#
# Every 30 s (OPENLSC_NET_INTERVAL):
#   - no /etc/config/wpa_supplicant.conf  -> does nothing at all (wired or unconfigured camera);
#   - wpa_supplicant for wlan0 and udhcpc for wlan0 must run, and wlan0 must have an IPv4 address;
#   - healthy -> resets its failure state; otherwise repairs, escalating:
#       a daemon missing            -> start it (wpa_supplicant first, then udhcpc);
#       both run but no IPv4 yet    -> 1st attempt only waits (wpa_supplicant may be roaming); then restart
#                                      udhcpc; from the 4th attempt (about 7 minutes) restart wpa_supplicant too.
#     Between two attempts it waits 1, 2, 4, 8 then 10 checks (30 s ... 5 min), so a router that is off
#     for an hour costs one cheap check every 5 minutes, not a restart storm.
#   - every second check (60 s): caps every /tmp/openlsc_*.log (G09, see cap_log), wired camera included.
#   - liveness of the video process, wired camera included (see live_check): the stock watchdog only restarts a process
#     that exited, and ak_rtsp's own stall watchdog (exit 70) runs inside the process, so a deadlock of the whole process
#     (seen with SIGSTOP on a 3215672.3) left the camera without video until a power cycle. Each check asks the control
#     port on 127.0.0.1 ("ak_rtsp ctl GET sys.uptime", at most 8 s); any answer, even "ERR busy", counts as alive.
#     3 checks in a row without an answer from the same process: SIGKILL, and the wrapper starts it again (counted as a
#     crash, so its backoff applies). Stands aside while a flash runs (/tmp/ota.lock, or flash_tool running), while no
#     video process runs (the wrapper and the stock watchdog handle that), and while /tmp/openlsc_live.off exists
#     (a RAM switch for debugging, gone at the next boot).
# BusyBox applets only (no pgrep, no tr, no mktemp). Log: /tmp/openlsc_net.log (capped), and syslog when
# `logger` exists. All paths are prefixed by $OPENLSC_ROOT (empty on the camera) for the host test.

OPENLSC_ROOT=${OPENLSC_ROOT:-}
TMP_DIR=${OPENLSC_TMP_DIR:-$OPENLSC_ROOT/tmp}
WPA_CONF=${OPENLSC_WPA_CONF:-$OPENLSC_ROOT/etc/config/wpa_supplicant.conf}
HOSTNAME_TOOL=${OPENLSC_HOSTNAME_TOOL:-$OPENLSC_ROOT/usr/sbin/openlsc_hostname.sh}
IFACE=${OPENLSC_NET_IFACE:-wlan0}
INTERVAL=${OPENLSC_NET_INTERVAL:-30}
MAX_CYCLES=${OPENLSC_NET_MAX_CYCLES:-0} # 0 = forever (the tests set a number)
LOG=$TMP_DIR/openlsc_net.log
LOGGER=${OPENLSC_LOGGER:-logger}
KILL=${OPENLSC_KILL:-kill}
LOCKDIR=$TMP_DIR/openlsc_net.lock
RTSP_BIN=${OPENLSC_RTSP_BIN:-/usr/bin/ak_rtsp}
PROC_DIR=${OPENLSC_PROC_DIR:-/proc}
LIVE_STRIKES=${OPENLSC_LIVE_STRIKES:-3}
LIVE_TIMEOUT=${OPENLSC_LIVE_TIMEOUT:-8} # seconds for one probe (the ctl client itself gives up after 3 s)
LIVE_OFF=$TMP_DIR/openlsc_live.off
OTA_LOCK=$TMP_DIR/ota.lock
LOG_MAX_LINES=100
LOG_KEEP_LINES=50
LOG_MAX_BYTES=65536

# RAM logs must not grow (G09): /tmp is RAM on this camera. cap_log FILE trims a log IN PLACE to its last 50 lines when it
# passes 100 lines or 64 KiB (the inode stays: a writer may keep the log open with O_APPEND). cap_all_logs does it for
# every /tmp/openlsc_*.log, so the logs that other helpers fill are kept in check too.
cap_log() {
    [ -f "$1" ] || return 0
    if [ "$(wc -l <"$1" 2>/dev/null)" -gt "$LOG_MAX_LINES" ] 2>/dev/null ||
        [ "$(wc -c <"$1" 2>/dev/null)" -gt "$LOG_MAX_BYTES" ] 2>/dev/null; then
        tail -n "$LOG_KEEP_LINES" "$1" >"$1.tmp" 2>/dev/null && cat "$1.tmp" >"$1" 2>/dev/null
        rm -f "$1.tmp"
    fi
    return 0
}

cap_all_logs() {
    for _f in "$TMP_DIR"/openlsc_*.log; do
        cap_log "$_f"
    done
}

log() {
    echo "openlsc_net: $*" >>"$LOG" 2>/dev/null
    if [ "$(wc -l <"$LOG" 2>/dev/null)" -gt "$LOG_MAX_LINES" ] 2>/dev/null; then
        tail -n "$LOG_KEEP_LINES" "$LOG" >"$LOG.tmp" 2>/dev/null && mv -f "$LOG.tmp" "$LOG"
    fi
    command -v "$LOGGER" >/dev/null 2>&1 && "$LOGGER" -t openlsc_net "$*" 2>/dev/null
    return 0
}

# ps|grep with a bracket so the grep line itself never matches (no pgrep on the camera: SC2009 is deliberate).
# shellcheck disable=SC2009
wpa_running() { ps 2>/dev/null | grep -q "[w]pa_supplicant.*$IFACE"; }
# shellcheck disable=SC2009
dhcp_running() { ps 2>/dev/null | grep -q "[u]dhcpc.*$IFACE"; }

has_ipv4() {
    if command -v ifconfig >/dev/null 2>&1; then
        ifconfig "$IFACE" 2>/dev/null | grep -q 'inet addr:[0-9]'
        return $?
    fi
    ip -4 addr show dev "$IFACE" 2>/dev/null | grep -q 'inet [0-9]'
}

kill_daemon() { # $1 = process name pattern ([x]yz form)
    # shellcheck disable=SC2009
    ps 2>/dev/null | grep "$1.*$IFACE" | while read -r _pid _rest; do
        $KILL "$_pid" 2>/dev/null
    done
    sleep 1
}

start_wpa() {
    log "starting wpa_supplicant on $IFACE"
    wpa_supplicant -Dnl80211 -i "$IFACE" -c "$WPA_CONF" -B >/dev/null 2>&1
}

start_dhcp() {
    _hn=
    [ -x "$HOSTNAME_TOOL" ] && _hn=$("$HOSTNAME_TOOL" show 2>/dev/null)
    [ -n "$_hn" ] || _hn=openlsc
    log "starting udhcpc on $IFACE"
    udhcpc -i "$IFACE" -x "hostname:$_hn" >/dev/null 2>&1 &
}

# Cycles to wait after repair attempt number $1 (1-based).
gap_for() {
    case $1 in
        1) _gap=1 ;;
        2) _gap=2 ;;
        3) _gap=4 ;;
        4) _gap=8 ;;
        *) _gap=10 ;;
    esac
}

repair() { # $1 = attempt number
    _w=1
    _d=1
    wpa_running || _w=0
    dhcp_running || _d=0
    if [ "$_w" = 0 ]; then
        start_wpa
        sleep 2
        [ "$_d" = 1 ] && kill_daemon '[u]dhcpc' && _d=0
        dhcp_running || start_dhcp
    elif [ "$_d" = 0 ]; then
        start_dhcp
    elif [ "$1" -le 1 ]; then
        # Both daemons run: wpa_supplicant may be roaming or re-associating and udhcpc retries by itself.
        # The first unhealthy check only observes; nothing is touched before the second.
        log "no IPv4 on $IFACE yet, both daemons run: waiting"
    elif [ "$1" -ge 4 ]; then
        log "no IPv4 on $IFACE after $1 attempts: restarting wpa_supplicant and udhcpc"
        kill_daemon '[u]dhcpc'
        kill_daemon '[w]pa_supplicant'
        start_wpa
        sleep 2
        start_dhcp
    else
        log "no IPv4 on $IFACE: restarting udhcpc"
        kill_daemon '[u]dhcpc'
        start_dhcp
    fi
}

# find_video: sets VP to the pid of the video process: comm "ak_rtsp" with the wrapper as parent. That leaves out the
# short-lived "ak_rtsp ctl" clients of the helper scripts and the kernel log filter (it renames itself openlsc_klog).
# Builtin reads only: no fork per process.
find_video() {
    VP=
    for _d in "$PROC_DIR"/[0-9]*; do
        _cm=
        read -r _cm 2>/dev/null <"$_d/comm" || continue
        [ "$_cm" = ak_rtsp ] || continue
        _pp=
        while read -r _k _v; do
            if [ "$_k" = PPid: ]; then _pp=$_v; break; fi
        done 2>/dev/null <"$_d/status"
        [ -n "$_pp" ] || continue
        _pc=
        read -r _pc 2>/dev/null <"$PROC_DIR/$_pp/comm"
        [ "$_pc" = ak_rtsp_wrapper ] || continue
        VP=${_d##*/}
        return 0
    done
    return 1
}

flash_busy() {
    [ -d "$OTA_LOCK" ] && return 0
    # shellcheck disable=SC2009
    ps 2>/dev/null | grep -q '[f]lash_tool'
}

# live_probe: 0 when the control port gave any answer within LIVE_TIMEOUT seconds. The client runs in the background
# and is killed when it takes longer (a frozen process can leave connect() waiting in the kernel for minutes).
live_probe() {
    _o=$TMP_DIR/openlsc_live.out
    rm -f "$_o"
    "$RTSP_BIN" ctl GET sys.uptime >"$_o" 2>/dev/null &
    _cp=$!
    _i=0
    while kill -0 "$_cp" 2>/dev/null; do
        if [ "$_i" -ge "$LIVE_TIMEOUT" ]; then
            kill -9 "$_cp" 2>/dev/null
            break
        fi
        sleep 1
        _i=$((_i + 1))
    done
    wait "$_cp" 2>/dev/null
    _r=1
    [ -s "$_o" ] && _r=0
    rm -f "$_o"
    return $_r
}

# live_check: one liveness check (state in _lstrike, _lpid).
live_check() {
    if [ -e "$LIVE_OFF" ] || flash_busy || ! find_video; then
        _lstrike=0
        _lpid=
        return 0
    fi
    if live_probe; then
        if [ "$_lstrike" -gt 0 ]; then log "video process $VP answers again after $_lstrike missed check(s)"; fi
        _lstrike=0
        _lpid=$VP
        return 0
    fi
    [ "$VP" = "$_lpid" ] || _lstrike=0 # another process than at the last check: count from zero
    _lpid=$VP
    _lstrike=$((_lstrike + 1))
    log "video process $VP did not answer on the control port ($_lstrike of $LIVE_STRIKES)"
    if [ "$_lstrike" -ge "$LIVE_STRIKES" ]; then
        log "video process $VP hung: killing it, the wrapper starts it again"
        $KILL -9 "$VP" 2>/dev/null
        _lstrike=0
        _lpid=
    fi
    return 0
}

take_lock() {
    mkdir -p "$TMP_DIR" 2>/dev/null
    if ! mkdir "$LOCKDIR" 2>/dev/null; then
        _lp=
        read -r _lp 2>/dev/null <"$LOCKDIR/pid"
        case "$_lp" in '' | *[!0-9]*) _lp= ;; esac
        if [ -n "$_lp" ] && kill -0 "$_lp" 2>/dev/null &&
            grep -qa openlsc_net "${OPENLSC_PROC_DIR:-/proc}/$_lp/cmdline" 2>/dev/null; then
            return 1 # another supervisor runs
        fi
        rm -rf "$LOCKDIR"
        mkdir "$LOCKDIR" 2>/dev/null || return 1
    fi
    echo $$ >"$LOCKDIR/pid"
    return 0
}

do_start() {
    if ! take_lock; then
        log "another instance holds the lock, exiting"
        return 0
    fi
    trap 'rm -rf "$LOCKDIR"' EXIT
    trap 'exit 0' INT TERM HUP
    log "start (pid $$, every ${INTERVAL}s)"
    _fails=0   # consecutive unhealthy checks
    _attempt=0 # repair attempts of the current outage
    _skip=0    # checks to let pass before the next attempt
    _lstrike=0 # liveness: consecutive checks without an answer from the video process
    _lpid=
    _n=0
    while :; do
        sleep "$INTERVAL" # first: the wrapper is bringing Wi-Fi up itself right now
        _n=$((_n + 1))
        if [ -f "$WPA_CONF" ]; then
            if wpa_running && dhcp_running && has_ipv4; then
                if [ "$_fails" -gt 0 ]; then log "network back after $_fails unhealthy check(s)"; fi
                _fails=0
                _attempt=0
                _skip=0
            else
                _fails=$((_fails + 1))
                if [ "$_skip" -gt 0 ]; then
                    _skip=$((_skip - 1))
                else
                    _attempt=$((_attempt + 1))
                    log "unhealthy (check $_fails): wpa_supplicant/udhcpc/IPv4 missing, repair attempt $_attempt"
                    repair "$_attempt"
                    gap_for "$_attempt"
                    _skip=$_gap
                fi
            fi
        fi
        live_check
        [ $((_n % 2)) -eq 0 ] && cap_all_logs
        if [ "$MAX_CYCLES" -gt 0 ] && [ "$_n" -ge "$MAX_CYCLES" ]; then break; fi
    done
    return 0
}

do_status() {
    _lp=
    read -r _lp 2>/dev/null <"$LOCKDIR/pid"
    case "$_lp" in '' | *[!0-9]*) _lp= ;; esac
    if [ -n "$_lp" ] && kill -0 "$_lp" 2>/dev/null; then
        echo "openlsc_net: supervisor running (pid $_lp)"
        return 0
    fi
    echo "openlsc_net: supervisor not running"
    return 1
}

case "${1:-start}" in
    start)
        do_start
        exit 0
        ;;
    status)
        do_status
        exit $?
        ;;
    *)
        echo "usage: $0 [start|status]" >&2
        exit 2
        ;;
esac
