#!/bin/sh
# install-solar.sh DIR: run by setupd once the form is accepted (solar camera). Backs up the flash, puts the settings
# on the card for main.sh to import at first boot, writes APP2 (stock cameras) and restarts. Progress goes to stdout (setupd shows it) and to the card log. No password is ever printed.
DIR=$1
CARD=${INST_CARD:-/tmp/sdcard}
mkdir -p "$CARD"/installer/log
CARDLOG=$CARD/installer/log/solar.log
# shellcheck source=installer/scripts/lib.sh
. "$DIR"/scripts/lib.sh
P=$CARD/installer/payload/solar
F=$P/facts
OSL=$DIR/bin/osl
mode=$(kv "$DIR"/info mode); mac=$(kv "$DIR"/info mac); bat=$(kv "$DIR"/info battery)
[ "$mode" = stock ] || [ "$mode" = ours ] || die "this camera is not supported (mode $mode)"
total=3; [ "$mode" = stock ] && total=6
n=0; next() { n=$((n+1)); step "$n/$total $*"; }

if [ "$mode" = stock ]; then
  next "checking the card and the battery"
  if [ -n "$bat" ]; then [ "$bat" -ge 30 ] || die "battery at $bat %: charge it to 30 % or more first"
  else log "battery level unknown: going on"; fi
  [ "$(md5 "$P"/app2-candidate.img)" = "$(kv "$F" IMAGE_MD5)" ] || die "the firmware image on the card is damaged"
  [ "$(md5 "$P"/app2-stock.img)" = "$(kv "$F" STOCK_MD5)" ] || die "the stock image on the card is damaged"

  next "backing up the whole flash to the card (read twice)"
  B=$(backup_dir "$CARD" solar "$mac")
  backup_flash "$B"
  log "backup complete: ${B#"$CARD"/}"
fi

next "writing the settings to the card"
cd_=$(kv "$DIR"/info carddir); [ "$cd_" = akam ] || cd_=openlsc   # akam: an Akam image (solar-start.sh)
K=$CARD/$cd_
mkdir -p "$K" || die "cannot create $cd_/ on the card"
{ echo "SSID=$(ans wifi_ssid)"; echo "PASS=$(ans wifi_pass)"; } > "$K"/wifi.env || die "cannot write wifi.env"
log "wifi: $(ans wifi_ssid)"
if [ -n "$(ans mqtt_host)" ]; then
  { echo "MQTT_HOST=$(ans mqtt_host)"; echo "MQTT_PORT=$(ans mqtt_port)"; echo "MQTT_USER=$(ans mqtt_user)"; echo "MQTT_PASS=$(ans mqtt_pass)"; } > "$K"/mqtt.env ||
    die "cannot write mqtt.env"
  log "mqtt: $(ans mqtt_user)@$(ans mqtt_host):$(ans mqtt_port)"
fi
if [ -n "$(ans ntp1)$(ans ntp2)$(ans ntp3)" ]; then
  for k in ntp1 ntp2 ntp3; do v=$(ans $k); [ -z "$v" ] || echo "server=$v"; done > "$K"/ntp.conf
  log "ntp: $(awk -F= '{ printf "%s ", $2 }' "$K"/ntp.conf)"
fi
if [ -n "$(ans autosleep)$(ans awake_s)$(ans event_s)" ]; then
  a=$(ans autosleep); w=$(ans awake_s); e=$(ans event_s)
  printf 'autosleep=%s\nawake_s=%s\nevent_s=%s\n' "${a:-1}" "${w:-600}" "${e:-60}" > "$K"/power.conf
  log "power: autosleep ${a:-1}, awake ${w:-600} s, event ${e:-60} s"
fi
if [ -n "$(ans aic_host)" ]; then
  { ans aic_host; ans aic_port; ans aic_client; ans aic_user; ans aic_pass; } > "$K"/aic-mqtt.conf || die "cannot write aic-mqtt.conf"
  log "standby wake: $(ans aic_user)@$(ans aic_host):$(ans aic_port)"
fi
sync

if [ "$mode" = stock ]; then
  next "writing the firmware (do not unplug)"
  mtd=$(part APP2 0042c000); dev=$DEV/mtdblock$mtd
  [ -n "$mtd" ] || die "APP2 not found"
  [ -c "$DEV"/mtd"$mtd" ] || [ -w "$DROP" ] || die "the write could not be verified on flash (no raw device, no drop_caches)"
  [ -n "$(pids hbfeed)" ] || die "the heartbeat is not running"
  cat "$P"/app2-candidate.img > "$dev"; sync
  v=$(flash_md5 "$mtd")
  if [ "$v" != "$(kv "$F" IMAGE_MD5)" ]; then
    log "verify FAILED ($v); writing stock back"
    for try in 1 2; do
      cat "$P"/app2-stock.img > "$dev"; sync
      [ "$(flash_md5 "$mtd")" = "$(kv "$F" STOCK_MD5)" ] && die "stock APP2 restored and verified (try $try); the camera is unchanged"
      log "stock restore try $try FAILED"
    done
    die "APP2 is neither image. KEEP THE CAMERA POWERED; restore APP2 with a flash clip (docs/av100/)"
  fi
  log "firmware verified ($v)"
fi

next "disarming the card"
[ ! -e "$CARD"/test_shell/go ] || mv "$CARD"/test_shell/go "$CARD"/test_shell/.go.installer-done
[ ! -e "$CARD"/setup/ARM ] || mv "$CARD"/setup/ARM "$CARD"/setup/ARM.done
sync

next "restarting"
log "done; the camera restarts and joins $(ans wifi_ssid)"
# CMD_ACTION_REBOOT 0x10 restarts the AIC and the board (no flash write).
( sleep 4; sync; OSL_WAIT=1 $OSL 779 10 > /dev/null 2>&1; sleep 20; reboot -f ) </dev/null >/dev/null 2>&1 &
exit 0
