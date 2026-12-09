#!/usr/bin/env bash
# Host tests for openlsc_net.sh (camera Wi-Fi supervisor), run under the pinned BusyBox sh when available.
# ps, wpa_supplicant, udhcpc, ifconfig, kill, sleep and logger are stubs driven by files in a work dir:
# nothing touches a real process or network.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
NET=$REPO/firmware/board/av130/openlsc_net.sh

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

STUBS=$WORK/stubs
mkdir -p "$STUBS"
# State files in $FAKE: wpa_up, dhcp_up, ip_up. Calls are appended to $FAKE/calls.
cat >"$STUBS/ps" <<'EOF'
#!/bin/sh
echo "  PID USER       VSZ STAT COMMAND"
echo "    1 root      1000 S    init"
[ -e "$FAKE/wpa_up" ] && echo "  101 root      3000 S    wpa_supplicant -Dnl80211 -i wlan0 -c /etc/config/wpa_supplicant.conf -B"
[ -e "$FAKE/dhcp_up" ] && echo "  102 root      1000 S    udhcpc -i wlan0 -x hostname:openlsc"
echo "  103 root      1000 S    grep wpa_supplicant"
[ -e "$FAKE/flash_up" ] && echo "  104 root      1000 S    /tmp/openlsc_ota/flash_tool --diff /tmp/openlsc_ota/image /dev/mtd7"
exit 0
EOF
cat >"$STUBS/wpa_supplicant" <<'EOF'
#!/bin/sh
echo "wpa_supplicant $*" >>"$FAKE/calls"
[ -n "${FAKE_WPA_FAIL:-}" ] || : >"$FAKE/wpa_up"
exit 0
EOF
cat >"$STUBS/udhcpc" <<'EOF'
#!/bin/sh
echo "udhcpc $*" >>"$FAKE/calls"
: >"$FAKE/dhcp_up"
[ -n "${FAKE_DHCP_NOIP:-}" ] || : >"$FAKE/ip_up"
exit 0
EOF
cat >"$STUBS/kill" <<'EOF'
#!/bin/sh
echo "kill $*" >>"$FAKE/calls"
case "$1" in
    101) rm -f "$FAKE/wpa_up" ;;
    102) rm -f "$FAKE/dhcp_up" "$FAKE/ip_up" ;;
esac
exit 0
EOF
cat >"$STUBS/ifconfig" <<'EOF'
#!/bin/sh
echo "wlan0     Link encap:Ethernet  HWaddr 00:11:22:33:44:55"
[ -e "$FAKE/ip_up" ] && echo "          inet addr:192.0.2.50  Bcast:192.0.2.255  Mask:255.255.255.0"
exit 0
EOF
cat >"$STUBS/sleep" <<'EOF'
#!/bin/sh
echo "sleep $*" >>"$FAKE/calls"
exit 0
EOF
cat >"$STUBS/logger" <<'EOF'
#!/bin/sh
echo "logger $*" >>"$FAKE/calls"
exit 0
EOF
# "ak_rtsp ctl ...": answers unless $FAKE/silent_n holds a count of checks to stay silent; $FAKE/ctl_hang blocks it
# (opening a FIFO nobody writes); $FAKE/rotate swaps the video process between pid 501 and 502 at every call.
cat >"$STUBS/fake_ak_rtsp" <<'EOF'
#!/bin/sh
echo "ctl $*" >>"$FAKE/calls"
if [ -e "$FAKE/rotate" ]; then
    if [ -d "$FAKE_PROC/501" ]; then mv "$FAKE_PROC/501" "$FAKE_PROC/502"; else mv "$FAKE_PROC/502" "$FAKE_PROC/501"; fi
fi
[ -e "$FAKE/ctl_hang" ] && exec 3<"$FAKE/fifo"
if [ -s "$FAKE/silent_n" ]; then
    read -r n <"$FAKE/silent_n"
    if [ "$n" -gt 0 ]; then echo $((n - 1)) >"$FAKE/silent_n"; exit 1; fi
fi
echo "sys.uptime=42"
EOF
chmod +x "$STUBS"/*

# new_env NAME : fresh FAKE dir, tmp dir, conf present
new_env() {
    E=$WORK/$1
    mkdir -p "$E/fake" "$E/tmp" "$E/etc/config"
    echo 'ctrl_interface=/var/run' >"$E/etc/config/wpa_supplicant.conf"
    : >"$E/fake/calls"
}
# run_net CYCLES [env...]: run the supervisor for CYCLES checks
run_net() {
    _c=$1
    shift
    env FAKE="$E/fake" OPENLSC_ROOT="$E" OPENLSC_TMP_DIR="$E/tmp" OPENLSC_NET_MAX_CYCLES="$_c" OPENLSC_KILL="$STUBS/kill" \
        OPENLSC_LOGGER="${LOGGER_FOR_TEST:-$STUBS/logger}" PATH="$STUBS:$PATH" "$@" \
        "${SHCMD[@]}" "$NET" start 2>&1
}
count() { grep -c "$1" "$E/fake/calls" 2>/dev/null || true; }
lc() { grep -c "$1" "$E/tmp/openlsc_net.log" 2>/dev/null || true; }

# 1. no wpa_supplicant.conf: touches nothing
new_env noconf
rm -f "$E/etc/config/wpa_supplicant.conf"
run_net 3 >/dev/null
eq "no conf: wpa_supplicant never started" "$(count '^wpa_supplicant')" 0
eq "no conf: udhcpc never started" "$(count '^udhcpc')" 0
eq "no conf: nothing killed" "$(count '^kill')" 0
eq "no conf: only sleeps of 30 s" "$(grep -vc '^sleep 30$\|^logger' "$E/fake/calls")" 0

# 2. healthy: no action
new_env healthy
: >"$E/fake/wpa_up"; : >"$E/fake/dhcp_up"; : >"$E/fake/ip_up"
run_net 5 >/dev/null
eq "healthy: wpa not started" "$(count '^wpa_supplicant')" 0
eq "healthy: udhcpc not started" "$(count '^udhcpc')" 0
eq "healthy: 5 sleeps of 30 s (low CPU loop)" "$(count '^sleep 30$')" 5
eq "healthy: first call is the sleep (never races the wrapper bring-up)" "$(grep -v "^logger" "$E/fake/calls" | head -1)" "sleep 30"

# 3. everything down: both daemons started, with the hostname helper absent -> "openlsc"
new_env alldown
run_net 2 >/dev/null
eq "all down: wpa_supplicant started once" "$(count '^wpa_supplicant')" 1
case $(grep '^wpa_supplicant' "$E/fake/calls") in
    *"-Dnl80211 -i wlan0 -c $E/etc/config/wpa_supplicant.conf -B"*) ok "all down: wpa_supplicant command line" ;;
    *) ko "all down: wpa_supplicant command line ($(grep '^wpa_supplicant' "$E/fake/calls"))" ;;
esac
eq "all down: udhcpc started once" "$(count '^udhcpc')" 1
case $(grep '^udhcpc' "$E/fake/calls") in
    *"-i wlan0 -x hostname:openlsc"*) ok "all down: udhcpc with the default DHCP hostname" ;;
    *) ko "all down: udhcpc command line" ;;
esac
eq "all down then healthy on the next check: no second start" "$(count '^wpa_supplicant')" 1
eq "recovery is logged" "$(lc 'network back')" 1
eq "events go to syslog when logger exists" "$(( $(count '^logger') > 0 ))" 1

# 4. udhcpc dead only: only udhcpc is started
new_env dhcpdead
: >"$E/fake/wpa_up"
run_net 1 >/dev/null
eq "udhcpc dead: wpa_supplicant left alone" "$(count '^wpa_supplicant')" 0
eq "udhcpc dead: udhcpc restarted" "$(count '^udhcpc')" 1

# 5. wpa_supplicant dead only: restarted, udhcpc restarted too (fresh association)
new_env wpadead
: >"$E/fake/dhcp_up"
run_net 1 >/dev/null
eq "wpa dead: wpa_supplicant restarted" "$(count '^wpa_supplicant')" 1
eq "wpa dead: stale udhcpc killed" "$(count '^kill 102')" 1
eq "wpa dead: udhcpc restarted" "$(count '^udhcpc')" 1

# 6. both alive, no IPv4 (router gone): attempt 1 (check 1) only waits, udhcpc restarts at checks 3, 6, then both from attempt 4 (check 11)
new_env noip
: >"$E/fake/wpa_up"; : >"$E/fake/dhcp_up"
run_net 2 FAKE_DHCP_NOIP=1 >/dev/null
eq "no IPv4: the first attempt only waits (nothing restarted)" "$(( $(count '^udhcpc') + $(count '^wpa_supplicant') + $(count '^kill') ))" 0
new_env noip2
: >"$E/fake/wpa_up"; : >"$E/fake/dhcp_up"
run_net 11 FAKE_DHCP_NOIP=1 >/dev/null
eq "no IPv4: 4 repair attempts in 11 checks (gaps 1, 2 and 4 checks)" "$(lc 'repair attempt')" 4
eq "no IPv4: udhcpc restarted on attempts 2 to 4" "$(count '^udhcpc')" 3
eq "no IPv4: wpa_supplicant restarted only from the 4th attempt" "$(count '^wpa_supplicant')" 1

# 7. backoff grows: wpa never comes up. Attempts at checks 1, 3, 6, 11, 20 (gaps 1, 2, 4, 8, then 10)
new_env backoff
run_net 21 FAKE_WPA_FAIL=1 >/dev/null
eq "backoff: attempts at checks 1,3,6,11,20 only" "$(lc 'repair attempt')" 5
eq "backoff: wpa_supplicant attempted 5 times, not 21" "$(count '^wpa_supplicant')" 5
last=$(grep 'repair attempt' "$E/tmp/openlsc_net.log" | tail -1)
case $last in *"check 20"*"attempt 5"*) ok "backoff: last attempt is at check 20" ;; *) ko "backoff: last attempt line: $last" ;; esac

# 8. cap: gap never exceeds 10 checks (5 minutes)
new_env cap
run_net 52 FAKE_WPA_FAIL=1 >/dev/null
# attempts at 1,3,6,11,20,31,42 (gaps 1,2,4,8,10,10), next would be 53
eq "cap: gap stays at 10 checks" "$(lc 'repair attempt')" 7

# 9. recovery resets the backoff
new_env reset
run_net 4 FAKE_WPA_FAIL=1 >/dev/null
rm -f "$E/fake/calls"; : >"$E/fake/calls"
: >"$E/fake/wpa_up"; : >"$E/fake/dhcp_up"; : >"$E/fake/ip_up"
run_net 2 >/dev/null
eq "healthy again: nothing started" "$(count '^wpa_supplicant')" 0

# 10. anti-duplicate: a live holder whose cmdline says openlsc_net stops a second supervisor
new_env dup
mkdir -p "$E/proc/$$" "$E/tmp/openlsc_net.lock"
printf 'sh\0/usr/sbin/openlsc_net.sh\0start\0' >"$E/proc/$$/cmdline"
echo $$ >"$E/tmp/openlsc_net.lock/pid"
out=$(run_net 3 OPENLSC_PROC_DIR="$E/proc")
eq "duplicate: no loop (no sleep)" "$(count '^sleep')" 0
case $out in *) ;; esac
eq "duplicate: refusal logged" "$(lc 'another instance')" 1

# 11. stale lock (dead pid, or a live pid that is not openlsc_net) is taken over
new_env stale
mkdir -p "$E/tmp/openlsc_net.lock" "$E/proc/$$"
echo 99999999 >"$E/tmp/openlsc_net.lock/pid"
printf 'bash\0' >"$E/proc/$$/cmdline"
run_net 2 OPENLSC_PROC_DIR="$E/proc" >/dev/null
eq "stale lock (dead pid): takes over" "$(count '^sleep 30$')" 2
new_env stale2
mkdir -p "$E/tmp/openlsc_net.lock" "$E/proc/$$"
echo $$ >"$E/tmp/openlsc_net.lock/pid"
printf 'bash\0' >"$E/proc/$$/cmdline"
run_net 2 OPENLSC_PROC_DIR="$E/proc" >/dev/null
eq "stale lock (pid reused by another program): takes over" "$(count '^sleep 30$')" 2
if [ ! -d "$E/tmp/openlsc_net.lock" ]; then ok "lock removed on exit"; else ko "lock removed on exit"; fi

# 12. log cap
new_env logcap
for i in $(seq 1 130); do echo "old line $i" >>"$E/tmp/openlsc_net.log"; done
run_net 1 >/dev/null
n=$(wc -l <"$E/tmp/openlsc_net.log")
if [ "$n" -le 101 ]; then ok "log capped ($n lines)"; else ko "log not capped ($n lines)"; fi

# 12b. every /tmp/openlsc_*.log stays capped (G09), every second check, also on a wired camera (no wpa conf)
new_env logcapall
rm -f "$E/etc/config/wpa_supplicant.conf"
for i in $(seq 1 3000); do echo "openlsc_relay: connect to 192.0.2.9 failed, attempt $i"; done >"$E/tmp/openlsc_relay.log"
ino_before=$(stat -c %i "$E/tmp/openlsc_relay.log")
for i in $(seq 1 90); do printf 'openlsc_ntp: %0900d\n' "$i"; done >"$E/tmp/openlsc_ntp.log" # under 100 lines, over 64 KiB
for i in $(seq 1 10); do echo "openlsc_wrapper line $i"; done >"$E/tmp/openlsc_wrapper.log"
run_net 1 >/dev/null
eq "first check: logs not capped yet" "$(wc -l <"$E/tmp/openlsc_relay.log" | tr -d ' ')" 3000
run_net 2 >/dev/null
n=$(wc -l <"$E/tmp/openlsc_relay.log")
if [ "$n" -le 100 ]; then ok "relay log trimmed ($n lines)"; else ko "relay log not trimmed ($n lines)"; fi
if grep -q 'attempt 3000$' "$E/tmp/openlsc_relay.log"; then ok "relay log keeps the newest lines"; else ko "relay log keeps the newest lines"; fi
eq "relay log trimmed in place (same inode)" "$(stat -c %i "$E/tmp/openlsc_relay.log")" "$ino_before"
if [ "$(wc -c <"$E/tmp/openlsc_ntp.log")" -le 65536 ]; then ok "a log over 64 KiB with few lines is trimmed"; else ko "a log over 64 KiB with few lines is trimmed"; fi
eq "a small log is left alone" "$(wc -l <"$E/tmp/openlsc_wrapper.log" | tr -d ' ')" 10
if ls "$E"/tmp/*.tmp >/dev/null 2>&1; then ko "no temporary file left"; else ok "no temporary file left"; fi

# 13. no logger: file only, nothing fails
new_env nologger
run_net 1 OPENLSC_LOGGER=/nonexistent/logger >/dev/null
eq "no logger: log file still written" "$(( $(lc 'start') > 0 ))" 1

# 14. status
new_env status
out=$(env OPENLSC_ROOT="$E" OPENLSC_TMP_DIR="$E/tmp" "${SHCMD[@]}" "$NET" status 2>&1); rc=$?
eq "status without a supervisor: exit 1" "$rc" 1
case $out in *"not running"*) ok "status text" ;; *) ko "status text ($out)" ;; esac
out=$(env OPENLSC_ROOT="$E" OPENLSC_TMP_DIR="$E/tmp" "${SHCMD[@]}" "$NET" bogus 2>&1); rc=$?
eq "bad usage: exit 2" "$rc" 2

# 16. liveness of the video process (no wpa_supplicant.conf: the Wi-Fi part does nothing, the liveness check still runs)
# fake /proc: 500 the wrapper, 501 its ak_rtsp (the video process), 600 an "ak_rtsp ctl" client of a helper script (700)
live_env() {
    new_env "$1"
    rm -f "$E/etc/config/wpa_supplicant.conf"
    P=$E/proc
    mkdir -p "$P/500" "$P/501" "$P/600" "$P/700"
    echo ak_rtsp_wrapper >"$P/500/comm"; printf 'Name:\tak_rtsp_wrapper\nPPid:\t1\n' >"$P/500/status"
    echo ak_rtsp >"$P/501/comm"; printf 'Name:\tak_rtsp\nState:\tS (sleeping)\nPPid:\t500\n' >"$P/501/status"
    echo ak_rtsp >"$P/600/comm"; printf 'Name:\tak_rtsp\nPPid:\t700\n' >"$P/600/status"
    echo openlsc_mqtt.sh >"$P/700/comm"; printf 'Name:\topenlsc_mqtt.sh\nPPid:\t1\n' >"$P/700/status"
}
run_live() { # CYCLES [env...]
    _c=$1
    shift
    timeout 120 env FAKE="$E/fake" FAKE_PROC="$E/proc" OPENLSC_ROOT="$E" OPENLSC_TMP_DIR="$E/tmp" OPENLSC_NET_MAX_CYCLES="$_c" \
        OPENLSC_KILL="$STUBS/kill" OPENLSC_LOGGER="$STUBS/logger" OPENLSC_PROC_DIR="$E/proc" OPENLSC_RTSP_BIN="$STUBS/fake_ak_rtsp" \
        OPENLSC_LIVE_TIMEOUT="${LIVE_TIMEOUT_FOR_TEST:-200}" PATH="$STUBS:$PATH" "$@" "${SHCMD[@]}" "$NET" start 2>&1
}

live_env live_ok
run_live 3 >/dev/null
eq "live: answering process asked once per check" "$(count '^ctl ctl GET sys.uptime$')" 3
eq "live: answering process never killed" "$(count '^kill -9')" 0
eq "live: nothing logged while it answers" "$(lc 'video process')" 0

live_env live_hung
echo 99 >"$E/fake/silent_n"
run_live 3 >/dev/null
eq "live: 3 silent checks: the video process is killed once" "$(count '^kill -9 501$')" 1
eq "live: the helper's ctl client is never killed" "$(count '^kill -9 600$')" 0
eq "live: each missed check logged" "$(lc 'did not answer on the control port')" 3
eq "live: the kill is logged" "$(lc 'video process 501 hung')" 1

live_env live_two
echo 99 >"$E/fake/silent_n"
run_live 2 >/dev/null
eq "live: 2 silent checks: not killed yet" "$(count '^kill -9')" 0

live_env live_back
echo 2 >"$E/fake/silent_n"
run_live 3 >/dev/null
eq "live: answers again after 2 misses: not killed" "$(count '^kill -9')" 0
eq "live: the recovery is logged" "$(lc 'answers again after 2 missed')" 1

live_env live_newproc
echo 99 >"$E/fake/silent_n"; : >"$E/fake/rotate"
run_live 4 >/dev/null
eq "live: a new process at every check is never killed (each one counts from zero)" "$(count '^kill -9')" 0

live_env live_hang
: >"$E/fake/ctl_hang"; mkfifo "$E/fake/fifo"
LIVE_TIMEOUT_FOR_TEST=2 run_live 3 >/dev/null; rc=$?
eq "live: a probe that hangs is cut off (the supervisor ends)" "$rc" 0
eq "live: 3 hanging probes: the video process is killed once" "$(count '^kill -9 501$')" 1

live_env live_ota
echo 99 >"$E/fake/silent_n"; mkdir -p "$E/tmp/ota.lock"
run_live 4 >/dev/null
eq "live: update running (ota.lock): not asked" "$(count '^ctl ')" 0
eq "live: update running (ota.lock): not killed" "$(count '^kill -9')" 0

live_env live_flash
echo 99 >"$E/fake/silent_n"; : >"$E/fake/flash_up"
run_live 4 >/dev/null
eq "live: flash_tool running: not asked, not killed" "$(count '^ctl ')$(count '^kill -9')" 00

live_env live_off
echo 99 >"$E/fake/silent_n"; : >"$E/tmp/openlsc_live.off"
run_live 4 >/dev/null
eq "live: switched off (openlsc_live.off): not asked, not killed" "$(count '^ctl ')$(count '^kill -9')" 00

live_env live_novideo
rm -rf "$E/proc/501"
run_live 3 >/dev/null
eq "live: no video process (only a ctl client): not asked, not killed" "$(count '^ctl ')$(count '^kill -9')" 00

# 15. syntax under the pinned shell, and BusyBox-only applets
if "${SHCMD[@]}" -n "$NET"; then ok "sh -n"; else ko "sh -n"; fi
if grep -nE '(^|[^a-z_])(pgrep|pkill|mktemp|tr )([^a-z_]|$)' "$NET" | grep -v '^[0-9]*:#' | grep -v 'no pgrep' >/dev/null; then
    ko "uses an applet missing on the camera"
else ok "no pgrep/pkill/mktemp/tr"; fi

echo "openlsc_net_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
