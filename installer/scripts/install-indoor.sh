#!/bin/sh
# install-indoor.sh DIR: run by setupd once the form is accepted (indoor camera). Backs up the flash, writes the
# settings into CONFIG, writes the APP partition (stock cameras only) and restarts. Progress goes to stdout (setupd
# shows it) and to the card log. No password is ever printed.
DIR=$1
CARD=${INST_CARD:-/tmp/sd}
mkdir -p "$CARD"/installer/log
CARDLOG=$CARD/installer/log/indoor.log
# shellcheck source=installer/scripts/lib.sh
. "$DIR"/scripts/lib.sh
CFG=${INST_CFG:-/etc/config}
# confdir (indoor-start.sh): akam when the camera runs an Akam image, which reads /etc/config/akam and the realm akam
# (for Akam installs); openlsc otherwise.
confdir=$(kv "$DIR"/info confdir); [ "$confdir" = akam ] || confdir=openlsc
A=$CFG/$confdir
REALM=openlsc; [ "$confdir" = openlsc ] || REALM=akam
P=$CARD/installer/payload/indoor
F=$P/facts
mode=$(kv "$DIR"/info mode); mac=$(kv "$DIR"/info mac)
[ "$mode" = stock ] || [ "$mode" = ours ] || die "this camera is not supported (mode $mode)"
total=4; [ "$mode" = stock ] && total=6
n=0; next() { n=$((n+1)); step "$n/$total $*"; }

if [ "$mode" = stock ]; then
  next "checking the card"
  [ "$(md5 "$P"/app.squashfs)" = "$(kv "$F" IMAGE_MD5)" ] || die "the firmware image on the card is damaged"
  [ "$(md5 "$P"/flash_tool)" = "$(kv "$F" FLASH_TOOL_MD5)" ] || die "flash_tool on the card is damaged"
  { cp "$P"/flash_tool /tmp/flash_tool && chmod 755 /tmp/flash_tool; } || die "cannot copy flash_tool"
  cp "$P"/app.squashfs /tmp/app.squashfs || die "cannot copy the image to RAM"
  [ "$(md5 /tmp/app.squashfs)" = "$(kv "$F" IMAGE_MD5)" ] || die "the image copy in RAM is damaged"

  next "backing up the whole flash to the card (read twice)"
  B=$(backup_dir "$CARD" indoor "$mac")
  backup_info "$B" "flash backup made by the installer card before the install"
  backup_flash "$B"
  stockmd5=$(awk '/mtd7-APP.bin/ { print $1 }' "$B"/MD5SUMS)
  slabel=$(kv "$F" STOCK_"$stockmd5")
  { [ -n "$stockmd5" ] && [ -n "$slabel" ]; } || die "APP is not a known stock image any more"
  log "stock APP: $slabel"
  log "backup complete: ${B#"$CARD"/}"
fi

next "writing the settings"
# An OpenLSC camera whose first boot has not migrated /etc/config/akam yet (Akam installs): migrate before writing,
# or the new directory would hide the old settings from the migration.
if [ "$confdir" = openlsc ] && [ ! -e "$A" ] && [ -d "$CFG"/akam ] && [ -x "${INST_ROOT:-}"/usr/sbin/openlsc_hostname.sh ]; then
  OPENLSC_ROOT=${CFG%/etc/config} "${INST_ROOT:-}"/usr/sbin/openlsc_hostname.sh migrate 2>/dev/null
  log "settings of the Akam install migrated"
fi
{ mkdir -p "$A" && chmod 700 "$A"; } || die "cannot create $A"
ssid=$(ans wifi_ssid); pass=$(ans wifi_pass)
case $ssid in *\"* | *\\*) die "the network name may not contain a double quote or backslash" ;; esac
case $pass in *\"* | *\\*) die "the Wi-Fi password may not contain a double quote or backslash" ;; esac
if [ -n "$pass" ]; then sec="    psk=\"$pass\"
    key_mgmt=WPA-PSK"; else sec="    key_mgmt=NONE"; fi
printf 'ctrl_interface=/var/run/wpa_supplicant\nupdate_config=1\nnetwork={\n    ssid="%s"\n%s\n    scan_ssid=1\n}\n' "$ssid" "$sec" |
  write_secret "$CFG"/wpa_supplicant.conf || die "cannot write wpa_supplicant.conf"
log "wifi: $ssid"
h=$(ans hostname)
if [ -n "$h" ]; then echo "$h" > "$A"/hostname.new && chmod 644 "$A"/hostname.new && mv "$A"/hostname.new "$A"/hostname; log "hostname: $h"; fi
mh=$(ans mqtt_host)
if [ -n "$mh" ]; then
  mp=$(ans mqtt_port); mu=$(ans mqtt_user)
  # base_topic and node_prefix pinned for a camera migrated from an Akam install stay (its Home Assistant entities)
  keep=; [ "$confdir" != openlsc ] || keep=$(grep -e '^base_topic=' -e '^node_prefix=' "$A"/mqtt 2>/dev/null)
  { echo "enabled=1"; echo "host=$mh"; echo "port=${mp:-1883}"; echo "user=$mu"; [ -z "$keep" ] || echo "$keep"; } | write_secret "$A"/mqtt || die "cannot write mqtt"
  printf '%s\n' "$(ans mqtt_pass)" | write_secret "$A"/mqtt_pass || die "cannot write mqtt_pass"
  [ -n "$(ans mqtt_pass)" ] || rm -f "$A"/mqtt_pass
  log "mqtt: $mu@$mh:${mp:-1883}"
fi
if [ -n "$(ans ntp1)$(ans ntp2)$(ans ntp3)" ]; then
  for k in ntp1 ntp2 ntp3; do v=$(ans $k); [ -z "$v" ] || echo "server=$v"; done | write_secret "$A"/ntp || die "cannot write ntp"
  log "ntp: $(awk -F= '{ printf "%s ", $2 }' "$A"/ntp)"
fi
ru=$(ans rtsp_user)
if [ -n "$ru" ]; then
  rp=$(ans rtsp_pass)
  ha1=$(printf '%s' "$ru:$REALM:$rp" | md5sum | awk '{ print $1 }')
  [ ${#ha1} -eq 32 ] || die "md5sum failed"
  echo "$ru:$REALM:$ha1" | write_secret "$A"/rtsp_auth || die "cannot write rtsp_auth"
  printf 'user=%s\npass=%s\n' "$ru" "$rp" | write_secret "$A"/credentials || die "cannot write credentials"
  log "rtsp login: $ru"
fi
me=$(ans md_enabled); pd=$(ans person_detect)
if [ -n "$me$pd" ]; then
  printf 'enabled=%s\nsensitivity=medium\npreroll=10\nperson=%s\n' "${me:-0}" "${pd:-0}" > "$A"/md.new && mv "$A"/md.new "$A"/md
  log "detection: motion ${me:-0}, person ${pd:-0}"
fi
sync

if [ "$mode" = stock ]; then
  next "writing the firmware (do not unplug)"
  kill9 anyka_ipc
  [ -c "$DEV"/mtd7 ] || mknod "$DEV"/mtd7 c 90 14 || die "cannot create $DEV/mtd7"
  want=$(kv "$F" IMAGE_MD5)
  ok=
  for try in 1 2; do
    /tmp/flash_tool /tmp/app.squashfs "$DEV"/mtd7 > /tmp/flash_tool.log 2>&1
    rc=$?
    got=$(flash_md5 7)
    log "flash_tool try $try: exit $rc, read back $got"
    [ $rc -eq 0 ] && [ "$got" = "$want" ] && { ok=1; break; }
  done
  if [ -z "$ok" ]; then
    log "the new firmware did not verify: writing the stock APP back"
    for try in 1 2; do
      /tmp/flash_tool "$B/mtd7-APP.bin" "$DEV"/mtd7 > /tmp/flash_tool.log 2>&1
      [ "$(flash_md5 7)" = "$stockmd5" ] && die "stock APP restored and verified; the camera is unchanged apart from its settings"
    done
    die "APP is neither image. Make a restore card on the computer (installer/make-card.sh restore, from ${B#"$CARD"/} on this card) and power the camera on with it. If that does not bring the original firmware back: UART (docs/manual/flash-and-restore.md)"
  fi
  log "firmware verified ($want)"
fi

next "disarming the card"
# AKAM_MAINTENANCE: the flag name an Akam image honours (for Akam installs)
for f in _ht_ap_mode.conf hostapd OPENLSC_MAINTENANCE AKAM_MAINTENANCE; do [ ! -e "$CARD"/$f ] || mv "$CARD"/$f "$CARD"/$f.done; done
sync
next "restarting"
log "done; the camera restarts and joins $ssid"
( sleep 4; sync; umount "$CARD" 2>/dev/null; reboot -f ) </dev/null >/dev/null 2>&1 &
exit 0
