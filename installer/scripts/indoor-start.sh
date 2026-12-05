#!/bin/sh
# indoor-start.sh: runs in the background after the card's hostapd hook (indoor camera). Mounts the card, gathers the
# facts setupd shows, brings up the setup access point and starts setupd. The install itself is install-indoor.sh.
I=/tmp/inst; DIR=$I
CARD=${INST_CARD:-/tmp/sd}
# shellcheck source=installer/scripts/lib.sh
. $I/scripts/lib.sh

# Stock service.sh lazily unmounts /mnt right after the hook; keep our own mount of the card.
mkdir -p "$CARD"
i=0
while ! awk -v m="$CARD" '$2 == m { f = 1 } END { exit !f }' /proc/mounts; do
  mount -t vfat /dev/mmcblk0p1 "$CARD" 2>/dev/null || mount -t vfat /dev/mmcblk0 "$CARD" 2>/dev/null
  i=$((i+1)); [ $i -lt 30 ] || break; sleep 1
done
mkdir -p "$CARD"/installer/log
CARDLOG=$CARD/installer/log/indoor.log
log "indoor installer start (card mounted after $i tries)"
P=$CARD/installer/payload/indoor
F=$P/facts

# --- facts ---
mac=$(cat /sys/class/net/wlan0/address 2>/dev/null)
app=$(part APP 00500000)
{
  echo "model=indoor"
  echo "mac=$mac"
} > $DIR/info
if [ "$app" != 7 ]; then
  echo "mode=blocked" >> $DIR/info
  echo "problem=Unexpected partition table: APP is not mtd7 of 5 MiB. Nothing will be written." >> $DIR/info
  log "APP partition not found as mtd7 of 0x500000"
else
  cur=$(flash_md5 7)
  slabel=$(kv "$F" STOCK_"$cur")
  if [ -n "$slabel" ]; then
    mode=stock; fw="stock ($slabel)"
  elif [ "$cur" = "$(kv "$F" IMAGE_MD5)" ] || [ -x "${INST_ROOT:-}"/usr/sbin/openlsc_net.sh ] || [ -x "${INST_ROOT:-}"/usr/sbin/akam_net.sh ]; then
    mode=ours; fw="OpenLSC"     # akam_net.sh: an Akam image (for Akam installs), settings only as for ours
  else
    mode=blocked; fw="unknown ($cur)"
    echo "problem=This firmware is neither the known stock image nor ours, so it will not be replaced. You can copy the whole flash to this card for study." >> $DIR/info
  fi
  log "APP md5 $cur: $mode"
  echo "mode=$mode" >> $DIR/info
  echo "firmware=$fw" >> $DIR/info
fi
# Stock: everything the image on the card supports. Ours (settings only): what the running firmware can read.
feat=$(kv "$F" features)
if [ "${mode:-}" = ours ]; then feat=$(indoor_features "${INST_ROOT:-}" "$feat"); log "running firmware supports: $feat"; fi
echo "features=$feat" >> $DIR/info
# Where the running firmware reads its settings: an Akam image (only the akam_ helpers, for Akam installs) reads
# /etc/config/akam; OpenLSC, and the image a stock camera gets, /etc/config/openlsc.
confdir=openlsc
if [ "${mode:-}" = ours ] && [ ! -e "${INST_ROOT:-}"/usr/sbin/openlsc_net.sh ] && [ -e "${INST_ROOT:-}"/usr/sbin/akam_net.sh ]; then confdir=akam; fi
echo "confdir=$confdir" >> $DIR/info
h=$(cat "${INST_CFG:-/etc/config}"/$confdir/hostname 2>/dev/null) || h=$(cat "${INST_CFG:-/etc/config}"/akam/hostname 2>/dev/null)
[ -z "$h" ] || echo "hostname=$h" >> $DIR/info

# --- access point ---
SSID=$(kv $I/ap.conf SSID); PASS=$(kv $I/ap.conf PASS)
# OpenLSC starts its own station mode from wpa_supplicant.conf and supervises it: stop that first.
if [ "$mode" = ours ]; then kill9 openlsc_net.sh; kill9 akam_net.sh; killall wpa_supplicant udhcpc 2>/dev/null; sleep 1; fi   # akam_net.sh: Akam images
# Our DHCP range (the stock udhcpd.conf in CONFIG is not ours to trust).
killall udhcpd 2>/dev/null
cat > $I/udhcpd.conf <<EOF
start 172.14.10.100
end 172.14.10.150
interface wlan0
lease_file /tmp/inst-udhcpd.leases
option subnet 255.255.255.0
option router 172.14.10.1
option lease 3600
EOF
: > /tmp/inst-udhcpd.leases
ifconfig wlan0 172.14.10.1 netmask 255.255.255.0 up
if [ -x $I/bin/hostapd ]; then
  # -dd without -K: no key material in the output. Not -B, so the output reaches the log.
  $I/bin/hostapd -dd -t $I/hostapd.conf > /tmp/inst-hostapd.log 2>&1 &
  sleep 3
  if [ -n "$(pids hostapd)" ]; then log "AP $SSID up (hostapd)"; else log "hostapd failed: $(tail -n 3 /tmp/inst-hostapd.log | tr '\n' ' ')"; fi
else
  # No hostapd binary on the card: try the stock wpa_supplicant in AP mode (mode=2).
  umask 077
  cat > $I/wpa-ap.conf <<EOF
ctrl_interface=/tmp/inst-wpa
ap_scan=1
network={
    ssid="$SSID"
    mode=2
    frequency=2437
    key_mgmt=WPA-PSK
    proto=RSN
    pairwise=CCMP
    group=CCMP
    psk="$PASS"
}
EOF
  # -dd without -K: debug output never contains key material. Not -B, so the output reaches the log.
  wpa_supplicant -dd -t -i wlan0 -D nl80211 -c $I/wpa-ap.conf > /tmp/inst-wpa.log 2>&1 &
  sleep 3
  if [ -n "$(pids wpa_supplicant)" ]; then log "wpa_supplicant (mode=2) running"; else log "wpa_supplicant AP failed"; fi
fi
udhcpd $I/udhcpd.conf && log "udhcpd on wlan0 172.14.10.100-150"

cp $I/scripts/install-indoor.sh $I/install.sh
cp $I/scripts/backup-only.sh $I/backup.sh
export INST_CARD="$CARD"
$I/bin/setupd -d $DIR -p 80 >> /tmp/inst-setupd.log 2>&1 &
log "setupd started: http://172.14.10.1/"

# --- diagnostics (read-only): snapshots of the Wi-Fi state on the card, for bring-up on new models ---
( D=$CARD/installer/log/diag; mkdir -p "$D"
  for f in /usr/sbin/service.sh /usr/sbin/wifi_driver.sh /usr/sbin/*wifi* /usr/sbin/*net* /etc/init.d/rcS /etc/init.d/rc.local; do
    [ -f "$f" ] && cp "$f" "$D"/ 2>/dev/null; done
  ls -la /usr/bin /usr/sbin /usr/modules /lib/modules > "$D"/ls.txt 2>&1
  w=$(which wpa_supplicant); [ -z "$w" ] || cp "$w" "$D"/wpa_supplicant.bin 2>/dev/null
  cp /usr/modules/atbm6x3x_wifi_usb.ko "$D"/ 2>/dev/null
  cat /proc/mtd /proc/version /proc/cpuinfo > "$D"/sys.txt 2>&1
  for t in 20 60 120; do
    sleep $((t - ${last:-0})); last=$t
    { echo "=== t=$t"; ps; echo; ifconfig -a; echo; iwconfig 2>&1; echo; cat /proc/net/wireless; echo;
      wpa_cli -p /tmp/inst-wpa -i wlan0 status 2>&1; echo; tail -c 20000 /tmp/inst-wpa.log 2>/dev/null; echo; tail -c 30000 /tmp/inst-hostapd.log 2>/dev/null; echo;
      dmesg | grep -v -e gpio_led -e nalu -e drop_caches | tail -120; } > "$D"/t$t.txt 2>&1
    sync
  done ) </dev/null >/dev/null 2>&1 &
