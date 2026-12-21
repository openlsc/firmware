#!/usr/bin/env bash
# build.sh: builds the optional debug shell of an AV100 rehearsal card (firmware/board/av100/card/go.rehearsal.in)
# into dist/rehearsal-shell/ (git-ignored). Nothing here goes into the image.
#   tshell    root shell on a TCP port without a pty (openlsc/tshell on the card, started while the card holds .telnet)
# Static ARMv5 with the pinned Zig, linked with firmware/common/time32_shim.c like every static binary on these cameras.
# Usage: firmware/aux/rehearsal-shell/build.sh [OUT_DIR]      (default dist/rehearsal-shell; needs
#                                                               tools/build/bootstrap.sh once)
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
# shellcheck source=/dev/null
. "$REPO/tools/build/env.sh"

CC=("$ZIG" cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft)
"${CC[@]}" -std=gnu99 -Os -Wall -Wextra -static -o "$OUT/tshell.tmp" "$HERE/tshell.c" "$REPO/firmware/common/time32_shim.c"
"$ZIG" objcopy --strip-all "$OUT/tshell.tmp" "$OUT/tshell" && rm -f "$OUT/tshell.tmp"
chmod 755 "$OUT/tshell"
ls -l "$OUT/tshell"
sha256sum "$OUT/tshell"
