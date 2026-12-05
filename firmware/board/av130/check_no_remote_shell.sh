#!/bin/sh
# No-remote-shell gate: checks that a patched APP tree starts no Telnet or FTP server.
#
#   check_no_remote_shell.sh APP_TREE   exit 0 with one summary line when no text file of the tree launches one,
#                                       1 with file:line of every live launch (or the reason) otherwise
#
# The stock indoor firmware starts telnetd and "tcpsvd 0 21 ftpd" from sbin/service.sh (on the newest firmware those
# lines are already commented out); patch_service_sh.sh turns them into ": # OPENLSC-DISABLED: ..." lines. This gate
# does not trust the patcher: it reads every regular text file of the tree (binaries are skipped: scripts, .ini,
# .conf, whatever their place) and refuses the tree when a live line still names telnetd, utelnetd, ftpd, bftpd,
# vsftpd, tcpsvd or inetd. build_firmware.sh dies on a hit; there is no override.
#
# A line is cut into commands at ; & | ( ) { } ` and $( . A command is a hit when it names a daemon as a word (the
# boundaries of patch_service_sh.sh: "/usr/sbin/telnetd", "busybox telnetd", "X=/usr/sbin/telnetd" and
# "name = ftpd" all count) and its command word is not one that only looks for or stops a process: kill, killall,
# killall5, pkill, pidof, pgrep, grep, egrep, fgrep, test, [ (so the stock "killall -9 tcpsvd" passes). Skipped:
# comment lines (# in scripts and .conf, ; at the start of an .ini line), the text after a " #", and the
# ": # OPENLSC-DISABLED:" lines. Quoting is not parsed, and a name built at run time (variables, heredocs) is not seen.
set -eu
APP=${1:?usage: check_no_remote_shell.sh APP_TREE}
APP=${APP%/}
[ -d "$APP" ] || { echo "no remote shell: $APP is not a directory"; exit 1; }
DRE='(^|[^A-Za-z0-9_])(utelnetd|telnetd|bftpd|vsftpd|ftpd|tcpsvd|inetd)([^A-Za-z0-9_-]|$)'
LIST=$(mktemp) || { echo "no remote shell: mktemp failed"; exit 1; }
HITS=$(mktemp) || { rm -f "$LIST"; echo "no remote shell: mktemp failed"; exit 1; }
trap 'rm -f "$LIST" "$HITS"' EXIT
# grep -I skips binary files; -l lists the text files that mention a daemon at all.
find "$APP" -type f -exec grep -IlE "$DRE" {} + >"$LIST" 2>/dev/null || true
NTEXT=$(find "$APP" -type f -exec grep -Il '' {} + 2>/dev/null | wc -l) || NTEXT=0
NTEXT=$((NTEXT + 0))
[ "$NTEXT" -gt 0 ] || { echo "no remote shell: no text file found in $APP"; exit 1; }
while IFS= read -r f; do
    awk -v dre="$DRE" -v pre="$APP/" '
    function harmless(c,   w, n, k, word, b) {
        n = split(c, w, /[ \t]+/)
        for (k = 1; k <= n; k++) {
            word = w[k]
            gsub(/["\047]/, "", word)
            if (word == "") continue
            if (word ~ /^(if|then|else|elif|do|while|until|!|time)$/) continue
            if (word ~ /^[A-Za-z_][A-Za-z0-9_]*=/) continue       # assignment prefix
            b = word
            sub(/.*\//, "", b)
            return (b ~ /^(kill|killall|killall5|pkill|pidof|pgrep|grep|egrep|fgrep|test|\[)$/)
        }
        return 0                                              # assignment only, e.g. X=/usr/sbin/telnetd
    }
    {
        line = $0
        sub(/\r$/, "", line)
        if (line !~ dre) next
        t = line
        sub(/^[ \t]+/, "", t)
        if (t ~ /^#/ || t ~ /^;/ || t ~ /^:[ \t]*#/) next
        s = " " t
        if (match(s, /[ \t]#/)) s = substr(s, 1, RSTART - 1)
        if (s !~ dre) next
        gsub(/\$\(/, ";", s)
        gsub(/[;&|(){}`]/, "\n", s)
        n = split(s, seg, "\n")
        for (i = 1; i <= n; i++) {
            if (seg[i] !~ dre || harmless(seg[i])) continue
            name = FILENAME
            if (index(name, pre) == 1) name = substr(name, length(pre) + 1)
            print "  " name ":" FNR ": " t
            break
        }
    }' "$f" >>"$HITS"
done <"$LIST"
if [ -s "$HITS" ]; then
    echo "no remote shell: live Telnet/FTP launch in the image tree:"
    cat "$HITS"
    exit 1
fi
echo "no remote shell: no Telnet/FTP launch in $NTEXT text file(s)"
