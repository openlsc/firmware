#!/bin/sh
# restore-indoor.sh DIR: run by setupd for POST /api/restore (indoor camera running OpenLSC, card with a complete
# backup of this camera made on its original firmware: lib.sh restore_pick). Writes back only the APP partition (mtd7)
# and the CONFIG partition (mtd6) from that backup, each with flash_tool and a read-back check, as install-indoor.sh
# writes APP; UBOOT, ENV, ENVBK, DTB, KERNEL and ROOTFS are never written. The running APP and CONFIG are kept in RAM
# first: when the original APP does not verify, OpenLSC is written back, and when the original CONFIG does not verify,
# the previous CONFIG is. After a failed write the camera is never restarted and the card stays armed. Once both
# verify, the card is disarmed and the camera restarts into its original firmware. No setting or password is printed.
DIR=$1
CARD=${INST_CARD:-/tmp/sd}
mkdir -p "$CARD"/installer/log
CARDLOG=$CARD/installer/log/indoor.log
# shellcheck source=installer/scripts/lib.sh
. "$DIR"/scripts/lib.sh
CFG=${INST_CFG:-/etc/config}
P=$CARD/installer/payload/indoor
F=$P/facts
T=${INST_TMP:-/tmp}/inst-restore
mac=$(kv "$DIR"/info mac)
total=6
n=0; next() { n=$((n+1)); step "$n/$total $*"; }

# write_part N FILE MD5 TRIES: flash_tool FILE onto mtdN until the chip reads back MD5, at most TRIES times.
write_part() {
  _t=0
  while [ "$_t" -lt "$4" ]; do
    _t=$((_t+1))
    "$T"/flash_tool "$2" "$DEV"/mtd"$1" > "$T"/flash_tool.log 2>&1
    _rc=$?
    _got=$(flash_md5 "$1")
    log "flash_tool mtd$1 ${2##*/} try $_t: exit $_rc, read back $_got"
    [ $_rc -eq 0 ] && [ "$_got" = "$3" ] && return 0
  done
  return 1
}

next "checking the camera and the card"
[ "$(kv "$DIR"/info running)" = ours ] || die "this camera does not run OpenLSC: nothing to restore"
[ "$(part APP 00500000)" = 7 ] || die "unexpected partition table: APP is not mtd7 of 5 MiB"
[ "$(part CONFIG)" = 6 ] || die "unexpected partition table: CONFIG is not mtd6"
[ -n "$(kv "$F" STOCK_MD5)" ] || die "the card lists no stock firmware"
[ "$(md5 "$P"/flash_tool)" = "$(kv "$F" FLASH_TOOL_MD5)" ] || die "flash_tool on the card is damaged"
B=$(restore_pick "$CARD" "$mac" "$F") || die "this card holds no complete backup of this camera (MAC $mac) made on its original firmware; nothing was written"
appmd5=$(awk '$2 == "mtd7-APP.bin" { print $1 }' "$B"/MD5SUMS)
cfgmd5=$(awk '$2 == "mtd6-CONFIG.bin" { print $1 }' "$B"/MD5SUMS)
log "backup ${B#"$CARD"/}: $(kv "$F" STOCK_"$appmd5")"

next "copying the backup and flash_tool to RAM"
rm -rf "$T"; mkdir -p "$T" || die "cannot create $T"
{ cp "$P"/flash_tool "$T"/flash_tool && chmod 755 "$T"/flash_tool; } || die "cannot copy flash_tool"
{ cp "$B"/mtd7-APP.bin "$T"/app.bin && [ "$(md5 "$T"/app.bin)" = "$appmd5" ]; } || die "the APP copy in RAM is damaged (not enough RAM?); nothing was written"
{ cp "$B"/mtd6-CONFIG.bin "$T"/config.bin && [ "$(md5 "$T"/config.bin)" = "$cfgmd5" ]; } || die "the CONFIG copy in RAM is damaged; nothing was written"

next "keeping a copy of the running firmware in RAM"
# The fallback: what is on the chip now, each partition read twice (block device into the file, then the raw chip).
# save_part N: T/curN.bin, prints its md5; fails when the two reads never match.
save_part() {
  for _t in 1 2 3; do
    cat "$DEV"/mtdblock"$1" > "$T"/cur"$1".bin || return 1
    _a=$(md5 "$T"/cur"$1".bin)
    [ -n "$_a" ] && [ "$_a" = "$(flash_md5 "$1")" ] && { echo "$_a"; return 0; }
    log "mtd$1: the two reads differ, try $_t" >&2
  done
  return 1
}
cur7=$(save_part 7) || die "mtd7: cannot read it twice the same; nothing was written"
cur6=$(save_part 6) || die "mtd6: cannot read it twice the same; nothing was written"

next "writing the original firmware (APP, do not unplug)"
# OpenLSC's video service is PAUSED (SIGSTOP), not killed: the stock /usr/bin/watchdog restarts ak_rtsp_wrapper the
# moment it exits, from the APP being rewritten, and the restarted wrapper starts wpa_supplicant on wlan0, which takes
# the setup access point down (seen on a 3215672.3: the page froze at this step). A stopped process has not exited, so
# nothing is restarted; the camera restarts after step 6 anyway. ak_rtsp does not feed the hardware watchdog (swdog.h).
for _n in ak_rtsp_wrapper ak_rtsp; do for _p in $(pids "$_n"); do kill -STOP "$_p" 2>/dev/null; done; done
kill9 anyka_ipc
[ -c "$DEV"/mtd7 ] || mknod "$DEV"/mtd7 c 90 14 || die "cannot create $DEV/mtd7; nothing was written"
if ! write_part 7 "$T"/app.bin "$appmd5" 3; then
  log "the original APP did not verify: writing OpenLSC back"
  write_part 7 "$T"/cur7.bin "$cur7" 2 && die "OpenLSC written back and verified: the camera is unchanged. Power it off and on to use it as before"
  die "APP is neither image. KEEP THE CAMERA POWERED and restore it over UART (docs/manual/flash-and-restore.md) with ${B#"$CARD"/}"
fi
log "original APP verified ($appmd5)"

next "writing the original settings (CONFIG, do not unplug)"
# /etc/config is this partition, a flash file system that writes in the background (garbage collection, and every
# sync). Writing the raw partition underneath a writable mount can be undone or corrupted by the next such write, so
# CONFIG is only written once it is unmounted or read-only. The OpenLSC helpers that write settings are stopped first
# (the access point and setupd stay: the owner is watching this page).
kill9 openlsc_net.sh; kill9 openlsc_ntp.sh; kill9 openlsc_relay.sh; kill9 openlsc_mqtt.sh
sync
cfg_free=1
if umount "$CFG" 2>/dev/null; then log "CONFIG unmounted"
elif mount -o remount,ro "$CFG" 2>/dev/null; then log "CONFIG remounted read-only"
else cfg_free=0; fi
if [ "$cfg_free" = 0 ]; then
  # The original APP is back and verified; it starts fine with this CONFIG (it still holds the stock files, OpenLSC
  # only added its own). Safer than a write the file system may overwrite.
  log "CONFIG is in use and could not be made read-only: left as it is. The original firmware starts with the settings OpenLSC left (Wi-Fi included); nothing is lost. If the original app cannot reach the camera, reset it with its button and pair it again."
else
[ -c "$DEV"/mtd6 ] || mknod "$DEV"/mtd6 c 90 12 || die "cannot create $DEV/mtd6. The original APP is back: power the camera off and on, it starts the original firmware with the settings it had under OpenLSC"
if ! write_part 6 "$T"/config.bin "$cfgmd5" 3; then
  log "the original CONFIG did not verify: writing the previous one back"
  write_part 6 "$T"/cur6.bin "$cur6" 2 &&
    die "the original APP is back, CONFIG kept the settings it had under OpenLSC. Power the camera off and on: it starts the original firmware"
  die "CONFIG is neither. The original APP is back; power the camera off and on. If it does not start, restore it over UART (docs/manual/flash-and-restore.md) with ${B#"$CARD"/}"
fi
log "original CONFIG verified ($cfgmd5)"
fi

next "disarming the card and restarting"
# AKAM_MAINTENANCE: the flag name an Akam image honours (for Akam installs)
for f in _ht_ap_mode.conf hostapd OPENLSC_MAINTENANCE AKAM_MAINTENANCE; do [ ! -e "$CARD"/$f ] || mv "$CARD"/$f "$CARD"/$f.done; done
sync
log "done; the camera restarts with its original firmware. Take the card out once it runs."
( sleep 4; sync; umount "$CARD" 2>/dev/null; reboot -f ) </dev/null >/dev/null 2>&1 &
exit 0
