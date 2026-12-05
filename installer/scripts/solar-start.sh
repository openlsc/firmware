#!/bin/sh
# solar-start.sh: runs in the background after the card's test_shell/go (solar camera, stock firmware), or from
# the image's own setup hook (INST_MODE=ours; planned, not in the image yet). Takes the heartbeat over from stock, gathers the facts setupd
# shows, opens the setup access point on the AIC8800 and starts setupd. The install itself is install-solar.sh.
I=/tmp/inst; DIR=$I
CARD=${INST_CARD:-/tmp/sdcard}
# shellcheck source=installer/scripts/lib.sh
. $I/scripts/lib.sh
mkdir -p "$CARD"/installer/log
CARDLOG=$CARD/installer/log/solar.log
log "solar installer start"
P=$CARD/installer/payload/solar
F=$P/facts
OSL=$I/bin/osl

# --- heartbeat, stock stopped (as go.flash-app2: the AIC resets the board ~5 s after the last 0xb0) ---
if [ "${INST_MODE:-}" != ours ]; then
  [ "$(md5 $I/bin/hbfeed)" = "$(kv "$F" HBFEED_MD5)" ] || { log "hbfeed on the card is damaged: stopping"; exit 1; }
  $I/bin/hbfeed 778 1000 /tmp/hbfeed.log 60 > /dev/null 2>&1 &
  kill9 app_watchdog; kill9 app_boot; kill9 app_media; kill9 app_fast
  i=0; while [ $i -lt 100 ] && [ -n "$(pids app_media)$(pids app_fast)$(pids app_boot)$(pids app_watchdog)" ]; do usleep 50000; i=$((i+1)); done
  [ -n "$(pids hbfeed)" ] || { log "hbfeed not running: stopping"; exit 1; }
  log "stock stopped after $i x 50 ms, heartbeat on"
fi

# --- facts ---
mac=$(cat /sys/class/net/iot0/address 2>/dev/null)
{ echo "model=solar"; echo "mac=$mac"; } > $DIR/info
mtd=$(part APP2 0042c000)
if [ -z "$mtd" ]; then
  mode=blocked
  echo "problem=Unexpected partition table: no APP2 of 0x42c000 bytes. Nothing will be written." >> $DIR/info
else
  cur=$(flash_md5 "$mtd")
  if [ "${INST_MODE:-}" = ours ] || [ "$cur" = "$(kv "$F" IMAGE_MD5)" ]; then mode=ours; fw="ours"
  elif [ "$cur" = "$(kv "$F" STOCK_MD5)" ]; then mode=stock; fw="stock"
  else
    mode=blocked; fw="unknown ($cur)"
    echo "problem=This firmware is neither the known stock image nor ours, so it will not be replaced. You can copy the whole flash to this card for study." >> $DIR/info
  fi
  log "APP2 (mtd$mtd) md5 $cur: $mode"
  echo "firmware=$fw" >> $DIR/info
fi
echo "mode=$mode" >> $DIR/info
feat=$(kv "$F" features)
# Settings only: what the running image's main.sh imports from the card.
if [ "$mode" = ours ]; then feat=$(solar_features "${INST_ROOT:-}/bin/main.sh" "$feat"); log "running firmware supports: $feat"; fi
echo "features=$feat" >> $DIR/info
# The card directory main.sh imports from: an Akam image reads akam/ (for Akam installs); OpenLSC, and the image a
# stock camera gets, openlsc/.
carddir=openlsc
# shellcheck disable=SC2016 # the literal text $S/... as it appears in main.sh
if [ "$mode" = ours ] && ! has_str "${INST_ROOT:-}/bin/main.sh" '$S/openlsc' && has_str "${INST_ROOT:-}/bin/main.sh" '$S/akam'; then carddir=akam; fi
echo "carddir=$carddir" >> $DIR/info
# Battery: GET_DATA 0x22, data bytes 7-8 = percent x 100 (docs/av100/oslink.md). The frame header is 5 bytes.
raw=$(OSL_WAIT=2 $OSL 779 22 2>/dev/null | awk '/cmd 0x22/ { print; exit }')
bat=$(echo "$raw" | awk '{ for (i = 1; i <= NF; i++) if ($i ~ /^rx$/) s = i + 2;
  if (!s) exit; lo = $(s + 5 + 7); hi = $(s + 5 + 8); if (lo == "" || hi == "") exit;
  printf "%d", (index("0123456789abcdef", substr(hi,1,1)) - 1) * 4096 + (index("0123456789abcdef", substr(hi,2,1)) - 1) * 256 +
                (index("0123456789abcdef", substr(lo,1,1)) - 1) * 16 + (index("0123456789abcdef", substr(lo,2,1)) - 1) }')
[ -z "$bat" ] || { bat=$((bat / 100)); echo "battery=$bat" >> $DIR/info; log "battery $bat %"; }
# AIC identity: GET_INFO 0x20, logged raw until its version field is decoded (spike).
log "AIC GET_INFO: $(OSL_WAIT=2 $OSL 779 20 2>/dev/null | awk '/cmd 0x20/ { print; exit }')"

# --- access point (OSLINK 0x66 WIFI_AP_START: ssid[64] + pass[64], layout as 0x60 connect; unverified) ---
SSID=$(kv $I/ap.conf SSID); PASS=$(kv $I/ap.conf PASS); PORT=$(kv $I/ap.conf PORT)
hex=$(awk -v s="$SSID" -v p="$PASS" 'BEGIN {
  for (i = 32; i < 127; i++) code[sprintf("%c", i)] = sprintf("%02x", i)
  out = ""
  for (f = 0; f < 2; f++) { t = f ? p : s; for (i = 1; i <= 64; i++) out = out " " (i <= length(t) ? code[substr(t, i, 1)] : "00") }
  print out }')
# shellcheck disable=SC2086 # $hex is the frame, one argument per byte
log "AP start: $(OSL_WAIT=3 $OSL 779 66 $hex 2>/dev/null | awk '/ACK/ { print; exit }')"
ifconfig iot0 192.168.66.1 netmask 255.255.255.0 up
cp $I/scripts/install-solar.sh $I/install.sh
cp $I/scripts/backup-only.sh $I/backup.sh
export INST_CARD="$CARD"
$I/bin/setupd -d $DIR -p "${PORT:-80}" -D iot0,192.168.66.1,192.168.66.100,20 >> /tmp/inst-setupd.log 2>&1 &
log "setupd started: http://192.168.66.1:${PORT:-80}/ (AP $SSID)"
