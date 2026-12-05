#!/usr/bin/env bash
# shellcheck disable=SC2016  # the test inputs are shell text written as it is
# Host tests for tools/firmware_patch_templates/check_no_remote_shell.sh, the build gate that refuses an APP tree in
# which a text file still starts a Telnet or FTP server. Nothing here touches hardware.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
TPL=$REPO/tools/firmware_patch_templates
GATE=$TPL/check_no_remote_shell.sh
PATCH=$TPL/patch_service_sh.sh
FIXTURES=$REPO/tests/fixtures

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
# passes NAME TREE / fails NAME TREE [expected-output-regex]
passes() { if sh "$GATE" "$2" >"$WORK/out" 2>&1; then ok "$1"; else ko "$1"; sed 's/^/      | /' "$WORK/out"; fi; }
fails() {
    if sh "$GATE" "$2" >"$WORK/out" 2>&1; then ko "$1 (gate passed)"; return; fi
    if [ -n "${3:-}" ] && ! grep -Eq -- "$3" "$WORK/out"; then ko "$1 (no match: $3)"; sed 's/^/      | /' "$WORK/out"; return; fi
    ok "$1"
}
tree() { # tree NAME FIXTURE: fresh copy of a fixture in $T
    T=$WORK/$1
    rm -rf "$T"
    mkdir -p "$T"
    cp -a "$2/." "$T/"
}
patched() { AKAM_PATCH_REPORT=$WORK/$1.diff "$PATCH" "$2" >/dev/null 2>&1; }

echo "== 1. stock-like service.sh: unpatched fails, patched passes"
tree stock2 "$FIXTURES/app_fake"
fails "stock-like .2 service.sh unpatched" "$T" '^  sbin/service.sh:7: telnetd -l /bin/sh -p 23'
fails "stock-like .2: tcpsvd/ftpd line named too" "$T" '^  sbin/service.sh:8: tcpsvd 0 21 ftpd'
if patched stock2 "$T"; then ok "patcher exit 0"; else ko "patcher exit 0"; fi
passes "stock-like .2 service.sh patched (AKAM-DISABLED lines)" "$T"
for v in a b c; do
    tree "var_$v" "$FIXTURES/app_fake_variants/$v"
    fails "variant $v unpatched" "$T"
    patched "var_$v" "$T"
    passes "variant $v patched" "$T"
done

echo "== 2. .3 layout: launches already commented out"
tree stock3 "$FIXTURES/app_fake_variants/d"
passes ".3 commented-only, unpatched" "$T"
patched stock3 "$T"
passes ".3 commented-only, patched (SD hook guarded)" "$T"

echo "== 3. kill lines and look-ups are not launches"
tree kills "$FIXTURES/app_fake"
patched kills "$T"
cat >"$T/sbin/update_tmp.sh" <<'EOF'
#!/bin/sh
# stock update script shape: stop everything before the upgrade
killall -9 tcpsvd
killall -9 ftpd
#killall -9 telnetd
kill -9 $(pidof telnetd) 2>/dev/null
ps | grep -q utelnetd && echo "still there"
pkill inetd; /usr/bin/killall vsftpd
if [ -x /usr/sbin/bftpd ]; then logger -t update "FTP server installed"; fi
FTP_LOGDIR=/var/log/ftp
EOF
passes "killall/kill/pidof/grep/test lines pass" "$T"

echo "== 4. launches outside service.sh"
tree hidden "$FIXTURES/app_fake"
patched hidden "$T"
mkdir -p "$T/local"
printf '#!/bin/sh\n# helper\ntelnetd -l /bin/sh -p 2323 &\n' >"$T/local/foo.sh"
fails "telnetd hidden in local/foo.sh" "$T" '^  local/foo.sh:3: telnetd -l /bin/sh -p 2323'
tree bb "$FIXTURES/app_fake"
patched bb "$T"
printf '#!/bin/sh\n[ -f /etc/x ] && busybox telnetd -p 24 -l /bin/sh\n' >"$T/sbin/extra.sh"
fails "'busybox telnetd -p 24' fails" "$T" '^  sbin/extra.sh:2: .*busybox telnetd -p 24'
tree inetd "$FIXTURES/app_fake"
patched inetd "$T"
mkdir -p "$T/etc"
printf 'start() {\n    /usr/sbin/inetd -f /etc/inetd.conf\n}\n' >"$T/etc/rc.net"
fails "inetd in etc/ fails" "$T" '^  etc/rc.net:2: /usr/sbin/inetd'
tree ini "$FIXTURES/app_fake"
patched ini "$T"
printf '[process_9]\nname = utelnetd\n' >>"$T/local/_ht_process.ini"
fails "a daemon in a process list .ini fails" "$T" 'local/_ht_process.ini:[0-9]+: name = utelnetd'
tree var "$FIXTURES/app_fake"
patched var "$T"
printf '#!/bin/sh\nD=/usr/sbin/vsftpd\n$D &\n' >"$T/sbin/var.sh"
fails "a daemon path in a variable fails" "$T" '^  sbin/var.sh:2: D=/usr/sbin/vsftpd'
tree sub "$FIXTURES/app_fake"
patched sub "$T"
printf '#!/bin/sh\nfoo; (nohup tcpsvd -vE 0 21 ftpd -w / &)\n' >"$T/sbin/sub.sh"
fails "a launch in a subshell after another command fails" "$T" '^  sbin/sub.sh:2:'
tree trail "$FIXTURES/app_fake"
patched trail "$T"
printf '#!/bin/sh\necho start   # telnetd used to be started here\n' >"$T/sbin/trail.sh"
passes "a daemon named in a trailing comment passes" "$T"
printf 'echo "telnetd is off"\n' >>"$T/sbin/trail.sh"
fails "echo is not on the look-up list: a message naming a daemon fails" "$T" '^  sbin/trail.sh:3:'

echo "== 5. binaries and bad input"
tree bin "$FIXTURES/app_fake"
patched bin "$T"
printf '\177ELF\001\000\000telnetd -l /bin/sh\000' >"$T/bin/blob"
passes "a binary that contains the string passes (binaries are skipped)" "$T"
if sh "$GATE" "$WORK/nonexistent" >/dev/null 2>&1; then ko "missing tree fails"; else ok "missing tree fails"; fi
if sh "$GATE" >/dev/null 2>&1; then ko "no argument fails"; else ok "no argument fails"; fi
mkdir -p "$WORK/empty"
if sh "$GATE" "$WORK/empty" >/dev/null 2>&1; then ko "tree without text files fails"; else ok "tree without text files fails"; fi
sh "$GATE" "$WORK/stock2" >"$WORK/out" 2>&1
if grep -Eq '^no remote shell: no Telnet/FTP launch in [0-9]+ text file' "$WORK/out"; then ok "summary line on success"; else ko "summary line on success"; fi
if sh -n "$GATE" && { ! command -v busybox >/dev/null 2>&1 || busybox sh -n "$GATE"; }; then ok "sh -n"; else ko "sh -n"; fi

echo
echo "no_remote_shell_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
