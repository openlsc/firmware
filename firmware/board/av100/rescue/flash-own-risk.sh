#!/bin/sh
# SD rescue: write openlsc/app2-own-risk.bin, any APP2 the owner chose, at the owner's own risk. For a camera whose
# image is broken but still gets this far. An APP2 that does not boot takes this way back with it.
# own_risk_card.py makes the card: it checks the image and writes openlsc/own-risk.txt with the MD5s of the image and of
# this camera's KERNEL and DTB partitions. Nothing is written unless all three match, so a card made for another stock
# version, a damaged file or a leftover image does nothing. OPENLSC_REHEARSAL=1: report only.
# Images allow exactly these bytes (etc/openlsc/rescue.md5): cameras in use refuse a changed script.
PATH=/bin:/sbin:/usr/bin:/usr/sbin; export PATH
sync() { /bin/busybox sync; }      # no sync link (and no touch) in the image's busybox
P=/tmp/sdcard/openlsc
LOG=$P/flash-own-risk.log; IMG=$P/app2-own-risk.bin; CONF=$P/own-risk.txt
APP2_SIZE=0042c000; APP2_BYTES=4374528
MTD=${OPENLSC_TEST_MTD:-/proc/mtd}; DEVDIR=${OPENLSC_TEST_DEVDIR:-/dev}; DROP=${OPENLSC_TEST_DROP:-/proc/sys/vm/drop_caches}   # test hooks (test_main_sh.sh); unset on the camera
up() { read -r u _ < /proc/uptime; echo "$u"; }
log() { echo "[$(up)] $*" >> $LOG; sync; }
done_() { rm -f /tmp/openlsc.hold; exit "$1"; }
refuse() { log "$*: refusing, nothing written"; done_ 1; }
: >> /tmp/openlsc.hold
part() { awk -v n="\"$1\"" '$4 == n { sub(":", "", $1); print $1 }' "$MTD"; }       # by name, never by a fixed index
flashmd5() {     # $1: mtdN. The character device reads the chip itself, not the block device's page cache
  /bin/busybox sync; echo 3 > "$DROP" 2>/dev/null
  if [ -c "$DEVDIR/$1" ]; then md5sum "$DEVDIR/$1"; else md5sum "$DEVDIR/mtdblock${1#mtd}"; fi 2>/dev/null | awk '{print $1}'
}
conf() {         # the one value of $1 in own-risk.txt if it is an MD5, else nothing. Parsed, never sourced
  awk -F= -v k="$1" '{ sub(/\r$/, "") } $1 == k { n++; v = $2 }
    END { if (n == 1 && length(v) == 32 && v !~ /[^0-9a-f]/) print v }' $CONF 2>/dev/null
}
mtd=$(awk '$4 == "\"APP2\"" && $2 == "'$APP2_SIZE'" { sub(":", "", $1); print $1 }' "$MTD")
[ -n "$mtd" ] || refuse "no APP2 partition of size 0x$APP2_SIZE in $MTD"
dev=$DEVDIR/mtdblock${mtd#mtd}
[ -c "$DEVDIR/$mtd" ] || [ -w "$DROP" ] || refuse "no $DEVDIR/$mtd and no drop_caches, a write could not be verified"
want=$(conf APP2_MD5)
[ -n "$want" ] || refuse "own-risk.txt is missing or has no APP2_MD5"
for n in KERNEL DTB; do
  w=$(conf ${n}_MD5); m=$(part $n); h=
  [ -z "$m" ] || h=$(flashmd5 "$m")
  [ -n "$w" ] && [ "$h" = "$w" ] || refuse "this camera's $n is '$h', the card was made for '$w'"
done
img=$(md5sum $IMG 2>/dev/null | awk '{print $1}')
[ "$img" = "$want" ] || refuse "app2-own-risk.bin is '$img', own-risk.txt says $want"
# shellcheck disable=SC2012 # one fixed name, and the image has neither stat nor wc
size=$(ls -l $IMG | awk '{print $5}')
[ "$size" = $APP2_BYTES ] || refuse "app2-own-risk.bin has $size bytes, expected $APP2_BYTES"
cur=$(flashmd5 "$mtd")
[ "$cur" = "$want" ] && { log "$dev already holds this image"; done_ 0; }
if [ "${OPENLSC_REHEARSAL:-0}" = 1 ]; then log "rehearsal: would write $want to $dev (now $cur)"; done_ 0; fi
if [ -x /usr/bin/ak_rtsp ] && [ -n "$(ps | awk '/[a]k_rtsp/ && !/ctl/')" ]; then
  r=$(/usr/bin/ak_rtsp ctl SET power.stay_min 30 2>&1)
  case "$r" in *OK*) log "ak_rtsp holds the board awake: $r";; *) refuse "ak_rtsp did not confirm the awake hold ($r)";; esac
fi
for try in 1 2; do
  log "own risk: writing $want to $dev, which holds $cur (try $try)"
  cat $IMG > "$dev"; sync
  v=$(flashmd5 "$mtd")
  if [ "$v" = "$want" ]; then
    log "verified: $dev holds $v; rebooting into it"
    mv $P/rescue.sh $P/rescue.sh.done 2>/dev/null; sync
    rm -f /tmp/openlsc.hold
    /sbin/reboot; exit 0
  fi
  log "verify FAILED: $dev md5 $v"
done
log "write failed twice: board kept awake (up to 30 min) for a clip restore; keep power connected"
exit 1
