#!/bin/sh
# SD rescue: write the stock APP2 back (rollback to the stock firmware) from openlsc/app2-stock.bin on the card.
# Runs from the image's main.sh, also in safe mode; needs no network. Holds the board awake for the write: in safe
# mode through /tmp/openlsc.hold; with ak_rtsp running also through power.stay_min (killing ak_rtsp would reboot
# the AIC). Never writes unless the card image is the verified stock APP2. OPENLSC_REHEARSAL=1: report only.
PATH=/bin:/sbin:/usr/bin:/usr/sbin; export PATH
sync() { /bin/busybox sync; }      # no sync link (and no touch) in the image's busybox
P=/tmp/sdcard/openlsc; [ -d $P ] || [ ! -d /tmp/sdcard/akam ] || P=/tmp/sdcard/akam   # akam/: a card made for Akam installs
LOG=$P/restore-stock.log
STOCK_MD5=9be8aea4b368995c78a1b31ebd196dec
APP2_SIZE=0042c000
MTD=${OPENLSC_TEST_MTD:-/proc/mtd}; DEVDIR=${OPENLSC_TEST_DEVDIR:-/dev}; DROP=${OPENLSC_TEST_DROP:-/proc/sys/vm/drop_caches}   # test hooks (test_main_sh.sh); unset on the camera
up() { read -r u _ < /proc/uptime; echo "$u"; }
log() { echo "[$(up)] $*" >> $LOG; sync; }
done_() { rm -f /tmp/openlsc.hold; exit "$1"; }
: >> /tmp/openlsc.hold
# APP2 by name, never by a fixed index: "mtd9: 0042c000 00010000 \"APP2\""
mtd=$(awk '$4 == "\"APP2\"" && $2 == "'$APP2_SIZE'" { sub(":", "", $1); print $1 }' "$MTD")
[ -n "$mtd" ] || { log "no APP2 partition of size 0x$APP2_SIZE in $MTD: refusing"; done_ 1; }
dev=$DEVDIR/mtdblock${mtd#mtd}
raw=$DEVDIR/$mtd                     # the MTD character device reads the chip itself, not the block device's page cache
flashmd5() {
  /bin/busybox sync; echo 3 > "$DROP" 2>/dev/null
  if [ -c "$raw" ]; then md5sum "$raw"; else md5sum "$dev"; fi 2>/dev/null | awk '{print $1}'
}
if [ -c "$raw" ]; then RB="$raw (raw flash)"; elif [ -w "$DROP" ]; then RB="$dev after drop_caches"; else RB=; fi
log "verify readback: ${RB:-$dev, page cache possible (no $raw, no drop_caches)}"
cur=$(flashmd5)
[ "$cur" = "$STOCK_MD5" ] && { log "$dev is already stock"; done_ 0; }
img=$(md5sum $P/app2-stock.bin 2>/dev/null | awk '{print $1}')
[ "$img" = "$STOCK_MD5" ] || { log "card app2-stock.bin md5 '$img' is not the stock APP2: refusing"; done_ 1; }
if [ "${OPENLSC_REHEARSAL:-0}" = 1 ]; then log "rehearsal: would write the stock APP2 to $dev (now $cur)"; done_ 0; fi
if [ -x /usr/bin/ak_rtsp ] && [ -n "$(ps | awk '/[a]k_rtsp/ && !/ctl/')" ]; then
  r=$(/usr/bin/ak_rtsp ctl SET power.stay_min 30 2>&1)
  case "$r" in *OK*) log "ak_rtsp holds the board awake: $r";; *) log "ak_rtsp did not confirm the awake hold ($r): refusing"; done_ 1;; esac
fi
for try in 1 2; do
  log "writing the stock APP2 to $dev (try $try)"
  cat $P/app2-stock.bin > "$dev"; sync
  v=$(flashmd5)
  if [ "$v" = "$STOCK_MD5" ]; then
    log "verified: $dev is stock; rebooting into the stock firmware"
    mv $P/rescue.sh $P/rescue.sh.done 2>/dev/null; sync
    rm -f /tmp/openlsc.hold
    /sbin/reboot; exit 0
  fi
  log "verify FAILED: $dev md5 $v"
done
log "restore failed twice: board kept awake (up to 30 min) for the clip restore; keep power connected"
exit 1
