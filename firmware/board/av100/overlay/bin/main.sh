#!/bin/sh
# openlsc AV100 init for LSC 3225730 (replaces stock /bin/main.sh; started by /etc/init.d/rc.local).
# Before this runs, the kernel's fast loader has already loaded the APP2 modules (aic8800_netdrv included),
# mounted AK_CONFIG at /etc/jffs2 and started /mnt/app_fast. This script follows the order proven on the bench from
# the SD card runner: heartbeat first, stop app_fast, wait until the encoder channel is gone, then ak_rtsp takes
# over the heartbeat. Never prints or logs credentials.
PATH=/bin:/sbin:/usr/bin:/usr/sbin; export PATH
# The image's busybox has sync and printf built in but no links for them (and no touch): call them through busybox.
sync() { /bin/busybox sync; }
printf() { /bin/busybox printf "$@"; }
A=/etc/config/openlsc          # persistent settings: the CONFIG partition (mtdblock8, JFFS2)
S=/tmp/sdcard               # mounted by mdev (fsck_mount_mmc_1.sh) once ak_mmc is loaded
P=$S/openlsc                   # provisioning and rescue directory on the card (akam/ on a card made for Akam installs:
                            # chosen in step 6 once the card is mounted)
L=/var/log/openlsc.log
NL_PID=778                  # netlink port the OSLINK peer expects (hbfeed and ak_rtsp share it)
HOLD_S=${OPENLSC_HOLD_S:-180}  # heartbeat-only window before a fallback deep sleep (tests shorten it)
HOLD_MAX_S=1800             # /tmp/openlsc.hold (touched by a rescue script) extends the window up to this
REH=${OPENLSC_REHEARSAL:-0}    # 1: rehearsal on a stock boot (go.rehearsal). CONFIG is left alone (stock app_boot has
                            #    it mounted; a second mount would fail and the fallback would erase it) and card
                            #    files are not renamed, because the rehearsal's tmpfs settings vanish at each boot.
up() { read -r u _ < /proc/uptime; echo "$u"; }
log() { t=$(up); echo "[openlsc $t] $*" > /dev/console; echo "[$t] $*" >> $L; }
pids() { for d in /proc/[0-9]*; do c=; read -r c < "$d"/comm 2>/dev/null; [ "$c" = "$1" ] && echo "${d#/proc/}"; done; }
kill9() { for p in $(pids "$1"); do kill -9 "$p"; done; }

# Heartbeat-only fallback (safe mode, or ak_rtsp gone): keep the board up for a rescue window, then ask the AIC for
# a deep sleep with the same 0x18 frame ak_rtsp sends (300 s, the tag 61 6b 61 6d = "akam", zero padded to 66 bytes:
# the bytes proven on the AIC since the Akam builds, kept as they are for compatibility). If the board is
# still awake 20 s later, the heartbeat stays off and the AIC resets it. Either way there is a next boot, so the
# short-boot counter and the every-5th-boot retry keep working and the battery is not drained by a stuck host.
fallback_sleep() {
  i=0
  while [ $i -lt $HOLD_MAX_S ]; do
    [ $i -ge "$HOLD_S" ] && [ ! -f /tmp/openlsc.hold ] && break
    sleep 1; i=$((i+1))
  done
  [ -f /tmp/openlsc.reboot ] && return 0                # a reboot is already under way
  sync
  log "$1: deep sleep after $i s of heartbeat only"
  kill9 hbfeed; j=0; while [ -n "$(pids hbfeed)" ] && [ $j -lt 50 ]; do usleep 20000; j=$((j+1)); done
  z=; j=0; while [ $j -lt 60 ]; do z="$z 00"; j=$((j+1)); done
  # shellcheck disable=SC2086 # $z is the padding, one argument per byte
  OSL_WAIT=2 /usr/bin/osl $NL_PID 18 2c 01 61 6b 61 6d $z > /tmp/osl.log 2>&1
  sleep 20
  log "$1: still awake 20 s after the sleep request; heartbeat off, the AIC resets the board"
}

# 1. Heartbeat. The AIC resets the board about 5 s after the last OSLINK 0xb0 tick.
/usr/bin/hbfeed $NL_PID 1000 /tmp/hbfeed.log 60 > /dev/null 2>&1 &
syslogd -D -n -O /var/log/messages -s 10 &
klogd -n &
ifconfig lo 127.0.0.1
log "start"

# 2. Persistent settings on CONFIG. A blank (all 0xFF) partition mounts as an empty JFFS2. If it does not mount,
#    erase it once (the mtdblock driver erases and rewrites whole blocks) and try again; fall back to RAM.
mkdir -p $A
if [ "$REH" = 1 ]; then
  log "rehearsal: CONFIG untouched, settings in whatever the payload mounted at $A"
elif mount -t jffs2 /dev/mtdblock8 $A; then
  log "CONFIG mounted"
else
  log "CONFIG mount failed: erasing mtdblock8"
  cat /usr/share/openlsc/erased-128k > /dev/mtdblock8 && sync
  if mount -t jffs2 /dev/mtdblock8 $A; then log "CONFIG mounted after erase"; else log "CONFIG unavailable: settings in RAM"; fi
fi
[ "$REH" = 1 ] || rm -f $A/tuya_user.db $A/tuya_user.db_bak $A/tuya_enckey.db   # stock's Tuya data (backed up)
# For Akam installs: the same CONFIG partition was mounted at /etc/config/akam and keeps its files; only the mount
# point is new. The first OpenLSC boot (no $A/.openlsc yet) finds an mqtt file only when an Akam image wrote it: pin
# its Home Assistant node prefix (akam_<mac>), so the entities stay. Its base topic is already in the file (the
# Akam import of mqtt.env always wrote base_topic, as step 6 does).
if [ "$REH" != 1 ] && [ ! -f $A/.openlsc ]; then
  if [ -f $A/mqtt ]; then
    if ! awk '/^node_prefix=/{f=1} END{exit !f}' $A/mqtt; then           # (the image has no grep)
      { awk '{ print }' $A/mqtt; echo node_prefix=akam; } > $A/mqtt.new && chmod 600 $A/mqtt.new &&
        mv $A/mqtt.new $A/mqtt && log "Akam settings: MQTT node prefix akam kept"
    fi
  fi
  : > $A/.openlsc; sync
fi
imported() { [ "$REH" = 1 ] || mv "$1" "$1.imported"; }
IC=/etc/openlsc/relay          # renewed relay certificates shipped in the image (step 6c)
image_certs() { [ -s $IC/cert.pem ] && [ -s $IC/ca.pem ] && cat $IC/cert.pem $IC/ca.pem | md5sum | awk '{print $1}'; }
umask 077

# 3. Crash-loop guard. BAD counts consecutive boots that neither lasted 60 s nor reached a sleep request.
#    4 in a row: safe mode (rescue hook and a heartbeat-only window, then deep sleep; no ak_rtsp), retrying
#    ak_rtsp every 5th boot.
BAD=$A/.short_boots
prev=0; [ -f $BAD ] && read -r prev < $BAD
case "$prev" in ''|*[!0-9]*) prev=0;; esac
echo $((prev+1)) > $BAD.new && mv $BAD.new $BAD; sync
SAFE=0
if [ "$prev" -ge 4 ] && [ $((prev % 5)) -ne 0 ]; then SAFE=1; log "safe mode: $prev short boots in a row"; fi

# 4. Drivers that stock app_media and main.sh loaded (motor, SD card).
insmod /usr/modules/ak_motor.ko
insmod /usr/modules/ak_mmc.ko
insmod /usr/modules/exfat.ko

# 5. Stop app_fast (the kernel started it). SIGKILL is not instant and the encoder channel outlives the
#    process for a moment; ak_rtsp would fail with EBUSY.
kill9 app_fast
i=0; while [ $i -lt 100 ] && [ -n "$(pids app_fast)" ]; do usleep 50000; i=$((i+1)); done
i=0; while [ $i -lt 100 ] && [ -n "$(awk 'NR==4' /proc/venc/stat 2>/dev/null)" ]; do usleep 50000; i=$((i+1)); done
log "app_fast gone, venc channel gone after $i x 50 ms"

# 6. Card: wait up to 5 s for mdev to mount it, then provision and run the rescue hook.
i=0; while [ $i -lt 25 ] && ! awk '$2=="/tmp/sdcard"{f=1} END{exit !f}' /proc/mounts; do usleep 200000; i=$((i+1)); done
# A card prepared for Akam installs has akam/ instead of openlsc/: use it while there is no openlsc/ (ak_rtsp's rec.c
# picks the card directory with the same rule).
[ -d $P ] || [ ! -d $S/akam ] || { P=$S/akam; log "card: akam/ directory (made for Akam installs)"; }
if [ -d $P ]; then
  # Provisioning: each file is imported once into CONFIG and renamed to *.imported on the card.
  if [ -f $P/wifi.env ]; then
    # Parsed, never sourced: a sourced card file would run as root and bypass the rescue guard.
    if awk 'function v(s,  c) { c = substr(s, 1, 1); if (length(s) > 1 && (c == "\"" || c == sprintf("%c", 39)) && substr(s, length(s)) == c) s = substr(s, 2, length(s) - 2); return s }
      /^SSID=/{s=v(substr($0,6))} /^PASS=/{p=v(substr($0,6))}
      END{ if (s=="") exit 1; printf "ssid=%s\npass=%s\n", s, p }' $P/wifi.env > $A/wifi.new &&
      mv $A/wifi.new $A/wifi && imported $P/wifi.env; then log "imported wifi"
    else rm -f $A/wifi.new; log "wifi.env needs SSID=: not imported"; fi
  fi
  if [ -f $P/mqtt.env ]; then
    if awk -F= '/^MQTT_HOST=/{h=substr($0,11)} /^MQTT_PORT=/{p=substr($0,11)} /^MQTT_USER=/{u=substr($0,11)}
      END{ if (h=="" || u=="") exit 1; if (p=="") p=1883;
           printf "enabled=1\nhost=%s\nport=%s\nuser=%s\nbase_topic=%s\ninterval=30\n", h, p, u, u }' $P/mqtt.env > $A/mqtt.new &&
      { [ ! -f $A/mqtt ] || awk '/^node_prefix=/' $A/mqtt; } >> $A/mqtt.new &&      # a pinned prefix (Akam installs) stays
      awk '/^MQTT_PASS=/{printf "%s", substr($0, 11)}' $P/mqtt.env > $A/mqtt_pass.new &&
      mv $A/mqtt_pass.new $A/mqtt_pass && mv $A/mqtt.new $A/mqtt && imported $P/mqtt.env; then log "imported mqtt"
    else rm -f $A/mqtt.new $A/mqtt_pass.new; log "mqtt.env needs MQTT_HOST and MQTT_USER: not imported"; fi
  fi
  if [ -f $P/power.conf ]; then cp $P/power.conf $A/power.new && mv $A/power.new $A/power && imported $P/power.conf && log "imported power"; fi
  # NTP servers for ak_rtsp ("server=NAME" lines, at most 3). Without the file ak_rtsp keeps time from the AIC only.
  if [ -f $P/ntp.conf ]; then
    if awk '/^server=[A-Za-z0-9.:-]+$/{print; n++} END{exit !n}' $P/ntp.conf > $A/ntp.new && chmod 644 $A/ntp.new &&
      mv $A/ntp.new $A/ntp && imported $P/ntp.conf; then log "imported ntp"
    else rm -f $A/ntp.new; log "ntp.conf needs server=NAME lines: not imported"; fi
  fi
  # Camera relay identity (step 6c may later replace its two certificates): openlsc/relay/{ca.pem,cert.pem,key.pem},
  # address (HOST:PORT of the owner's relay; there is no built-in relay), optionally server-name (the name in the
  # relay's certificate, default the HOST of the address) and time-key (the SHA-256 of the relay's public key, for a
  # boot with an unset clock). The private key never enters the image.
  if [ -d $P/relay ]; then
    if [ -s $P/relay/ca.pem ] && [ -s $P/relay/cert.pem ] && [ -s $P/relay/key.pem ]; then
      rm -rf $A/relay.new; mkdir $A/relay.new &&
      for f in ca.pem cert.pem key.pem address server-name time-key; do
        [ ! -f $P/relay/$f ] || cp $P/relay/$f $A/relay.new/$f || { rm -rf $A/relay.new; break; }
      done
      if [ -d $A/relay.new ]; then
        chmod 600 $A/relay.new/*; rm -rf $A/relay; mv $A/relay.new $A/relay && imported $P/relay && log "imported relay"
        m=$(image_certs); [ -z "$m" ] || echo "$m" > $A/relay/image-certs      # the card wins over this image's certificates
      else
        log "relay: copy failed, not imported"
      fi
    else
      log "openlsc/relay needs ca.pem, cert.pem and key.pem: not imported"
    fi
  fi
  if [ -f $P/aic-mqtt.conf ]; then cp $P/aic-mqtt.conf $A/aic_mqtt.new && chmod 600 $A/aic_mqtt.new && mv $A/aic_mqtt.new $A/aic_mqtt && imported $P/aic-mqtt.conf && log "imported aic_mqtt"; fi
  sync
fi
[ -f $A/power ] || printf 'autosleep=1\nawake_s=600\nevent_s=60\n' > $A/power
# 6b. ak_rtsp's audio-out crash guard (audio_out.trying) used to survive every planned power cut once settings
#     moved to flash, and a guard that exists is never cleared, so audio out stayed off for good (2026-12-03).
#     A new image gets one fresh try: clear the guard when /etc/openlsc/image (ak_rtsp's hash) changes.
if [ -f /etc/openlsc/image ] && [ "$(cat /etc/openlsc/image)" != "$(cat $A/image.seen 2>/dev/null)" ]; then
  rm -f $A/audio_out.trying; cp /etc/openlsc/image $A/image.seen.new && mv $A/image.seen.new $A/image.seen
  log "new image: audio-out crash guard reset"; sync
fi
# 6c. Renewed relay certificates. The camera's certificate and the CA certificate are public and expire; the key is
#     secret and does not. So a renewal for the same key ships in the image (compose.py --relay-certs) and is copied
#     over the two files in CONFIG once per distinct pair: a later card import is not overwritten by the same image.
#     Old and new CA certificates accept the same relay (same CA name and key), so a power cut between the two
#     renames does no harm.
m=$(image_certs)
if [ -n "$m" ] && [ -s $A/relay/key.pem ] && [ "$m" != "$(cat $A/relay/image-certs 2>/dev/null)" ]; then
  if cp $IC/cert.pem $A/relay/cert.pem.new && cp $IC/ca.pem $A/relay/ca.pem.new &&
    mv $A/relay/cert.pem.new $A/relay/cert.pem && mv $A/relay/ca.pem.new $A/relay/ca.pem &&
    echo "$m" > $A/relay/image-certs; then log "relay certificates replaced by the image's"
  else rm -f $A/relay/cert.pem.new $A/relay/ca.pem.new; log "relay certificates: update from the image failed"; fi
  sync
fi
umask 022

# 7. Guarded SD rescue: runs $P/rescue.sh only when its MD5 is listed in the image's allowlist or in
#    $A/rescue.md5. Not cryptographic: it keeps stray or leftover card files from running as root at boot.
rescue() {
  [ -f $P/rescue.sh ] || return 0
  sum=$(md5sum $P/rescue.sh | awk '{print $1}')
  if cat /etc/openlsc/rescue.md5 $A/rescue.md5 2>/dev/null | awk -v s="$sum" '$1==s{f=1} END{exit !f}'; then
    log "rescue: running $sum"
    cp $P/rescue.sh /tmp/rescue.sh && chmod 700 /tmp/rescue.sh && (/tmp/rescue.sh > /tmp/rescue.log 2>&1 &)
  else
    log "rescue: $sum not allowed, ignored"
  fi
}
if [ $SAFE = 1 ]; then rescue; log "safe mode: heartbeat only"; fallback_sleep "safe mode" & exit 0; fi

# 7b. iot0 MAC. aic8800_netdrv registers iot0 with its built-in default 88:00:33:77:69:FF (virt_net_init, at module
#     load) and has no ndo_set_mac_address. The board MAC reaches iot0 only through the AIC's reply to OSLINK
#     GET_MAC (0x25, no data): mo_netdrv_netlink_send_user_msg parses the "XX:XX:XX:XX:XX:XX" text in that reply
#     into iot0's dev_addr while forwarding it to userspace. Stock app_boot asks in its network init (sub_57280);
#     without it the AIC drops every host frame (first flash, 2026-12-02). Ask from the spare netlink port and
#     check; never take iot0 down (rwnx_open does not restart the TX queues that rwnx_close stops).
NET_PID=779
hwaddr() { ifconfig iot0 2>/dev/null | awk '/HWaddr/{print toupper($NF)}'; }
( n=0; while [ $n -lt 3 ]; do
    n=$((n+1))
    OSL_WAIT=1 /usr/bin/osl $NET_PID 25 > /tmp/osl25.log 2>&1
    mac=$(hwaddr)
    case "$mac" in ""|88:00:33:77:69:FF) sleep 1;; *) break;; esac
  done
  case "$mac" in ""|88:00:33:77:69:FF) what="still default";; *) what="ok";; esac
  log "iot0 MAC ${mac:-none} after GET_MAC x$n ($what): $(awk 'NR<=3{printf "%s | ", $0}' /tmp/osl25.log)"
  : > /tmp/openlsc.getmac ) &        # 8b waits for this: both use netlink port $NET_PID (rehearsal 6, boot 2)

# 8. ak_rtsp takes over the heartbeat on the same netlink port within a fraction of a second.
# The ISP tuning file is /mnt/216-15fps-mo.conf on 6.10.33 and /mnt/216-15fps-mo_0702.conf on 6.10.42: exactly one.
# A shell loop counts them: the camera's BusyBox has no wc or grep.
n=0; conf=
for f in /mnt/216-15fps-mo*.conf; do [ -f "$f" ] || continue; n=$((n+1)); conf=$f; done
if [ "$n" -ne 1 ]; then
  log "error: expected exactly one /mnt/216-15fps-mo*.conf, found $n: ak_rtsp not started"
  fallback_sleep "tuning file" & exit 1       # as in safe mode: the heartbeat stops after the rescue window
fi
cp "$conf" /tmp/sensor_isp.conf
kill9 hbfeed; i=0; while [ -n "$(pids hbfeed)" ] && [ $i -lt 50 ]; do usleep 20000; i=$((i+1)); done
( /usr/bin/ak_rtsp > /tmp/ak.log 2>&1; rc=$?
  kill9 camera-relay
  [ -f /tmp/openlsc.reboot ] && exit 0                 # /sbin/reboot stopped it on purpose
  log "ak_rtsp exit $rc: heartbeat back to hbfeed"
  [ -n "$(pids hbfeed)" ] || /usr/bin/hbfeed $NL_PID 1000 /tmp/hbfeed.log 60 > /dev/null 2>&1 &
  fallback_sleep "after ak_rtsp exit" ) &
log "ak_rtsp launched"
rescue

# 8b. Network handover. Stock app_boot answers the AIC's network event with OSLINK 0x62 01 (WIFI_IF); ak_rtsp does
#     not. On the first flashed boots (2026-12-02) the host had no IP traffic at all (MQTT by name and by address,
#     and every other outgoing connection, failed) while the AIC's own MQTT session worked; every earlier test had stock app_boot run
#     first. Send it once ak_rtsp reports the network, from a second netlink port, and record the network state
#     before and after on bench cards (openlsc/logs/net.log). Nothing here prints credentials.
netdiag() {
  [ -d $P/logs ] || return 0
  { echo "== $1 at $(up)"; ifconfig iot0; route -n; cat /etc/resolv.conf; cat /proc/net/arp
    awk '/^(Ip|Icmp|Tcp|Udp):/' /proc/net/snmp; awk '/^\[mqtt\]|^\[power\] (iot0|network|standby)/' /tmp/ak.log
  } >> $P/logs/net.log 2>&1
  sync
}
( i=0; while [ $i -lt 300 ]; do
    case "$(cat /tmp/ak.log 2>/dev/null)" in *"[power] network up"*) break;; esac
    usleep 200000; i=$((i+1))
  done
  [ $i -lt 300 ] || { log "no network from ak_rtsp within 60 s: 0x62 not sent"; exit 0; }
  netdiag "network up"
  i=0; while [ ! -f /tmp/openlsc.getmac ] && [ $i -lt 60 ]; do usleep 100000; i=$((i+1)); done
  OSL_WAIT=1 /usr/bin/osl $NET_PID 62 01 > /tmp/osl62.log 2>&1
  log "0x62 01 sent (rc $?): $(awk 'NR<=4{printf "%s | ", $0}' /tmp/osl62.log)"
  sleep 10; netdiag "10 s after 0x62"
  sleep 20; netdiag "30 s after 0x62" ) &

# 8c. Camera relay (optional): the way out to the owner's server through a relay the owner runs (firmware/relay;
#     the header of relay.c documents the protocol). The client dials the relay, which hands the status port (8091), RTSP (8554) and the
#     clip server (8092) to the owner's consumer. There is no built-in relay: the client starts only with the
#     identity (ca.pem, cert.pem, key.pem) and a HOST:PORT in relay/address; optional relay/server-name is the name
#     in the relay's certificate. Started once ak_rtsp reports the network (or after 60 s anyway: it retries by
#     itself) and restarted while ak_rtsp runs. With an unset clock it takes the time from the relay, authenticated
#     by time-key, for its certificate checks only.
RL=$A/relay
word() { w=; [ -s "$1" ] && read -r w _ < "$1"; echo "$w"; }     # first word of a file's first line
raddr=$(word $RL/address)
case "$raddr" in -*|:*|*:|*[!A-Za-z0-9.:-]*) raddr=;; *:*) ;; *) raddr=;; esac
if ! { [ -s $RL/ca.pem ] && [ -s $RL/cert.pem ] && [ -s $RL/key.pem ]; }; then
  log "camera relay: no identity in $RL (openlsc/relay/ on the card): not started"
elif [ -z "$raddr" ]; then
  log "camera relay: no relay address (HOST:PORT) in $RL/address: not started"
else
  ( i=0; while [ $i -lt 300 ]; do
      case "$(cat /tmp/ak.log 2>/dev/null)" in *"[power] network up"*) break;; esac
      usleep 200000; i=$((i+1))
    done
    sn=$(word $RL/server-name); case "$sn" in -*|*[!A-Za-z0-9.-]*) sn=;; esac
    tk=$(word $RL/time-key); case "$tk" in *[!0-9a-fA-F]*) tk=;; esac
    set -- camera -address "$raddr"
    [ -z "$sn" ] || set -- "$@" -server-name "$sn"
    [ -z "$tk" ] || set -- "$@" -time-key-sha256 "$tk"
    log "camera relay: starting (relay $raddr)"
    while [ -n "$(pids ak_rtsp)" ]; do
      /usr/bin/camera-relay "$@" -ca $RL/ca.pem -cert $RL/cert.pem -key $RL/key.pem >> /tmp/relay.log 2>&1
      sleep 5
    done ) &
fi

# 9. The short-boot count goes back to 0 when this boot is a wake from sleep, requests a sleep, or keeps
#    ak_rtsp running for 60 s. The sleep line alone is late: standby cuts the power about 3 s after it.
( i=0; while [ $i -lt 300 ]; do
    case "$(cat /tmp/ak.log 2>/dev/null)" in
      *"[power] wake timer"*|*"[power] wake pir"*|*"[power] wake wifi"*|*"[power] deep sleep:"*|*"[power] MQTT standby:"*) i=999; break;;
    esac
    usleep 200000; i=$((i+1))
  done
  if [ $i -eq 999 ] || [ -n "$(pids ak_rtsp)" ]; then echo 0 > $BAD.new && mv $BAD.new $BAD; sync; fi ) &

# 10. Optional log mirror for bench work: only when the card has openlsc/logs/ (a sleep cuts the power without warning).
if [ -d $P/logs ]; then
  ( while true; do cp /tmp/ak.log $P/logs/ak.log 2>/dev/null; cp $L $P/logs/openlsc.log 2>/dev/null; cp /tmp/relay.log $P/logs/relay.log 2>/dev/null; sync; sleep 3; done ) &
fi
# 10b. Field log, always (it used to be skipped when the bench mirror above ran: 2026-12-04 the hang's log was lost):
#      the tails of this boot's logs in openlsc/log/ 10 s after start and every 15 s; the three boots before kept as
#      *.prev, *.prev2, *.prev3. Kept apart so that the motion wakes of a hung camera do not rotate them away:
#      *.odd, the last boot with an unknown wake reason or a link_lost (0x11) one, and *.nonet, the last
#      boot without a network. ak_rtsp serves them on the clip server (/rec/log, /rec/logs). A hang that needs a
#      power cycle (2026-12-03 and 12-04: the AIC dropped Wi-Fi and never came back) leaves evidence. ~112 KB a boot.
if [ -d $P ] && [ "$REH" != 1 ]; then
  F=$P/log
  if mkdir -p $F; then
    keep=
    if [ -f $F/ak.log ]; then
      # awk, not grep: this busybox has no grep (2026-12-04: the copies were never made)
      awk '/\[power\] wake (0x|link_lost)/{f=1} END{exit !f}' $F/ak.log && keep="$keep odd"
      awk '/no address within|standby error:connect/{f=1} END{exit !f}' $F/ak.log && keep="$keep nonet"
    fi
    for f in ak relay openlsc; do
      for k in $keep; do [ -f $F/$f.log ] && cp -f $F/$f.log $F/$f."$k"; done
      [ -f $F/$f.prev2 ] && mv -f $F/$f.prev2 $F/$f.prev3; [ -f $F/$f.prev ] && mv -f $F/$f.prev $F/$f.prev2
      [ -f $F/$f.log ] && mv -f $F/$f.log $F/$f.prev
    done
    sync
    ( sleep 10
      while true; do
        tail -c 65536 /tmp/ak.log > $F/ak.log 2>/dev/null; tail -c 32768 /tmp/relay.log > $F/relay.log 2>/dev/null
        tail -c 16384 $L > $F/openlsc.log 2>/dev/null; sync; sleep 15
      done ) &
  fi
fi
