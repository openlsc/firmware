#!/usr/bin/env bash
# Host tests for openlsc-verify --fetch (firmware/verify/fetch.c), the indoor camera's OTA download, against
# tests/http_test_server.py: plain download, redirects (relative, absolute, to https, a loop), size limit, a body
# cut short, a missing Content-Length, errors. Needs python3.
set -uo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
WORK=$(mktemp -d)
SRV=
trap '[ -z "$SRV" ] || kill "$SRV" 2>/dev/null; rm -rf "$WORK"' EXIT
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
eq() { if [ "$2" = "$3" ]; then ok "$1"; else ko "$1 (got '$2', want '$3')"; fi; }

make -s -C "$REPO/firmware/verify" host HOSTOUT="$WORK/" >/dev/null || { echo "cannot build openlsc-verify for the host"; exit 1; }
V=$WORK/openlsc-verify-host
WWW=$WORK/www; mkdir -p "$WWW"
head -c 300000 /dev/urandom >"$WWW/img.bin"
python3 "$HERE/http_test_server.py" "$WWW" "$WORK/port" &
SRV=$!
for _ in $(seq 50); do [ -s "$WORK/port" ] && break; sleep 0.1; done
P=$(cat "$WORK/port")
U=http://127.0.0.1:$P
O=$WORK/out.bin
f() { rm -f "$O"; "$V" --fetch "$1" "$O" "${2:-300000}" 2>"$WORK/err"; echo $?; }
same() { cmp -s "$WWW/img.bin" "$O" && echo yes || echo no; }
gone() { [ -e "$O" ] && echo left || echo gone; }

eq "download: exit 0" "$(f "$U/img.bin")" 0
eq "download: same bytes" "$(same)" yes
eq "download: mode 600" "$(stat -c %a "$O")" 600
eq "relative redirect" "$(f "$U/redirect/img.bin")" 0
eq "relative redirect: same bytes" "$(same)" yes
eq "absolute redirect" "$(f "$U/redirect-abs/img.bin")" 0
eq "no Content-Length" "$(f "$U/nolength/img.bin")" 0
eq "no Content-Length: same bytes" "$(same)" yes
eq "redirect to https refused" "$(f "$U/redirect-https/img.bin")" 1
if grep -q "redirected to https" "$WORK/err"; then ok "redirect to https: says so"; else ko "redirect to https: says so ($(cat "$WORK/err"))"; fi
eq "redirect loop" "$(f "$U/loop")" 1
eq "404" "$(f "$U/missing.bin")" 1
if grep -q "HTTP status: 404" "$WORK/err"; then ok "404: says so"; else ko "404: says so"; fi
eq "larger than MAX (Content-Length)" "$(f "$U/img.bin" 299999)" 1
eq "larger than MAX: no file" "$(gone)" gone
eq "larger than MAX (no Content-Length)" "$(f "$U/nolength/img.bin" 299999)" 1
eq "larger than MAX (no Content-Length): no file" "$(gone)" gone
eq "body cut short" "$(f "$U/short/img.bin" 400000)" 1
eq "body cut short: no file" "$(gone)" gone
eq "https URL refused" "$(f "https://127.0.0.1/img.bin")" 1
eq "ftp URL refused" "$(f "ftp://127.0.0.1/img.bin")" 1
eq "user info refused" "$(f "http://u:p@127.0.0.1:$P/img.bin")" 1
eq "nothing listening" "$(f "http://127.0.0.1:1/img.bin")" 1
"$V" --fetch "$U/img.bin" "$O" 2>/dev/null; eq "usage: missing MAX" "$?" 2
"$V" --fetch "$U/img.bin" "$O" 0 2>/dev/null; eq "usage: MAX 0" "$?" 2

echo "openlsc_fetch: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
