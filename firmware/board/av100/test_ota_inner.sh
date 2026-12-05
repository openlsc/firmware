# shellcheck shell=sh
# shellcheck disable=SC2016 # expect evals its single-quoted checks later: the $ is for that eval
# Inner half of test_main_sh.sh for overlay/usr/bin/openlsc-ota: a fake /proc/mtd, APP2 partition file, meminfo,
# and stub wget/reboot (the camera's busybox has no curl; the stub copies the file named in the URL path).
# /v holds openlsc-verify and openlsc-sign built for this container from firmware/verify (test_main_sh.sh).
set -u
# shellcheck source=firmware/board/av100/test_stock_env.sh
. /t/test_stock_env.sh
fail=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }
expect() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
SIZE=$((0x42c000))
W=/tmp/w; T=/tmp/ot; SRV=/tmp/srv; K=/tmp/keys
mkdir -p /tmp/vbin && cp /v/openlsc-verify /tmp/vbin/ && chmod 755 /tmp/vbin/openlsc-verify
rm -rf $K /tmp/k2; mkdir -p $K /tmp/k2
/v/openlsc-sign keygen /tmp/k2/release.key $K/release.pub > /dev/null       # the release key (in the image: /etc/openlsc)
/v/openlsc-sign keygen /tmp/k2/other.key /tmp/k2/other.pub > /dev/null      # someone else's
mkraw() {   # $1 fill char code, $2 file, $3 header (1 = APP2 header): content, then the erased trailer area
  awk -v c="$1" -v n=$((SIZE - 4096)) -v h="$3" 'BEGIN { if (h) { printf "S\n2048\n"; n -= 7 } s = sprintf("%c", c); while (n-- > 0) printf "%s", s }' > "$2"
  head -c 4096 /dev/zero | tr '\0' '\377' >> "$2"
}
sign() {    # $1 raw, $2 out, $3 counter [$4 key]
  /v/openlsc-sign sign --board av100 --version t"$3" --counter "$3" --key /tmp/k2/"${4:-release}".key "$1" "$2" > /dev/null
}
hashof() { /v/openlsc-verify --board av100 --info "$1" | sed 's/.*sha512=\([0-9a-f]*\).*/\1/'; }
setup() {
  rm -rf $W $T $SRV /tmp/fakebin; mkdir -p $W/dev $T $SRV /tmp/fakebin /var/log
  printf 'dev:    size   erasesize  name\nmtd8: 00020000 00010000 "CONFIG"\nmtd9: 0042c000 00010000 "APP2"\n' > $W/mtd
  printf 'MemTotal: 29052 kB\nMemAvailable: 17000 kB\n' > $W/meminfo
  mkraw 65 $W/dev/mtdblock9 1                              # the installed image: unsigned (v32 and older)
  mkraw 66 $W/b.raw 1; sign $W/b.raw $SRV/app2.bin 5       # the update: signed, counter 5
  : > $W/drop; : > /var/log/openlsc.log
  cat > /tmp/fakebin/wget <<'EOF'
#!/bin/sh
# wget -q -O FILE URL
o=; while [ $# -gt 1 ]; do case $1 in -O) o=$2; shift;; esac; shift; done
f=/tmp/srv/${1##*/}; [ -f "$f" ] || exit 1; exec /bin/cat "$f" > "$o"
EOF
  printf '#!/bin/sh\necho rebooted > /tmp/ot/rebooted\n' > /tmp/fakebin/reboot
  chmod 755 /tmp/fakebin/wget /tmp/fakebin/reboot
  cp /tmp/vbin/openlsc-verify /tmp/fakebin/
}
ota() { ( OPENLSC_TEST_MTD=$W/mtd OPENLSC_TEST_DEVDIR=$W/dev OPENLSC_TEST_DROP=$W/drop OPENLSC_TEST_TMP=$T OPENLSC_TEST_MEMINFO=$W/meminfo \
          OPENLSC_TEST_KEYS=$K OPENLSC_TEST_PATH=/tmp/fakebin OPENLSC_TEST_REBOOT=/tmp/fakebin/reboot timeout 60 sh /t/overlay/usr/bin/openlsc-ota "$@" ) > /dev/null 2>&1; }
st() { cat $T/ota.state 2>/dev/null; }
untouched() { mkraw 65 $W/orig.bin 1; cmp -s $W/dev/mtdblock9 $W/orig.bin && [ ! -f $T/rebooted ] && [ ! -d $T/ota.lock ] && [ ! -f $T/ota.bin ]; }

# 1. a good signed image over an unsigned one is written, verified on flash, and the camera reboots
setup; H=$(hashof $SRV/app2.bin); ota http://192.0.2.1:8000/app2.bin $SIZE "$H"
expect "good image written and verified" 'cmp -s $W/dev/mtdblock9 $SRV/app2.bin && [ "$(st)" = "rebooting" ] && grep -q "ota: rebooting (verified" /var/log/openlsc.log'
expect "signature check logged" 'grep -q "ota: ok board=av100 version=t5 counter=5" /var/log/openlsc.log'
expect "reboots after the verified write" '[ -f $T/rebooted ]'
expect "RAM copy and lock released" '[ ! -f $T/ota.bin ] && [ ! -d $T/ota.lock ]'
expect "progress logged" 'awk "/ota: downloading/{d=1} /ota: writing 1\/3/{w=1} END{exit !(d&&w)}" /var/log/openlsc.log'
# 2. the command's hash is not the image's: nothing written
setup; ota http://h/app2.bin $SIZE "$(printf '%0128d' 0)"
expect "hash mismatch refused before any write" '[ "$(st)" = "error: hash mismatch" ] && untouched'
# 3. wrong size argument
setup; ota http://h/app2.bin 1000 "$(hashof $SRV/app2.bin)"
expect "wrong size refused" '[ "$(st)" = "error: bad size" ] && grep -q "1000 is not the APP2 size" /var/log/openlsc.log'
# 4. signed, right size, but no APP2 header
setup; mkraw 66 $W/n.raw 0; sign $W/n.raw $SRV/app2.bin 5; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "image without the APP2 header refused" '[ "$(st)" = "error: not APP2" ] && untouched'
# 5. download failure
setup; ota http://h/missing.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "download failure reported" '[ "$(st)" = "error: download" ]'
# 6. not enough RAM: refused before downloading
setup; printf 'MemAvailable: 6000 kB\n' > $W/meminfo; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "low RAM refused before the download" '[ "$(st)" = "error: low RAM" ] && grep -q "6000 kB available" /var/log/openlsc.log && ! grep -q downloading /var/log/openlsc.log'
# 7. every write corrupt: three tries, an error, no reboot
setup
cat > /tmp/fakebin/cat <<'EOF'
#!/bin/sh
case "$1" in */ota.bin) /bin/cat "$1" | head -c 1000;; *) exec /bin/cat "$@";; esac
EOF
chmod 755 /tmp/fakebin/cat; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "failed verify: three tries, error, no reboot" '[ "$(grep -c "verify try" /var/log/openlsc.log)" = 3 ] && [ "$(st)" = "error: verify failed" ] && [ ! -f $T/rebooted ]'
# 8. APP2 already holds the image: no write, no reboot
setup; cp $SRV/app2.bin $W/dev/mtdblock9; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "already flashed: nothing written, no reboot" '[ "$(st)" = "current" ] && [ ! -f $T/rebooted ] && ! grep -q writing /var/log/openlsc.log'
# 9. a second run while one holds the lock is ignored
setup; mkdir $T/ota.lock; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "concurrent run ignored" 'grep -q "already running, ignored" /var/log/openlsc.log && [ ! -f $T/ota.state ] && [ -d $T/ota.lock ]'
# 10. only http:// URLs and a SHA-512 (an MD5, the old command, is refused)
setup; ota file:///etc/passwd $SIZE "$(hashof $SRV/app2.bin)"
expect "non-http URL refused" '[ "$(st)" = "error: bad url" ]'
setup; ota http://h/app2.bin $SIZE "zz;reboot"
expect "malformed hash refused" '[ "$(st)" = "error: bad hash" ]'
setup; ota http://h/app2.bin $SIZE 0123456789abcdef0123456789abcdef
expect "an MD5 (old command) refused" '[ "$(st)" = "error: bad hash" ] && untouched'
# 12. unsigned, foreign-key and tampered images: refused, flash untouched
setup; cp $W/b.raw $SRV/app2.bin; ota http://h/app2.bin $SIZE "$(printf '%0128d' 0)"
expect "unsigned image refused" '[ "$(st)" = "error: signature" ] && grep -q "no signature trailer" /var/log/openlsc.log && untouched'
setup; sign $W/b.raw $SRV/app2.bin 5 other; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "image signed by another key refused" '[ "$(st)" = "error: signature" ] && grep -q "unknown key" /var/log/openlsc.log && untouched'
setup; H=$(hashof $SRV/app2.bin); printf 'X' | dd of=$SRV/app2.bin bs=1 seek=100000 conv=notrunc 2>/dev/null; ota http://h/app2.bin $SIZE "$H"
expect "tampered image refused" '[ "$(st)" = "error: signature" ] && grep -q "does not match" /var/log/openlsc.log && untouched'
# 13. downgrade guard: installed counter 5, update counter 4
setup; mkraw 67 $W/i.raw 1; sign $W/i.raw $W/dev/mtdblock9 5; cp $W/dev/mtdblock9 $W/inst5.bin
sign $W/b.raw $SRV/app2.bin 4; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "lower counter refused" '[ "$(st)" = "error: downgrade" ] && cmp -s $W/dev/mtdblock9 $W/inst5.bin && [ ! -f $T/rebooted ]'
: > $T/ota.allow_downgrade; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "lower counter with ota.allow_downgrade: written, flag used up" '[ "$(st)" = "rebooting" ] && cmp -s $W/dev/mtdblock9 $SRV/app2.bin && [ ! -f $T/ota.allow_downgrade ]'
setup; mkraw 67 $W/i.raw 1; sign $W/i.raw $W/dev/mtdblock9 5; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "same counter, other image: written" '[ "$(st)" = "rebooting" ] && cmp -s $W/dev/mtdblock9 $SRV/app2.bin'
# 14. release keys: none in the image refuses; the next key alone is accepted
setup; mv $K/release.pub $K/r.pub; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "no release key: refused" '[ "$(st)" = "error: no release key" ] && untouched'
cp /tmp/k2/other.pub $K/release.next.pub; mv $K/r.pub $K/release.pub
setup; sign $W/b.raw $SRV/app2.bin 6 other; ota http://h/app2.bin $SIZE "$(hashof $SRV/app2.bin)"
expect "image signed by the next key accepted" '[ "$(st)" = "rebooting" ]'
rm -f $K/release.next.pub

# 11. every state fits Home Assistant's 23-character limit
expect "all states at most 23 characters" '! awk "/state \"/{s=\$0; sub(/^[^\"]*\"/, \"\", s); sub(/\".*/, \"\", s); if (length(s) > 23) {print s; f=1}} /fail \"/{s=\$0; sub(/^.*fail \"/, \"\", s); sub(/\".*/, \"\", s); if (length(s) + 7 > 23) {print s; f=1}} END{exit !f}" /t/overlay/usr/bin/openlsc-ota'

if [ $fail = 0 ]; then echo "all openlsc-ota tests passed"; else echo "openlsc-ota tests FAILED"; exit 1; fi
