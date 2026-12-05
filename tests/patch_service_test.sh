#!/usr/bin/env bash
# shellcheck disable=SC2016  # single-quoted commands for other shells
# Host-side tests for patch_service_sh.sh, the build-time patch that removes the stock
# Telnet/FTP launches from sbin/service.sh and guards the SD card hooks with the
# maintenance flag. The patched scripts run with $SH_UNDER_TEST (default: "busybox sh"
# if installed, else "sh"). Nothing here touches hardware.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
TPL=$REPO/firmware/board/av130
FIXTURES=$REPO/tests/fixtures
PATCH=$TPL/patch_service_sh.sh

if [ -z "${SH_UNDER_TEST:-}" ]; then
    if [ -n "${OPENLSC_BUSYBOX:-}" ]; then SH_UNDER_TEST="$OPENLSC_BUSYBOX sh"
    elif command -v busybox >/dev/null 2>&1; then SH_UNDER_TEST="busybox sh"
    else SH_UNDER_TEST="sh"; fi
fi
read -r -a SHCMD <<<"$SH_UNDER_TEST"
echo "shell under test: $SH_UNDER_TEST"

WORK=$(mktemp -d)
PASS=0
FAIL=0
trap 'rm -rf "$WORK"' EXIT

ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
check() {
    local d=$1
    shift
    if "$@"; then ok "$d"; else ko "$d"; fi
}
rc_is() { # rc_is <expected> <command...>
    local want=$1 got
    shift
    "$@" >/dev/null 2>&1
    got=$?
    [ "$got" -eq "$want" ]
}

# ---------------------------------------------------------------- patch tests
# active_matches <file>: non-comment text that still launches a daemon.
active_daemon_lines() {
    sed -e 's/#.*//' "$1" | grep -E '(^|[^A-Za-z0-9_])(utelnetd|telnetd|bftpd|vsftpd|ftpd)([^A-Za-z0-9_-]|$)'
}
no_active_daemon() { ! active_daemon_lines "$1" >/dev/null; }
changed_lines() { # number of removed lines in the report diff
    grep -c '^-[^-]' "$1"
}
new_tree() { # new_tree <name> <fixture-dir>
    T=$WORK/$1
    rm -rf "$T"
    mkdir -p "$T"
    cp -a "$2/." "$T/"
    export OPENLSC_PATCH_REPORT=$WORK/$1.diff
}

echo "== P1. patch applies to fixture and variants"
for spec in "app_fake:5" "app_fake_variants/a:6" "app_fake_variants/b:5" "app_fake_variants/c:4" "app_fake_variants/d:3"; do
    name=${spec%%:*}
    want=${spec##*:}
    tag=$(echo "$name" | tr / _)
    new_tree "$tag" "$FIXTURES/$name"
    cp "$T/sbin/service.sh" "$WORK/$tag.orig"
    chmod 755 "$T/sbin/service.sh"
    check "$name: exit 0" "$PATCH" "$T" >/dev/null 2>&1
    check "$name: no active daemon launch left" no_active_daemon "$T/sbin/service.sh"
    check "$name: bash -n" bash -n "$T/sbin/service.sh"
    check "$name: sh -n" "${SHCMD[@]}" -n "$T/sbin/service.sh"
    check "$name: exactly $want lines changed" test "$(changed_lines "$OPENLSC_PATCH_REPORT")" = "$want"
    check "$name: exactly one line added (RAM marker)" test "$(wc -l <"$T/sbin/service.sh")" = "$(( $(wc -l <"$WORK/$tag.orig") + 1 ))"
    check "$name: one RAM marker line" test "$(grep -c ': > /tmp/openlsc_maintenance' "$T/sbin/service.sh")" = 1
    check "$name: marker precedes the first guarded hook" test "$(grep -n 'openlsc_maintenance' "$T/sbin/service.sh" | head -1 | cut -d: -f1)" -lt "$(grep -n 'if { \[ -f /mnt/OPENLSC_MAINTENANCE \]\|^[[:space:]]*{ \[ -f /mnt/OPENLSC_MAINTENANCE \] || \[ -f /mnt/AKAM_MAINTENANCE \]; } && [^:]' "$T/sbin/service.sh" | head -1 | cut -d: -f1)"
    check "$name: file mode preserved" test "$(stat -c %a "$T/sbin/service.sh")" = 755
    check "$name: hook guarded by flag" grep -q 'OPENLSC_MAINTENANCE' "$T/sbin/service.sh"
    # idempotent
    cp "$T/sbin/service.sh" "$WORK/$tag.once"
    check "$name: 2nd pass exit 0" "$PATCH" "$T" >/dev/null 2>&1
    check "$name: 2nd pass no diff" cmp -s "$T/sbin/service.sh" "$WORK/$tag.once"
done
check "variant c: comment line untouched" grep -q '^# telnetd is started below' "$WORK/app_fake_variants_c/sbin/service.sh"
check "variant b: one-liner if body still valid" grep -q ': # OPENLSC-DISABLED:.*bftpd' "$WORK/app_fake_variants_b/sbin/service.sh"

check "variant d: assignment line untouched" grep -q '^AP_MODE_FILE=_ht_ap_mode.conf$' "$WORK/app_fake_variants_d/sbin/service.sh"
check "variant d: dd of the AP mode file guarded" grep -q '^	{ \[ -f /mnt/OPENLSC_MAINTENANCE \] || \[ -f /mnt/AKAM_MAINTENANCE \]; } && dd if=' "$WORK/app_fake_variants_d/sbin/service.sh"
check "variant d: tf_update run guarded by flag" grep -q '^	{ \[ -f /mnt/OPENLSC_MAINTENANCE \] || \[ -f /mnt/AKAM_MAINTENANCE \]; } && sh /tmp/tf_update.sh$' "$WORK/app_fake_variants_d/sbin/service.sh"
check "variant d: tf_update cp/rm untouched" grep -q '^	cp /usr/sbin/tf_update.sh /tmp/$' "$WORK/app_fake_variants_d/sbin/service.sh"
mkdir -p "$WORK/vd"
cp -a "$FIXTURES/app_fake_variants/d/." "$WORK/vd/"
check "variant d: NOTE about commented-only daemons" bash -c "OPENLSC_PATCH_REPORT='$WORK/vd.diff' '$PATCH' '$WORK/vd' 2>&1 | grep -q 'commented mention'"

echo "== P2. patched script behaves: nothing starts without the flag"
FAKE=$WORK/behav
mkdir -p "$FAKE/mnt" "$FAKE/bin" "$FAKE/app/sbin"
sed -e "s#/mnt/#$FAKE/mnt/#g" "$FIXTURES/app_fake_variants/a/sbin/service.sh" >"$FAKE/app/sbin/service.sh"
for b in telnetd utelnetd tcpsvd; do
    # shellcheck disable=SC2016
    printf '#!/bin/sh\necho "$0 $*" >>"%s/launched"\n' "$FAKE" >"$FAKE/bin/$b"
    chmod 755 "$FAKE/bin/$b"
done
printf 'echo hook-ran >>"%s/hook_ran"\n' "$FAKE" >"$FAKE/mnt/hack.sh"
printf '#!/bin/sh\necho hostapd-ran >>"%s/hook_ran"\n' "$FAKE" >"$FAKE/mnt/hostapd"
chmod 755 "$FAKE/mnt/hostapd"
: >"$FAKE/mnt/_ht_ap_mode.conf"
OPENLSC_MAINT_FLAG=$FAKE/mnt/OPENLSC_MAINTENANCE OPENLSC_PATCH_REPORT=$WORK/behav.diff "$PATCH" "$FAKE/app" >/dev/null 2>&1
run_service() { PATH="$FAKE/bin:$PATH" "${SHCMD[@]}" "$FAKE/app/sbin/service.sh" start >/dev/null 2>&1; sleep 0.3; }
run_service
check "no flag: no telnetd/ftpd launched" test ! -e "$FAKE/launched"
check "no flag: SD hook (hack.sh/hostapd) not run" test ! -e "$FAKE/hook_ran"
: >"$FAKE/mnt/OPENLSC_MAINTENANCE"
run_service
check "flag: SD hook runs (maintenance)" test -s "$FAKE/hook_ran"
check "flag: telnetd/ftpd still not launched by service.sh" test ! -e "$FAKE/launched"

echo "== P2b. tf_update (SD firmware flash) only runs with the flag"
FU=$WORK/tfu
mkdir -p "$FU/mnt" "$FU/tmp"
sed -e "s#/mnt/#$FU/mnt/#g" -e "s#/tmp/tf_update.sh#$FU/tmp/tf_update.sh#g" \
    "$FIXTURES/app_fake_variants/d/sbin/service.sh" >"$FU/service.sh"
printf '#!/bin/sh\necho flashed >>"%s/flashed"\n' "$FU" >"$FU/tmp/tf_update.sh"
OPENLSC_MAINT_FLAG=$FU/mnt/OPENLSC_MAINTENANCE OPENLSC_PATCH_REPORT=$WORK/tfu.diff "$PATCH" "$FU" >/dev/null 2>&1 || true
mkdir -p "$FU/sbin"; cp "$FU/service.sh" "$FU/sbin/service.sh"
OPENLSC_MAINT_FLAG=$FU/mnt/OPENLSC_MAINTENANCE OPENLSC_PATCH_REPORT=$WORK/tfu.diff "$PATCH" "$FU" >/dev/null 2>&1
sed -e "s#^\(.*\)sh /usr/sbin/tf_mount.sh#\1:#" -e "s#cp /usr/sbin/tf_update.sh .*#:#" -e 's#^\(\s*\)rm .*#\1:#' "$FU/sbin/service.sh" >"$FU/run.sh"
"${SHCMD[@]}" "$FU/run.sh" >/dev/null 2>&1
check "no flag: tf_update not run" test ! -e "$FU/flashed"
: >"$FU/mnt/OPENLSC_MAINTENANCE"
"${SHCMD[@]}" "$FU/run.sh" >/dev/null 2>&1
check "flag: tf_update runs (maintenance)" test -s "$FU/flashed"

echo "== P2c. RAM marker is written while the SD is mounted, survives the unmount"
FM=$WORK/mark
mkdir -p "$FM/mnt" "$FM/tmp" "$FM/sbin"
sed -e "s#/mnt/#$FM/mnt/#g" -e "s#/tmp/tf_update.sh#$FM/tmp/tf_update.sh#g" \
    "$FIXTURES/app_fake_variants/d/sbin/service.sh" >"$FM/sbin/service.sh"
OPENLSC_MAINT_FLAG=$FM/mnt/OPENLSC_MAINTENANCE OPENLSC_MAINT_MARK=$FM/tmp/openlsc_maintenance OPENLSC_PATCH_REPORT=$WORK/mark.diff "$PATCH" "$FM" >/dev/null 2>&1
sed -e "s#^\(.*\)sh /usr/sbin/tf_mount.sh#\1:#" -e "s#cp /usr/sbin/tf_update.sh .*#:#" -e 's#^\(\s*\)rm .*#\1:#' "$FM/sbin/service.sh" >"$FM/run.sh"
"${SHCMD[@]}" "$FM/run.sh" >/dev/null 2>&1
check "no flag: no RAM marker" test ! -e "$FM/tmp/openlsc_maintenance"
: >"$FM/mnt/OPENLSC_MAINTENANCE"
"${SHCMD[@]}" "$FM/run.sh" >/dev/null 2>&1
check "flag: RAM marker written" test -e "$FM/tmp/openlsc_maintenance"
rm -f "$FM/mnt/OPENLSC_MAINTENANCE"
check "marker survives the SD removal" test -e "$FM/tmp/openlsc_maintenance"
# Already patched by an older version (no marker): the 2nd pass adds it once.
grep -v 'openlsc_maintenance' "$FM/sbin/service.sh" >"$FM/old.sh" && cp "$FM/old.sh" "$FM/sbin/service.sh"
OPENLSC_MAINT_FLAG=$FM/mnt/OPENLSC_MAINTENANCE OPENLSC_MAINT_MARK=$FM/tmp/openlsc_maintenance OPENLSC_PATCH_REPORT=$WORK/mark.diff "$PATCH" "$FM" >/dev/null 2>&1
check "old-patched file gets the marker once" test "$(grep -c ': > ' "$FM/sbin/service.sh")" = 1

echo "== P2d. deprecated AKAM_MAINTENANCE alias (Akam installs) in the patched service.sh"
FL=$WORK/legacy
mkdir -p "$FL/mnt" "$FL/tmp" "$FL/sbin"
sed -e "s#/mnt/#$FL/mnt/#g" -e "s#/tmp/tf_update.sh#$FL/tmp/tf_update.sh#g" \
    "$FIXTURES/app_fake_variants/d/sbin/service.sh" >"$FL/sbin/service.sh"
OPENLSC_MAINT_FLAG=$FL/mnt/OPENLSC_MAINTENANCE OPENLSC_MAINT_FLAG_LEGACY=$FL/mnt/AKAM_MAINTENANCE \
    OPENLSC_MAINT_MARK=$FL/tmp/openlsc_maintenance OPENLSC_PATCH_REPORT=$WORK/legacy.diff "$PATCH" "$FL" >/dev/null 2>&1
sed -e "s#^\(.*\)sh /usr/sbin/tf_mount.sh#\1:#" -e "s#cp /usr/sbin/tf_update.sh .*#:#" -e 's#^\(\s*\)rm .*#\1:#' "$FL/sbin/service.sh" >"$FL/run.sh"
printf '#!/bin/sh\necho flashed >>"%s/flashed"\n' "$FL" >"$FL/tmp/tf_update.sh"
check "alias: guard names both flags" grep -q "{ \[ -f $FL/mnt/OPENLSC_MAINTENANCE \] || \[ -f $FL/mnt/AKAM_MAINTENANCE \]; } && sh " "$FL/sbin/service.sh"
check "alias: patched file sh -n" "${SHCMD[@]}" -n "$FL/sbin/service.sh"
"${SHCMD[@]}" "$FL/run.sh" >/dev/null 2>&1
check "alias, no flag: tf_update not run, no marker" bash -c "! test -e '$FL/flashed' && ! test -e '$FL/tmp/openlsc_maintenance'"
: >"$FL/mnt/AKAM_MAINTENANCE"
"${SHCMD[@]}" "$FL/run.sh" >/dev/null 2>&1
check "alias: old flag name still opens the SD hook" test -s "$FL/flashed"
check "alias: old flag name writes the new RAM marker" test -e "$FL/tmp/openlsc_maintenance"
rm -f "$FL/flashed" "$FL/tmp/openlsc_maintenance" "$FL/mnt/AKAM_MAINTENANCE"
: >"$FL/mnt/OPENLSC_MAINTENANCE"
"${SHCMD[@]}" "$FL/run.sh" >/dev/null 2>&1
check "alias: new flag name works too" test -s "$FL/flashed"
# alias disabled with an empty OPENLSC_MAINT_FLAG_LEGACY: plain single-flag guard
mkdir -p "$WORK/nl/sbin"
cp "$FIXTURES/app_fake_variants/d/sbin/service.sh" "$WORK/nl/sbin/service.sh"
OPENLSC_MAINT_FLAG_LEGACY='' OPENLSC_PATCH_REPORT=$WORK/nl.diff "$PATCH" "$WORK/nl" >/dev/null 2>&1
check "alias off: single-flag guard, no AKAM text" bash -c "grep -q '^	\[ -f /mnt/OPENLSC_MAINTENANCE \] && sh /tmp/tf_update.sh\$' '$WORK/nl/sbin/service.sh' && ! grep -qi akam '$WORK/nl/sbin/service.sh'"
# a service.sh whose daemon lines were already disabled by the old marker stays as is
mkdir -p "$WORK/od/sbin"
sed -e 's/OPENLSC-DISABLED/AKAM-DISABLED/' "$WORK/app_fake_variants_b/sbin/service.sh" >"$WORK/od/sbin/service.sh"
cp "$WORK/od/sbin/service.sh" "$WORK/od.before"
OPENLSC_PATCH_REPORT=$WORK/od.diff "$PATCH" "$WORK/od" >/dev/null 2>&1
check "old DISABLED marker is recognised (no double disabling)" bash -c "! grep -q 'OPENLSC-DISABLED' '$WORK/od/sbin/service.sh'"

echo "== P3. patch fails loudly on unexpected input"
mkdir -p "$WORK/n1/sbin"
check "service.sh missing: exit 1" rc_is 1 "$PATCH" "$WORK/n1"
check "no argument: exit 1" rc_is 1 "$PATCH"
printf '#!/bin/sh\necho hello\n' >"$WORK/n1/sbin/service.sh"
cp "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "no pattern at all: exit 3" rc_is 3 "$PATCH" "$WORK/n1"
check "no pattern: file untouched" cmp -s "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "no pattern: warning on stderr" bash -c "'$PATCH' '$WORK/n1' 2>&1 >/dev/null | grep -q WARNING"
printf '#!/bin/sh\ntelnetd -p 23 &\n' >"$WORK/n1/sbin/service.sh"
cp "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "daemon but no SD hook: exit 0" rc_is 0 "$PATCH" "$WORK/n1"
check "daemon but no SD hook: daemon line disabled" no_active_daemon "$WORK/n1/sbin/service.sh"
check "daemon but no SD hook: syntax ok" bash -n "$WORK/n1/sbin/service.sh"
printf '#!/bin/sh\ntelnetd -p 23 &\n' >"$WORK/n1/sbin/service.sh"
check "daemon but no SD hook: WARNING on stderr" bash -c "'$PATCH' '$WORK/n1' 2>&1 >/dev/null | grep -q 'no SD hook'"
printf '#!/bin/sh\nsh /mnt/hack.sh\n' >"$WORK/n1/sbin/service.sh"
cp "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "hook but no daemon line: exit 3" rc_is 3 "$PATCH" "$WORK/n1"
check "hook but no daemon line: file untouched" cmp -s "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
printf '#!/bin/sh\ntelnetd -p 23 \\\n  -l /bin/sh &\n[ -f /mnt/hack.sh ] && sh /mnt/hack.sh\n' >"$WORK/n1/sbin/service.sh"
cp "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "continuation line: exit 2" rc_is 2 "$PATCH" "$WORK/n1"
check "continuation line: file untouched" cmp -s "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
printf '#!/bin/sh\nif [ -x /usr/sbin/ftpd ]; then\n  ftpd &\nfi\nsh /mnt/hack.sh\n' >"$WORK/n1/sbin/service.sh"
cp "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "condition naming a daemon (would break syntax): exit 2" rc_is 2 "$PATCH" "$WORK/n1"
check "syntax failure: file untouched" cmp -s "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
printf '#!/bin/sh\ntelnetd &\nsync; sh /mnt/hack.sh\n' >"$WORK/n1/sbin/service.sh"
cp "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "compound hook line: exit 2" rc_is 2 "$PATCH" "$WORK/n1"
check "compound hook: file untouched" cmp -s "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
printf '#!/bin/sh\ntelnetd &\nif [ -f /mnt/_ht_ap_mode.conf ] || [ -f /mnt/x ]; then\n  :\nfi\n' >"$WORK/n1/sbin/service.sh"
cp "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "hook condition with ||: exit 2" rc_is 2 "$PATCH" "$WORK/n1"
check "hook condition with ||: file untouched" cmp -s "$WORK/n1/sbin/service.sh" "$WORK/n1.orig"
check "relative OPENLSC_MAINT_FLAG rejected" bash -c "OPENLSC_MAINT_FLAG=mnt/x '$PATCH' '$FIXTURES/app_fake' >/dev/null 2>&1; [ \$? -eq 1 ]"

echo
echo "passed: $PASS  failed: $FAIL  (shell under test: $SH_UNDER_TEST)"
[ "$FAIL" -eq 0 ]
