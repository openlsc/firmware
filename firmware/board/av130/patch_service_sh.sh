#!/usr/bin/env bash
# patch_service_sh.sh -- build-time patch of the APP's sbin/service.sh (HOST tool).
#
# Usage: patch_service_sh.sh <app_tree>
#
# Removes the stock Telnet/FTP launches from the image (build_firmware.sh then
# checks the whole tree with check_no_remote_shell.sh). Edits
# <app_tree>/sbin/service.sh in place, deterministically and idempotently:
#
#   1. Every non-comment line that mentions telnetd, utelnetd, ftpd, bftpd or
#      vsftpd (this also covers "tcpsvd ... ftpd") is replaced by
#          <indent>: # OPENLSC-DISABLED: <original text>
#      The ":" no-op keeps the shell syntax valid when the line was the only
#      command of an if/then/function body.
#   2. Every non-comment line that runs the microSD hook (mentions
#      _ht_ap_mode.conf, hack.sh, /mnt/.../hostapd, /mnt/telnet.sh, or runs
#      tf_update.sh) gets the
#      guard "[ -f $OPENLSC_MAINT_FLAG ] &&" so the hook only runs when the
#      maintenance flag file exists on the SD. (Deprecated alias, one release:
#      the guard also accepts the flag's Akam name (for Akam installs), /mnt/AKAM_MAINTENANCE,
#      so an SD card prepared for the early-development image keeps working:
#      the guard is then "{ [ -f <flag> ] || [ -f <legacy flag> ]; } &&".) The SD firmware-update hook
#      ("sh /tmp/tf_update.sh": stock tf_update.sh runs system_upgrade on every
#      /mnt/*.bin at each boot, i.e. any inserted card could reflash the camera)
#      is guarded the same way. For "if ..." lines the guard is
#      inserted into the condition; for simple commands it is a prefix.
#   3. Right before the first guarded SD hook (the SD is mounted at that point),
#      one line is inserted that records the flag in RAM:
#          [ -f <flag> ] && : > /tmp/openlsc_maintenance   (same guard as above)
#      Stock service.sh unmounts the SD (umount -l /mnt) right after its hooks,
#      so openlsc_hwcheck.sh reads this RAM marker instead. The marker
#      lives until the next reboot. Idempotent: skipped if the file already
#      mentions it.
#   4. No other line is changed.
#
# Exit codes:
#   0  patched (or already patched). If no SD hook line was found, the daemon
#      lines are still patched and a WARNING is printed on stderr. A script whose
#      launch lines are all commented out already (LSC 3215672.3) exits 0 with a
#      NOTE as long as the SD hook is found.
#   1  usage error, service.sh missing, or I/O error
#   2  a matching line has a shape this script refuses to guess about
#      (line continuation, compound command, elif/while/case ...), or the
#      patched file fails "sh -n". Nothing is written.
#   3  no telnet/ftp launch line found (neither active nor commented, or
#      commented-only launches without an SD hook): a layout nobody has read.
#      The file is left untouched. build_firmware.sh treats 2 and 3 as fatal.
#
# Environment:
#   OPENLSC_MAINT_FLAG    flag path baked into the guard (default
#                       /mnt/OPENLSC_MAINTENANCE; mount point to be confirmed)
#   OPENLSC_MAINT_FLAG_LEGACY  deprecated alias of the flag (default
#                       /mnt/AKAM_MAINTENANCE; set it to the empty string
#                       to bake no alias into the guard). For Akam installs.
#   OPENLSC_MAINT_MARK    RAM marker path (default /tmp/openlsc_maintenance)
#   OPENLSC_PATCH_REPORT  unified diff output (default <app_tree>.service_sh.diff)
#
# Limits (to be checked on the real dump, see audit): launches built from a
# variable defined in another file, heredocs that contain matching text, and
# daemons started from ROOTFS are not handled here.

set -u

die() {
    echo "patch_service_sh: ERROR: $*" >&2
    exit "${2:-1}"
}

[ $# -eq 1 ] || die "usage: patch_service_sh.sh <app_tree>"
APP=${1%/}
SVC=$APP/sbin/service.sh
[ -f "$SVC" ] || die "$SVC not found"
{ [ -r "$SVC" ] && [ -w "$SVC" ]; } || die "$SVC not readable/writable"

FLAG=${OPENLSC_MAINT_FLAG:-/mnt/OPENLSC_MAINTENANCE}
case "$FLAG" in
    /* ) ;;
    *) die "OPENLSC_MAINT_FLAG must be an absolute path" ;;
esac
case "$FLAG" in
    *[!A-Za-z0-9_./-]*) die "OPENLSC_MAINT_FLAG contains unsupported characters" ;;
esac
# Deprecated alias: the flag name of Akam installs (cards prepared for them).
LEGACY=${OPENLSC_MAINT_FLAG_LEGACY-/mnt/AKAM_MAINTENANCE}
case "$LEGACY" in
    '' | /* ) ;;
    *) die "OPENLSC_MAINT_FLAG_LEGACY must be an absolute path (or empty)" ;;
esac
case "$LEGACY" in
    *[!A-Za-z0-9_./-]*) die "OPENLSC_MAINT_FLAG_LEGACY contains unsupported characters" ;;
esac
MARK=${OPENLSC_MAINT_MARK:-/tmp/openlsc_maintenance}
case "$MARK" in
    /* ) ;;
    *) die "OPENLSC_MAINT_MARK must be an absolute path" ;;
esac
case "$MARK" in
    *[!A-Za-z0-9_./-]*) die "OPENLSC_MAINT_MARK contains unsupported characters" ;;
esac
HASMARK=0
grep -qF "$MARK" "$SVC" && HASMARK=1
REPORT=${OPENLSC_PATCH_REPORT:-$APP.service_sh.diff}

WORK=$(mktemp -d) || die "mktemp failed"
trap 'rm -rf "$WORK"' EXIT

awk -v flag="$FLAG" -v legacy="$LEGACY" -v mark="$MARK" -v hasmark="$HASMARK" -v counts="$WORK/counts" '
function bad(msg) {
    printf "patch_service_sh: ERROR: line %d: %s\n    %s\n", NR, msg, $0 > "/dev/stderr"
    failed = 1
}
# Insert the RAM marker line once, before the first guarded hook, same indent.
function emit_mark(l,   ind) {
    if (hasmark + 0 == 1 || marked) return
    match(l, /^[ \t]*/)
    ind = substr(l, 1, RLENGTH)
    print ind guard " && : > " mark
    marked = 1
}
BEGIN {
    dre = "(^|[^A-Za-z0-9_])(utelnetd|telnetd|bftpd|vsftpd|ftpd)([^A-Za-z0-9_-]|$)"
    hre = "(_ht_ap_mode\\.conf|hack\\.sh|/mnt/[A-Za-z0-9_./-]*hostapd|/mnt/telnet\\.sh|/mnt/\\$\\{?AP_MODE_FILE|(^|[ \t;])sh[ \t]+[^ \t]*tf_update\\.sh)"
    guard = "[ -f " flag " ]"
    if (legacy != "") guard = "{ " guard " || [ -f " legacy " ]; }"
}
{
    line = $0
    if (line ~ /^[ \t]*#/) { if (line ~ dre) dcomm++; print line; next }
    if (line ~ /^[ \t]*$/) { print line; next }
    # Bare variable assignment (AP_MODE_FILE=...): only names the file, runs nothing.
    # (A daemon path in a variable, e.g. X=/usr/sbin/telnetd, is still handled below.)
    if (line ~ /^[ \t]*[A-Za-z_][A-Za-z0-9_]*=[^ \t;&|]*[ \t]*$/ && line !~ dre) { print line; next }
    # AKAM-DISABLED: a service.sh an Akam build already patched (for Akam installs)
    if (index(line, "OPENLSC-DISABLED:") > 0 || index(line, "AKAM-DISABLED:") > 0) { ddone++; print line; next }
    if (index(line, "OPENLSC_MAINTENANCE") > 0 || index(line, flag) > 0) {
        hdone++
        if (index(line, mark) == 0) emit_mark(line)
        print line; next
    }
    if (line ~ dre) {
        if (line ~ /\\[ \t]*$/) { bad("daemon line ends with a continuation"); print line; next }
        match(line, /^[ \t]*/)
        indent = substr(line, 1, RLENGTH)
        body = substr(line, RLENGTH + 1)
        print indent ": # OPENLSC-DISABLED: " body
        dnew++
        next
    }
    if (line ~ hre) {
        if (line ~ /\\[ \t]*$/) { bad("hook line ends with a continuation"); print line; next }
        match(line, /^[ \t]*/)
        indent = substr(line, 1, RLENGTH)
        body = substr(line, RLENGTH + 1)
        emit_mark(line)
        if (body ~ /^if[ \t]/) {
            if (body ~ /\|\|/) { bad("hook condition contains ||: the guard would not bind"); print line; next }
            sub(/^if[ \t]+/, "", body)
            print indent "if " guard " && " body
        } else if (body ~ /^(elif|while|until|case|for|then|else|do|fi|done|esac|\{|\()/) {
            bad("hook line starts with an unsupported keyword"); print line; next
        } else {
            tmp = body
            sub(/[ \t]*&[ \t]*$/, "", tmp)
            if (tmp ~ /[;|#]/) { bad("hook line is a compound command or has a comment"); print line; next }
            print indent guard " && " body
        }
        hnew++
        next
    }
    print line
}
END {
    printf "%d %d %d %d %d %d\n", dnew + 0, hnew + 0, ddone + 0, hdone + 0, failed + 0, dcomm + 0 > counts
}
' "$SVC" >"$WORK/new" || die "awk failed"

read -r DNEW HNEW DDONE HDONE FAILED DCOMM <"$WORK/counts" || die "no counts from awk"
[ "$FAILED" -eq 0 ] || die "unsupported service.sh layout, nothing written; review by hand" 2

# No active daemon line. If the stock script only carries COMMENTED launch lines
# (vendor already disabled them; real LSC 2026 firmware), there is nothing to
# disable: that is not an error as long as the SD hook was found.
if [ $((DNEW + DDONE)) -eq 0 ] && [ "$DCOMM" -gt 0 ] && [ $((HNEW + HDONE)) -gt 0 ]; then
    echo "patch_service_sh: NOTE: no active telnet/ftp launch in $SVC ($DCOMM commented mention(s) only); patching the SD hook only" >&2
elif [ $((DNEW + DDONE)) -eq 0 ]; then
    {
        echo "patch_service_sh: WARNING: no telnet/ftp launch line found in $SVC"
        echo "    This is not a service.sh layout the patch knows. File left untouched."
        echo "    Inspect the real service.sh and extend the patterns."
    } >&2
    exit 3
fi
if [ $((HNEW + HDONE)) -eq 0 ]; then
    {
        echo "patch_service_sh: WARNING: no SD hook line found in $SVC"
        echo "    Daemon lines are still patched, but the SD hook (telnet:24 via hack.sh)"
        echo "    is NOT guarded. Check the real service.sh by hand."
    } >&2
fi

sh -n "$WORK/new" 2>"$WORK/syntax" || {
    cat "$WORK/syntax" >&2
    die "patched service.sh fails sh -n, nothing written" 2
}

diff -u "$SVC" "$WORK/new" >"$REPORT"
if [ $? -gt 1 ]; then
    die "diff failed"
fi
# cat > keeps the original file mode and ownership.
cat "$WORK/new" >"$SVC" || die "cannot write $SVC"
echo "patch_service_sh: ok: $DNEW daemon line(s) and $HNEW hook line(s) patched, $DDONE/$HDONE already patched; diff: $REPORT"
exit 0
