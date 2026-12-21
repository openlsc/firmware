#!/usr/bin/env bash
# build.sh: builds the two optional shells of an AV100 rehearsal card (firmware/board/av100/card/go.rehearsal.in) into
# dist/rehearsal-shell/ (git-ignored). Nothing here goes into the image.
#   tshell    root shell on a TCP port without a pty (openlsc/tshell on the card, started while the card holds .telnet)
#   dropbear  SSH server, public key login only (openlsc/ssh/dropbear, started while the card holds openlsc/ssh/)
# Dropbear's source is downloaded at build time from its upstream release, checked against the pinned SHA-256 below,
# and never stored in this repository. 2025.87 or later is needed for -D (the authorized_keys directory).
# Static ARMv5 with the pinned Zig, linked with firmware/common/time32_shim.c: without the shim musl's clock_gettime()
# returns an unwritten timespec on the vendor kernel and dropbear drops every client at once ("Timeout before auth").
# Usage: firmware/aux/rehearsal-shell/build.sh [OUT_DIR]      (default dist/rehearsal-shell; needs
#                                                               tools/build/bootstrap.sh once, curl, tar, bzip2, make)
#        firmware/aux/rehearsal-shell/build.sh --test         host test of tshell (needs cc and python3)
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)

if [ "${1:-}" = --test ]; then
    T=$(mktemp -d)
    trap 'rm -rf "$T"' EXIT
    ${HOSTCC:-cc} -std=gnu99 -O1 -Wall -Wextra -o "$T/tshell" "$HERE/tshell.c"
    python3 -I - "$T/tshell" <<'EOF'
import socket, subprocess, sys, time
port = 20000 + int(time.time()) % 20000
p = subprocess.Popen([sys.argv[1], str(port)])
try:
    for _ in range(50):
        try:
            s = socket.create_connection(("127.0.0.1", port), timeout=2); break
        except OSError:
            time.sleep(0.1)
    else:
        sys.exit("tshell: no listener")
    # telnet negotiation (IAC DO ECHO), CR LF and a NUL must not reach the shell
    s.sendall(b"\xff\xfd\x01echo te\x00st$((40+2))\r\nexit\r\n")
    out = b""
    s.settimeout(3)
    while True:
        b = s.recv(4096)
        if not b: break
        out += b
    if b"test42" not in out:
        sys.exit("tshell: unexpected output %r" % out)
    print("tshell: host test passed")
finally:
    p.kill()
EOF
    exit 0
fi

OUT=$(mkdir -p "${1:-$REPO/dist/rehearsal-shell}" && cd "${1:-$REPO/dist/rehearsal-shell}" && pwd)
WORK=${WORK_DIR:-$REPO/build/rehearsal-shell}
# shellcheck source=/dev/null
. "$REPO/tools/build/env.sh"

DB=dropbear-2026.95
DB_URL=https://matt.ucc.asn.au/dropbear/releases/$DB.tar.bz2
DB_SHA256=931b8ed5e8f5493951af656bf0e52164e7cc49a073f8942fabb580472680ad36

mkdir -p "$WORK" && cd "$WORK"
f=${DB_URL##*/}
if [ ! -f "$f" ]; then curl -fsSLo "$f.part" "$DB_URL" && mv "$f.part" "$f"; fi
echo "$DB_SHA256  $f" | sha256sum -c - >/dev/null || { echo "rehearsal-shell: $f does not match its pinned SHA-256" >&2; exit 1; }

CC=("$ZIG" cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft)
"${CC[@]}" -std=gnu99 -Os -Wall -Wextra -static -o "$OUT/tshell.tmp" "$HERE/tshell.c" "$REPO/firmware/common/time32_shim.c"
"$ZIG" objcopy --strip-all "$OUT/tshell.tmp" "$OUT/tshell" && rm -f "$OUT/tshell.tmp"

cat >zcc <<EOF
#!/bin/sh
exec "$ZIG" cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft -Os "\$@"
EOF
chmod +x zcc
"${CC[@]}" -Os -c "$REPO/firmware/common/time32_shim.c" -o shim.o
rm -rf "$DB" && tar xjf "$f"
(cd "$DB" && ./configure --host=arm-linux CC="$PWD/../zcc" AR="$ZIG ar" RANLIB="$ZIG ranlib" --enable-static \
    --disable-zlib --disable-syslog --disable-lastlog --disable-utmp --disable-utmpx --disable-wtmp --disable-wtmpx \
    --disable-pututline --disable-pututxline --disable-loginfunc --disable-pam >/dev/null &&
 make -j4 PROGRAMS=dropbear MULTI=0 STATIC=1 LDFLAGS="-static -Wl,--gc-sections $PWD/../shim.o" >/dev/null)
"$ZIG" objcopy --strip-all "$DB/dropbear" "$OUT/dropbear"
chmod 755 "$OUT/tshell" "$OUT/dropbear"
ls -l "$OUT/tshell" "$OUT/dropbear"
sha256sum "$OUT/tshell" "$OUT/dropbear"
