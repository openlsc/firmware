# shellcheck shell=sh
# shellcheck disable=SC2016 # expect evals its single-quoted checks later: the $ is for that eval
# Inner half of test_main_sh.sh for the flash scripts: the installer (card/go.flash-app2.in, filled in like
# compose.py does) and rescue/restore-stock.sh, against a fake /proc/mtd and a fake APP2 partition file.
set -u
# shellcheck source=firmware/board/av100/test_stock_env.sh
. /t/test_stock_env.sh
fail=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }
expect() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
SIZE=$((0x42c000))
W=/tmp/w; C=/tmp/sdcard
mkimg() { awk -v c="$1" -v n=$SIZE 'BEGIN { s = sprintf("%c", c); while (n-- > 0) printf "%s", s }' > "$2"; }
setup() {
  rm -rf $W $C; mkdir -p $W/dev $C/test_shell $C/flash $C/openlsc /tmp/fakebin
  printf 'dev:    size   erasesize  name\nmtd8: 00020000 00010000 "CONFIG"\nmtd9: 0042c000 00010000 "APP2"\n' > $W/mtd
  mkimg 83 $W/stock.bin; mkimg 67 $W/cand.bin          # 'S' and 'C' filled stand-ins
  cp $W/stock.bin $W/dev/mtdblock9
  cp $W/stock.bin $C/flash/app2-stock.bin; cp $W/cand.bin $C/flash/app2-candidate.bin
  printf '#!/bin/sh\nwhile :; do sleep 1; done\n' > $C/flash/hbfeed
  S=$(md5sum $W/stock.bin | awk '{print $1}'); K=$(md5sum $W/cand.bin | awk '{print $1}'); H=$(md5sum $C/flash/hbfeed | awk '{print $1}')
  sed -e "s/@STOCK_MD5@/$S/" -e "s/@CAND_MD5@/$K/" -e "s/@HBFEED_MD5@/$H/" /t/card/go.flash-app2.in > $C/test_shell/go
  chmod 755 $C/test_shell/go
  rm -f /tmp/fakebin/*; : > $W/drop
}
install() { ( OPENLSC_TEST_MTD=$W/mtd OPENLSC_TEST_DEVDIR=$W/dev OPENLSC_TEST_DROP=${DROPF:-$W/drop} OPENLSC_TEST_PATH=/tmp/fakebin timeout 60 sh $C/test_shell/go ) > /dev/null 2>&1; }
cleanup() { for p in $(ps -o pid,args | awk '/hbfeed/ && !/awk/{print $1}'); do kill -9 "$p" 2>/dev/null; done; }

# 1. stock -> candidate, verified, disarmed
setup; install
expect "installer writes and verifies the candidate" 'cmp -s $W/dev/mtdblock9 $W/cand.bin && awk "/verified:/{f=1} END{exit !f}" $C/flash-app2.log'
expect "installer disarms itself" '[ ! -f $C/test_shell/go ] && [ -f $C/test_shell/.go.flash-app2.done ]'
expect "installer kept the heartbeat up" '[ -n "$(ps -o args | awk "/tmp\/hbfeed/ && !/awk/")" ]'
cleanup
# 2. refuses a partition that is neither image
setup; mkimg 88 $W/dev/mtdblock9; install
expect "installer refuses an unknown APP2" 'awk "/is not the stock APP2: refusing/{f=1} END{exit !f}" $C/flash-app2.log && [ "$(md5sum < $W/dev/mtdblock9)" = "$(mkimg 88 /dev/stdout | md5sum)" ]'
cleanup
# 3. refuses a corrupted card image
setup; printf 'x' >> $C/flash/app2-candidate.bin; install
expect "installer refuses a bad candidate file" 'awk "/app2-candidate.bin does not match/{f=1} END{exit !f}" $C/flash-app2.log && cmp -s $W/dev/mtdblock9 $W/stock.bin'
cleanup
# 4. refuses an APP2 entry of the wrong size
setup; sed -i 's/0042c000/00400000/' $W/mtd; install
expect "installer refuses a wrong-size APP2" 'awk "/no APP2 partition/{f=1} END{exit !f}" $C/flash-app2.log && cmp -s $W/dev/mtdblock9 $W/stock.bin'
cleanup
# 5. a bad write (fake cat corrupts the candidate) ends with stock written back and verified
setup
cat > /tmp/fakebin/cat <<EOF
#!/bin/sh
case "\$1" in *app2-candidate.bin) /bin/cat "\$1" | head -c 1000;; *) exec /bin/cat "\$@";; esac
EOF
chmod 755 /tmp/fakebin/cat
install
expect "bad write: stock restored and verified" 'cmp -s $W/dev/mtdblock9 $W/stock.bin && awk "/stock restored and verified/{f=1} END{exit !f}" $C/flash-app2.log'
cleanup
# 6. already flashed: nothing to do
setup; cp $W/cand.bin $W/dev/mtdblock9; install
expect "installer leaves an already flashed APP2 alone" 'awk "/already holds the candidate/{f=1} END{exit !f}" $C/flash-app2.log'
cleanup

# 7. no raw MTD device and no drop_caches: the readback could come from the page cache, so no write at all
setup; DROPF=/nonexistent install
expect "installer refuses when the write cannot be verified on flash" 'awk "/could not be verified on flash; refusing/{f=1} END{exit !f}" $C/flash-app2.log && cmp -s $W/dev/mtdblock9 $W/stock.bin'
cleanup
setup; install
expect "installer logs its readback method and drops caches" 'awk "/verify readback: .*after drop_caches/{f=1} END{exit !f}" $C/flash-app2.log && [ "$(cat $W/drop)" = 3 ]'
cleanup

# restore-stock.sh
rsetup() {
  setup; cp $W/cand.bin $W/dev/mtdblock9; cp $W/stock.bin $C/openlsc/app2-stock.bin
  S=$(md5sum $W/stock.bin | awk '{print $1}')
  sed "s/^STOCK_MD5=.*/STOCK_MD5=$S/" /t/rescue/restore-stock.sh > $C/openlsc/rescue.sh
  mkdir -p /sbin; printf '#!/bin/sh\n: > /tmp/rebooted\n' > /sbin/reboot; chmod 755 /sbin/reboot; rm -f /tmp/rebooted /tmp/openlsc.hold
}
restore() { ( OPENLSC_TEST_MTD=$W/mtd OPENLSC_TEST_DEVDIR=$W/dev OPENLSC_TEST_DROP=$W/drop timeout 60 sh $C/openlsc/rescue.sh ) > /dev/null 2>&1; }
rsetup; OPENLSC_REHEARSAL=1 restore
expect "restore rehearsal writes nothing" 'cmp -s $W/dev/mtdblock9 $W/cand.bin && awk "/rehearsal: would write/{f=1} END{exit !f}" $C/openlsc/restore-stock.log && [ ! -f /tmp/openlsc.hold ]'
rsetup; restore
expect "restore writes stock, verifies and reboots" 'cmp -s $W/dev/mtdblock9 $W/stock.bin && [ -f /tmp/rebooted ] && [ -f $C/openlsc/rescue.sh.done ]'
rsetup; printf 'x' >> $C/openlsc/app2-stock.bin; restore
expect "restore refuses a card image that is not stock" 'cmp -s $W/dev/mtdblock9 $W/cand.bin && awk "/is not the stock APP2: refusing/{f=1} END{exit !f}" $C/openlsc/restore-stock.log && [ ! -f /tmp/rebooted ]'

if [ $fail = 0 ]; then echo "all flash script tests passed"; else echo "flash script tests FAILED"; exit 1; fi
