#!/usr/bin/env bash
# installer/make-card.sh with a stub container engine (a fake podman/docker on PATH that records its arguments and
# fakes what each build step leaves behind): command line, engine detection, backup folder checks, the build steps
# it runs and the beginner messages. No real build. The script runs from a copy of the repository pieces it reads.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
PASS=0 FAIL=0
ok() { PASS=$((PASS + 1)); echo "ok   $1"; }
ko() { FAIL=$((FAIL + 1)); echo "FAIL $1"; }
check() { local d=$1; shift; if "$@"; then ok "$d"; else ko "$d"; fi; }

# the repository copy
R=$W/repo
mkdir -p "$R/installer" "$R/firmware/core" "$R/firmware/common" "$R/tools/ci"
cp "$REPO/installer/make-card.sh" "$REPO/installer/build-card.py" "$R/installer/"
cp -r "$REPO/installer/dev" "$REPO/installer/hostapd" "$R/installer/"
mkdir -p "$R/installer/setupd" && cp "$REPO/installer/setupd/"*.c "$REPO/installer/setupd/ui.html" "$R/installer/setupd/"
cp "$REPO/firmware/core/http_srv.c" "$REPO/firmware/core/http_srv.h" "$R/firmware/core/"
cp "$REPO/firmware/common/time32_shim.c" "$R/firmware/common/"
cp "$REPO/tools/ci/dev.Containerfile" "$R/tools/ci/"
MC=$R/installer/make-card.sh

# the stub engine, installed as podman and as docker
mkdir -p "$W/bin" "$W/state" "$W/empty"
cat >"$W/bin/podman" <<'EOF'
#!/usr/bin/env bash
# fake container engine: one line per call in $FAKE_LOG (name + arguments), and the files each step leaves behind
printf '%s %s\n' "$(basename "$0")" "$*" >>"$FAKE_LOG"
case $1 in
    info) [ -z "${FAKE_DOWN:-}" ]; exit ;;
    image) [ -f "$FAKE_STATE/image" ] || [ -z "${FAKE_NO_IMAGE:-}" ]; exit ;;
    build) touch "$FAKE_STATE/image"; exit 0 ;;
    run) ;;
    *) exit 0 ;;
esac
src= r= w= last=
prev=
for a in "$@"; do
    if [ "$prev" = -v ]; then
        case $a in *:/src:*) src=${a%%:/src:*} ;; *:/r) r=${a%:/r} ;; *:/w) w=${a%:/w} ;; esac
    fi
    prev=$a
    last=$a
done
case $last in
    *'command -v $t'*) [ -z "${FAKE_NO_TOOLS:-}" ] || [ -f "$FAKE_STATE/image" ]; exit ;;
    *installer/out/setupd*) mkdir -p "$r/installer/out"; echo fake >"$r/installer/out/setupd"; exit 0 ;;
    */w/out/hostapd*) mkdir -p "$w/out"; echo fake >"$w/out/hostapd"; exit 0 ;;
    *build_firmware.sh*)
        if [ -n "${FAKE_FAIL_FW:-}" ]; then echo "FATAL: hardware/firmware is not validated"; exit 1; fi
        mkdir -p "$src/installer/out/fw"; echo fake >"$src/installer/out/fw/ak_rtsp_firmware_x.squashfs"; exit 0 ;;
    *build-card.py*)
        out=$(printf '%s\n' "$last" | sed -n "s/.*--out '\/src\/\([^']*\)'.*/\1/p")
        mkdir -p "$(dirname "$src/$out")"; echo card >"$src/$out"
        echo "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef  $(basename "$out")" >"$src/$out.sha256"
        echo "setup network: camera-setup-beef  password: abcdefghjkmn"; exit 0 ;;
esac
exit 0
EOF
chmod 755 "$W/bin/podman"
cp "$W/bin/podman" "$W/bin/docker"
export FAKE_LOG=$W/calls.log FAKE_STATE=$W/state

# backups: a card backup of 02:00:00:5e:10:02 whose APP is the test stock (OPENLSC_TEST_INDOOR_STOCK), and variants
head -c 65536 /dev/urandom >"$W/stock.bin"
export OPENLSC_TEST_INDOOR_STOCK=$W/stock.bin
mkbackup() {
    mkdir -p "$1"
    local n=0 p
    for p in UBOOT ENV ENVBK DTB KERNEL ROOTFS CONFIG; do head -c 4096 /dev/urandom >"$1/mtd$n-$p.bin"; n=$((n + 1)); done
    cp "$W/stock.bin" "$1/mtd7-APP.bin"
    (cd "$1" && md5sum mtd*.bin >MD5SUMS)
    printf '# flash backup\nmodel=indoor\nmac=02:00:00:5e:10:02\n' >"$1/INFO.txt"
}
BK=$W/backups/indoor-0200005e1002
mkbackup "$BK"

# mc NAME [args]: run make-card.sh with the stub first on PATH; output in $W/NAME.out, status in RC
mc() {
    local n=$1
    shift
    : >"$FAKE_LOG"
    RC=0
    PATH="$W/bin:$PATH" sh "$MC" "$@" >"$W/$n.out" 2>&1 || RC=$?
}
has() { grep -q -- "$2" "$W/$1.out"; }

echo "== command line"
mc u1
check "no arguments: usage, status 2" bash -c "[ $RC = 2 ] && grep -q 'usage: installer/make-card.sh backup' '$W/u1.out'"
mc u2 flash
check "unknown kind: status 2" bash -c "[ $RC = 2 ] && grep -q 'unknown card kind' '$W/u2.out'"
mc u3 install
check "install without a folder: status 2, says so" bash -c "[ $RC = 2 ] && grep -q 'needs the backup folder' '$W/u3.out'"
mc u4 restore "$BK" --i-understand-untested
check "restore takes no --i-understand-untested" test "$RC" = 2
check "  no engine call on a usage error" bash -c "[ ! -s '$FAKE_LOG' ]"

echo "== backup folder checks (before any build)"
mc b1 install "$W/nothere"
check "missing folder: status 4, how to give it" bash -c "[ $RC = 4 ] && grep -q 'was not found' '$W/b1.out' && grep -q 'drag the folder' '$W/b1.out'"
mkdir -p "$W/backups/notabackup"
mc b2 install "$W/backups/notabackup"
check "folder without mtd7-APP.bin: status 4" bash -c "[ $RC = 4 ] && grep -q 'not a camera backup' '$W/b2.out'"
cp -a "$BK" "$W/backups/nosums"; rm "$W/backups/nosums/MD5SUMS"
mc b3 install "$W/backups/nosums"
check "no MD5SUMS: status 4, incomplete, run the backup again" bash -c "[ $RC = 4 ] && grep -q 'incomplete' '$W/b3.out' && grep -q 'Run the backup card again' '$W/b3.out'"
cp -a "$BK" "$W/backups/damaged"; printf 'x' | dd of="$W/backups/damaged/mtd6-CONFIG.bin" bs=1 seek=3 conv=notrunc 2>/dev/null
mc b4 install "$W/backups/damaged"
check "damaged file: status 4, names it" bash -c "[ $RC = 4 ] && grep -q 'damaged or incomplete: mtd6-CONFIG.bin' '$W/b4.out'"
mkbackup "$W/backups/other"; head -c 65536 /dev/urandom >"$W/backups/other/mtd7-APP.bin"; (cd "$W/backups/other" && md5sum mtd*.bin >MD5SUMS)
mc b5 install "$W/backups/other"
check "APP not a known stock: status 4" bash -c "[ $RC = 4 ] && grep -q 'not the original firmware of a supported camera' '$W/b5.out'"
mkbackup "$W/backups/solar"; sed -i.bak 's/^model=indoor/model=solar/' "$W/backups/solar/INFO.txt"; rm -f "$W/backups/solar/INFO.txt.bak"
mc b6 install "$W/backups/solar"
check "another model: status 4" bash -c "[ $RC = 4 ] && grep -q 'another camera model (solar)' '$W/b6.out'"
mkdir -p "$W/backups/uart"; for i in 0 1 2 3 4 5 6; do head -c 4096 /dev/urandom >"$W/backups/uart/mtdblock$i.bin"; done; cp "$W/stock.bin" "$W/backups/uart/mtdblock7.bin"
mc b7 restore "$W/backups/uart"
check "restore from a UART backup: status 4, points to UART" bash -c "[ $RC = 4 ] && grep -q 'not made by the backup card' '$W/b7.out' && grep -q 'flash-and-restore.md' '$W/b7.out'"
mkdir -p "$W/back:ups"; cp -a "$BK" "$W/back:ups/"
mc b8 install "$W/back:ups/indoor-0200005e1002"
check "a ':' in the path: status 4" bash -c "[ $RC = 4 ] && grep -q \"contains ':'\" '$W/b8.out'"
check "  no engine call while the backup is wrong" bash -c "! grep -q ' run ' '$FAKE_LOG'"

echo "== container engine"
if [ ! -x /usr/bin/podman ] && [ ! -x /usr/bin/docker ] && [ ! -x /bin/podman ] && [ ! -x /bin/docker ]; then
    RC=0; PATH="$W/empty:/usr/bin:/bin" sh "$MC" backup >"$W/e1.out" 2>&1 || RC=$?
    check "no engine: status 3, install Podman Desktop" bash -c "[ $RC = 3 ] && grep -q 'Podman Desktop' '$W/e1.out' && grep -q WSL2 '$W/e1.out'"
else
    echo "skip-part: podman or docker in /usr/bin"
fi
FAKE_DOWN=1 mc e2 backup
check "engine not running: status 3, start it" bash -c "[ $RC = 3 ] && grep -q 'installed but not running' '$W/e2.out'"
CONTAINER=nosuchengine mc e3 backup
check "CONTAINER names a missing engine: status 3" bash -c "[ $RC = 3 ] && grep -q 'nosuchengine is not installed' '$W/e3.out'"

echo "== backup card"
rm -rf "$R/installer/out"
FAKE_NO_IMAGE=1 mc k1 backup
check "backup: status 0" test "$RC" = 0 || cat "$W/k1.out"
check "  builds the image from tools/ci/dev.Containerfile when missing" bash -c "grep -q '^podman build -t openlsc-dev -f $R/tools/ci/dev.Containerfile $R/tools/ci' '$FAKE_LOG'"
check "  builds setupd and hostapd when missing" bash -c "grep -q 'alpine:3.21' '$FAKE_LOG' && [ -f '$R/installer/out/setupd' ] && [ -f '$R/installer/out/hostapd' ]"
check "  build-card.py --backup-only into installer/out/openlsc-backup-card.img.xz" bash -c "grep -q \"build-card.py --image --out '/src/installer/out/openlsc-backup-card.img.xz' --backup-only\" '$FAKE_LOG'"
check "  no backup folder mounted, no firmware build" bash -c "! grep -q '/bk/' '$FAKE_LOG' && ! grep -q build_firmware '$FAKE_LOG'"
prints_all() {
    has k1 'file:        installer/out/openlsc-backup-card.img.xz' && has k1 'SHA-256:     0123456789abcdef' &&
        has k1 'setup Wi-Fi: camera-setup-beef' && has k1 'passphrase:  abcdefghjkmn' && has k1 'Raspberry Pi Imager or balenaEtcher'
}
check "  prints the file, SHA-256, Wi-Fi, passphrase and the next step" prints_all
mc k2 backup
check "second run: setupd and hostapd up to date, not rebuilt" bash -c "[ $RC = 0 ] && ! grep -q 'alpine:3.21' '$FAKE_LOG' && ! grep -q 'build -t' '$FAKE_LOG'"
touch "$R/installer/setupd/ui.html"; sleep 1; touch "$R/installer/setupd/ui.html"
mc k3 backup
check "a newer setupd source: setupd rebuilt" bash -c "[ $RC = 0 ] && grep -q 'alpine:3.21' '$FAKE_LOG'"

echo "== install card"
mc i1 install "$BK"
check "install: status 0" test "$RC" = 0 || cat "$W/i1.out"
check "  a copy of the backup inside installer/out, read only at /bk/<its name>" bash -c "grep -q -- '-v $R/installer/out/.backup/indoor-0200005e1002:/bk/indoor-0200005e1002:ro,z' '$FAKE_LOG'"
check "  the copy of the backup is removed afterwards" bash -c "[ ! -e '$R/installer/out/.backup' ]"
check "  firmware: bootstrap, make, build_firmware.sh --backup-dir" bash -c "grep -q \"tools/build/bootstrap.sh && . tools/build/env.sh && make -C firmware/core -j4 ak_rtsp flash_tool .*build_firmware.sh --backup-dir '/bk/indoor-0200005e1002'\" '$FAKE_LOG'"
check "  card: --indoor-only --indoor-stock BACKUP/mtd7-APP.bin --indoor-build installer/out/fw" bash -c "grep -q \"openlsc-install-card.img.xz' --indoor-only --indoor-stock '/bk/indoor-0200005e1002/mtd7-APP.bin' --indoor-build /src/installer/out/fw\" '$FAKE_LOG'"
check "  the firmware built from the backup is removed afterwards" test ! -e "$R/installer/out/fw"
check "  says the card holds the camera's own files" grep -q 'never share it' "$W/i1.out"
check "  the backup folder is not modified" bash -c "cd '$BK' && md5sum -c --quiet MD5SUMS && [ \"\$(ls | wc -l)\" = 10 ]"
FAKE_FAIL_FW=1 mc i2 install "$BK"
fw_fails() { [ "$RC" = 5 ] && has i2 'FATAL: hardware/firmware is not validated' && has i2 'installer/out/logs/firmware.log' && has i2 'internet'; }
check "firmware build fails: status 5, the log's end, what to check" fw_fails
check "  no card left behind (the old one is removed first), card step not run" bash -c "[ ! -e '$R/installer/out/openlsc-install-card.img.xz' ] && ! grep -q build-card.py '$FAKE_LOG'"
mc i3 install "$W/backups/uart"
check "install from a UART backup (mtdblock*.bin): uses mtdblock7.bin" bash -c "[ $RC = 0 ] && grep -q -- \"--indoor-stock '/bk/uart/mtdblock7.bin'\" '$FAKE_LOG'"

echo "== restore card"
mc r1 restore "$BK"
check "restore: status 0" test "$RC" = 0 || cat "$W/r1.out"
check "  card --restore-only /bk/<name>" bash -c "grep -q \"openlsc-restore-card.img.xz' --restore-only '/bk/indoor-0200005e1002'\" '$FAKE_LOG'"
check "  no firmware build, no flash_tool build" bash -c "! grep -q -e build_firmware -e 'make -C firmware/core' -e bootstrap.sh '$FAKE_LOG'"
check "  the copy of the backup is removed afterwards" bash -c "[ ! -e '$R/installer/out/.backup' ]"
r1_says() { has r1 "holds your camera's original firmware and nothing personal" && has r1 'do not publish it' && has r1 'ANY indoor camera' && has r1 'works once'; }
check "  says: original firmware only, do not publish, writes any indoor camera, works once" r1_says
cp -a "$BK" "$W/backups/renamed"; rm "$W/backups/renamed/INFO.txt"
mc r2 restore "$W/backups/renamed"
check "restore: renamed folder without INFO.txt: status 4" bash -c "[ $RC = 4 ] && grep -q 'cannot tell which camera' '$W/r2.out'"

echo "== docker"
CONTAINER=docker mc d1 backup
check "CONTAINER=docker: docker runs every step" bash -c "[ $RC = 0 ] && grep -q '^docker run' '$FAKE_LOG' && ! grep -q '^podman' '$FAKE_LOG'"
if [ "$(uname -s)" = Linux ]; then
    check "  docker on Linux: --user so the files stay the user's" grep -q -- "--user $(id -u):$(id -g)" "$FAKE_LOG"
fi

echo
echo "make_card_test: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
