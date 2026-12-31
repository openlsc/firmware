# shellcheck shell=sh
# shellcheck disable=SC2016 # expect evals its single-quoted checks later: the $ is for that eval
# Inner part of test_main_sh.sh: the way back to stock, from overlay/bin/main.sh's rescue guard to the last byte in
# (fake) flash, for two stock versions, in normal and in safe mode; and rescue/flash-own-risk.sh the same way.
# rescue/restore-stock.sh is filled in like compose.py does it. The flash is a file, the images are short stand-ins; nothing here is vendor data.
set -u
# shellcheck source=firmware/board/av100/test_stock_env.sh
. /t/test_stock_env.sh
fail=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }
expect() { if eval "$2"; then ok "$MODE: $1"; else bad "$MODE: $1"; fi; }
W=/tmp/w; C=/tmp/sdcard; DEV=$W/dev/mtdblock9; LOG=$C/openlsc/restore-stock.log
export OPENLSC_TEST_MTD=$W/mtd OPENLSC_TEST_DEVDIR=$W/dev OPENLSC_TEST_DROP=$W/drop
sum() { md5sum "$1" | awk '{print $1}'; }

mkdir -p $W/dev $W/v1 $W/v2 /sbin /usr/bin /usr/share/openlsc /etc/openlsc /mnt $C /var/log /usr/modules
printf 'dev:    size   erasesize  name\nmtd3: 00010000 00010000 "DTB"\nmtd4: 0035a000 00010000 "KERNEL"\nmtd8: 00020000 00010000 "CONFIG"\nmtd9: 0042c000 00010000 "APP2"\n' > $W/mtd
: > /usr/share/openlsc/erased-128k; : > /mnt/216-15fps-mo.conf
for v in v1 v2; do      # two stock versions, each with its own backup, restore script and allowlist
  awk -v v=$v 'BEGIN { while (i++ < 5000) print "stock APP2", v, i }' > $W/$v/app2-stock.bin
  sed "s/@STOCK_MD5@/$(sum $W/$v/app2-stock.bin)/" /t/rescue/restore-stock.sh > $W/$v/rescue.sh
  echo "$(sum $W/$v/rescue.sh)  restore-stock.sh" > $W/$v/rescue.md5
done
awk 'BEGIN { while (i++ < 6000) print "openlsc image", i }' > $W/image.bin
# own risk: a full-size image (4374528 bytes), and this camera's kernel and device tree
awk 'BEGIN { while (i++ < 68352) printf "%-63d\n", i }' > $W/own.bin
echo kernel > $W/dev/mtdblock4; echo dtb > $W/dev/mtdblock3
echo "$(sum /t/rescue/flash-own-risk.sh)  flash-own-risk.sh" > $W/own.md5
mount -t tmpfs none $C 2>/dev/null || true      # /tmp/sdcard must look mounted in /proc/mounts
printf '#!/bin/sh\nexit 0\n' > /sbin/insmod; cp /sbin/insmod /sbin/syslogd; cp /sbin/insmod /sbin/klogd
rm -f /bin/mount /sbin/ifconfig /bin/ifconfig; cp /sbin/insmod /bin/mount; cp /sbin/insmod /sbin/ifconfig
cp /sbin/insmod /usr/bin/osl; cp /sbin/insmod /usr/bin/camera-relay
printf '#!/bin/sh\nwhile :; do sleep 1; done\n' > /usr/bin/hbfeed
rm -f /sbin/reboot; printf '#!/bin/sh\n: > /tmp/rebooted\n' > /sbin/reboot
# cat: writes of an image are cut short while /tmp/bad.writes is above 0
rm -f /bin/cat
/bin/busybox cat > /bin/cat <<'EOF'
#!/bin/busybox sh
n=0; [ -f /tmp/bad.writes ] && read -r n < /tmp/bad.writes
case "$1" in */app2-stock.bin|*/app2-own-risk.bin) if [ "$n" -gt 0 ]; then echo $((n-1)) > /tmp/bad.writes; exec /bin/busybox head -c 1000 "$1"; fi;; esac
exec /bin/busybox cat "$@"
EOF
chmod 755 /bin/cat /bin/mount /sbin/insmod /sbin/syslogd /sbin/klogd /sbin/ifconfig /sbin/reboot /usr/bin/hbfeed /usr/bin/osl /usr/bin/camera-relay

setup() {   # $1: the version the camera's image was built from, $2: the script on the card, $3: the backup on the card
  rm -rf /etc/config/openlsc $C/openlsc /var/log/openlsc.log /tmp/ak.log /tmp/rebooted /tmp/openlsc.hold /tmp/bad.writes
  mkdir -p /etc/config/openlsc $C/openlsc; : > $W/drop
  cp $W/image.bin $DEV
  cp $W/"$1"/rescue.md5 /etc/openlsc/rescue.md5
  cp $W/"$2"/rescue.sh $C/openlsc/rescue.sh
  cp $W/"$3"/app2-stock.bin $C/openlsc/app2-stock.bin
  [ "$MODE" != safe ] || echo 4 > /etc/config/openlsc/.short_boots
  printf '#!/bin/sh\n[ "$1" = ctl ] && { echo OK; exit 0; }\necho "[power] wake timer"\nsleep 30\n' > /usr/bin/ak_rtsp
  chmod 755 /usr/bin/ak_rtsp
}
own() {   # a card from own_risk_card.py, for the camera's own kernel and device tree
  setup v1 v1 v1; rm $C/openlsc/app2-stock.bin
  LOG=$C/openlsc/flash-own-risk.log
  cat $W/v1/rescue.md5 $W/own.md5 > /etc/openlsc/rescue.md5
  cp /t/rescue/flash-own-risk.sh $C/openlsc/rescue.sh; cp $W/own.bin $C/openlsc/app2-own-risk.bin
  own_conf "$(sum $W/own.bin)" "$(sum $W/dev/mtdblock4)" "$(sum $W/dev/mtdblock3)"
}
own_conf() { printf '# test\nAPP2_MD5=%s\nKERNEL_MD5=%s\nDTB_MD5=%s\n' "$1" "$2" "$3" > $C/openlsc/own-risk.txt; }
cleanup() {
  for pat in 'main[.]sh' 'hbfeed|ak_rtsp|camera-relay|rescue'; do
    for p in $(ps -o pid,args | awk -v pat="$pat" '$0 ~ pat && !/awk/{print $1}'); do kill -9 "$p" 2>/dev/null; done
  done
}
run() { ( cd / && timeout 20 sh /t/overlay/bin/main.sh > /dev/null 2>&1 ); sleep 3; cleanup; }
logged() { awk -v s="$1" 'index($0, s) { f = 1 } END { exit !f }' "$2" 2>/dev/null; }
restored() { cmp -s $DEV $W/"$1"/app2-stock.bin && [ -f /tmp/rebooted ] && [ -f $C/openlsc/rescue.sh.done ] && logged "verified: $DEV is stock" $LOG; }
untouched() { cmp -s $DEV $W/image.bin && [ ! -f /tmp/rebooted ] && ! logged "writing" $LOG; }
flashed() { cmp -s $DEV $W/own.bin && [ -f /tmp/rebooted ] && [ -f $C/openlsc/rescue.sh.done ] && logged "verified: $DEV holds" $LOG; }

for MODE in normal safe; do
  setup v1 v1 v1; run
  if [ $MODE = safe ]; then expect "this run is in safe mode" 'logged "safe mode: heartbeat only" /var/log/openlsc.log'
  else expect "this run started ak_rtsp" 'logged "ak_rtsp launched" /var/log/openlsc.log'; fi
  expect "version 1 image restores the version 1 backup" 'restored v1'
  setup v2 v2 v2; run
  expect "version 2 image restores the version 2 backup" 'restored v2'
  setup v1 v1 v2; run
  expect "the other version's backup is refused" 'untouched && logged "is not the stock APP2: refusing" $LOG'
  setup v1 v2 v2; run
  expect "the other version's script and backup are refused" 'untouched && logged "not allowed, ignored" /var/log/openlsc.log'
  setup v1 v1 v1; echo x >> $C/openlsc/app2-stock.bin; run
  expect "a damaged backup is refused" 'untouched && logged "is not the stock APP2: refusing" $LOG'
  setup v1 v1 v1; rm $C/openlsc/app2-stock.bin; run
  expect "a missing backup is refused" 'untouched && logged "is not the stock APP2: refusing" $LOG'
  setup v1 v1 v1; echo '# edited' >> $C/openlsc/rescue.sh; run
  expect "an edited script is refused" 'untouched && logged "not allowed, ignored" /var/log/openlsc.log'
  setup v1 v1 v1; cp /t/rescue/restore-stock.sh $C/openlsc/rescue.sh; run
  expect "the script as it is in the source tree is refused" 'untouched && logged "not allowed, ignored" /var/log/openlsc.log'
  setup v1 v1 v1; echo 1 > /tmp/bad.writes; run
  expect "a bad write is noticed and written again" 'restored v1 && logged "verify FAILED" $LOG && logged "(try 2)" $LOG'
  setup v1 v1 v1; echo 2 > /tmp/bad.writes; run
  expect "two bad writes: no reboot, board kept awake" '[ ! -f /tmp/rebooted ] && [ -f /tmp/openlsc.hold ] && logged "restore failed twice" $LOG'

  own; run
  expect "own risk: the chosen image is written" 'flashed'
  own; awk '{ printf "%s\r\n", $0 }' $C/openlsc/own-risk.txt > $W/crlf; cp $W/crlf $C/openlsc/own-risk.txt; run
  expect "own risk: a confirmation saved on Windows works" 'flashed'
  own; rm $C/openlsc/own-risk.txt; run
  expect "own risk: no confirmation, no write" 'untouched && logged "own-risk.txt is missing" $LOG'
  own; echo x >> $C/openlsc/own-risk.txt; echo "APP2_MD5=$(sum $W/image.bin)" >> $C/openlsc/own-risk.txt; run
  expect "own risk: an ambiguous confirmation, no write" 'untouched && logged "own-risk.txt is missing or has no APP2_MD5" $LOG'
  own; echo 'x' | dd of=$C/openlsc/app2-own-risk.bin bs=1 seek=5000 conv=notrunc 2>/dev/null; run
  expect "own risk: a damaged image, no write" 'untouched && logged "own-risk.txt says" $LOG'
  own; rm $C/openlsc/app2-own-risk.bin; run
  expect "own risk: a missing image, no write" 'untouched && logged "own-risk.txt says" $LOG'
  own; cp $W/image.bin $C/openlsc/app2-own-risk.bin; own_conf "$(sum $W/image.bin)" "$(sum $W/dev/mtdblock4)" "$(sum $W/dev/mtdblock3)"; run
  expect "own risk: an image of the wrong size, no write" 'untouched && logged "bytes, expected 4374528" $LOG'
  own; own_conf "$(sum $W/own.bin)" "$(sum $W/own.bin)" "$(sum $W/dev/mtdblock3)"; run
  expect "own risk: a card for another kernel, no write" 'untouched && logged "KERNEL is" $LOG'
  own; own_conf "$(sum $W/own.bin)" "$(sum $W/dev/mtdblock4)" "$(sum $W/own.bin)"; run
  expect "own risk: a card for another device tree, no write" 'untouched && logged "DTB is" $LOG'
  own; own_conf "$(sum $W/own.bin)" "" ""; run
  expect "own risk: a confirmation without kernel and device tree, no write" 'untouched && logged "KERNEL is" $LOG'
  own; cp $W/v1/rescue.md5 /etc/openlsc/rescue.md5; run
  expect "own risk: an image that does not allow the script, no write" 'untouched && logged "not allowed, ignored" /var/log/openlsc.log'
  own; echo 1 > /tmp/bad.writes; run
  expect "own risk: a bad write is noticed and written again" 'flashed && logged "verify FAILED" $LOG && logged "(try 2)" $LOG'
  own; echo 2 > /tmp/bad.writes; run
  expect "own risk: two bad writes: no reboot, board kept awake" '[ ! -f /tmp/rebooted ] && [ -f /tmp/openlsc.hold ] && logged "write failed twice" $LOG'
  LOG=$C/openlsc/restore-stock.log
done
MODE=normal
own; cp $W/own.bin $DEV; run
expect "own risk: the image is already there, nothing to do" 'cmp -s $DEV $W/own.bin && [ ! -f /tmp/rebooted ] && logged "already holds this image" $LOG'
own; rm $W/drop; run
expect "own risk: a write that could not be verified is not made" 'untouched && logged "could not be verified" $LOG'
own; printf '#!/bin/sh\nexit 1\n' > /usr/bin/ak_rtsp; run
expect "own risk: ak_rtsp exits at once: the chosen image is still written" 'flashed'
own; export OPENLSC_REHEARSAL=1; ( cd / && timeout 60 sh $C/openlsc/rescue.sh ); unset OPENLSC_REHEARSAL
expect "own risk: a rehearsal only reports" 'untouched && logged "rehearsal: would write" $LOG'
cleanup; LOG=$C/openlsc/restore-stock.log
setup v1 v1 v1; printf '#!/bin/sh\nexit 1\n' > /usr/bin/ak_rtsp; run
expect "ak_rtsp exits at once (issue #24): the backup is still restored" 'restored v1'

if [ $fail = 0 ]; then echo "all rescue tests passed"; else echo "rescue tests FAILED"; exit 1; fi
