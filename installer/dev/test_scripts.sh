#!/bin/sh
# test_scripts.sh: runs install-indoor.sh and install-solar.sh against fake flash partitions (busybox ash, Linux
# container). Called by container-build.sh. Checks backups, settings files, the flash write and its fallback.
set -eu
W=${INST_DIR:-/r/installer}          # the installer directory (container-build.sh mounts the repository at /r)
REPO=$(cd "$W/.." && pwd)
T=$(mktemp -d)
fails=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fails=$((fails+1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

# fake tools first in PATH
mkdir -p "$T"/fakebin
cat > "$T"/fakebin/mknod <<'EOF'
#!/bin/sh
ln -s "$(basename "$1" | awk '{ sub("mtd", "mtdblock"); print }')" "$1"
EOF
cat > "$T"/fakebin/reboot <<'EOF'
#!/bin/sh
echo rebooted > /tmp/inst-test-rebooted
EOF
printf '#!/bin/sh\nexit 0\n' > "$T"/fakebin/umount
printf '#!/bin/sh\nexit 0\n' > "$T"/fakebin/osl
chmod 755 "$T"/fakebin/*
export PATH="$T"/fakebin:"$PATH" INST_TEST=1

mkpart() { dd if=/dev/urandom of="$1" bs=1024 count="$2" 2>/dev/null; }
md5of() { md5sum "$1" | awk '{print $1}'; }

# ---------------- indoor ----------------
indoor_setup() {   # $1 = case dir; $2 = flash_tool mode (good|bad)
  D=$1; rm -rf "$D"; mkdir -p "$D"/dev "$D"/card/installer/payload/indoor "$D"/inst/bin "$D"/cfg
  cp -r "$W"/scripts "$D"/inst/
  : > "$D"/mtd; echo "dev:    size   erasesize  name" > "$D"/mtd
  n=0
  for p in UBOOT:8 ENV:4 ENVBK:4 DTB:4 KERNEL:16 ROOTFS:16 CONFIG:8 APP:64; do
    name=${p%%:*}; kb=${p##*:}
    mkpart "$D"/dev/mtdblock$n "$kb"
    size=$(printf '%08x' $((kb * 1024))); [ "$name" = APP ] && size=00500000
    echo "mtd$n: $size 00001000 \"$name\"" >> "$D"/mtd
    n=$((n+1))
  done
  mkpart "$D"/card/installer/payload/indoor/app.squashfs 64
  # shellcheck disable=SC2016 # a fake flash_tool script
  if [ "$2" = good ]; then printf '#!/bin/sh\ncat "$1" > "$2"\n' > "$D"/card/installer/payload/indoor/flash_tool
  else printf '#!/bin/sh\ncase "$1" in *app.squashfs) head -c 1000 /dev/urandom > "$2"; exit 1 ;; *) cat "$1" > "$2" ;; esac\n' > "$D"/card/installer/payload/indoor/flash_tool; fi
  printf 'STOCK_MD5=%s\nIMAGE_MD5=%s\nFLASH_TOOL_MD5=%s\nfeatures=wifi,hostname,mqtt,ntp,rtsp,md\n' \
    "$(md5of "$D"/dev/mtdblock7)" "$(md5of "$D"/card/installer/payload/indoor/app.squashfs)" "$(md5of "$D"/card/installer/payload/indoor/flash_tool)" \
    > "$D"/card/installer/payload/indoor/facts
  echo "STOCK_$(md5of "$D"/dev/mtdblock7)=test stock" >> "$D"/card/installer/payload/indoor/facts
  touch "$D"/card/_ht_ap_mode.conf "$D"/card/hostapd "$D"/card/OPENLSC_MAINTENANCE "$D"/card/AKAM_MAINTENANCE
  printf 'model=indoor\nmac=02:00:00:5E:10:02\nmode=stock\n' > "$D"/inst/info
  cat > "$D"/inst/answers <<'EOF'
wifi_ssid=My Net
wifi_pass=secret123
hostname=indoor-cam
mqtt_host=broker.lan
mqtt_user=cam
mqtt_pass=p=q
ntp1=pool.ntp.org
ntp2=time.example.org
rtsp_user=viewer
rtsp_pass=longpassword
md_enabled=1
person_detect=0
confirm=1
EOF
}
indoor_run() {
  D=$1
  INST_MTD=$D/mtd INST_DEV=$D/dev INST_DROP=/dev/null INST_CARD=$D/card INST_CFG=$D/cfg \
    sh "$D"/inst/scripts/install-indoor.sh "$D"/inst > "$D"/out.log 2>&1
}

D=$T/indoor1; indoor_setup "$D" good; rm -f /tmp/inst-test-rebooted
if indoor_run "$D"; then ok "indoor: install exits 0"; else bad "indoor: install exits 0"; cat "$D"/out.log; fi
B=$D/card/backup/indoor-0200005e1002
# shellcheck disable=SC2012 # counts fixed mtdN-NAME.bin names
check "indoor: backup complete" "[ -f $B/MD5SUMS ] && [ $(ls "$B"/*.bin 2>/dev/null | wc -l) -eq 8 ]"
check "indoor: APP written" "cmp -s $D/dev/mtdblock7 $D/card/installer/payload/indoor/app.squashfs"
check "indoor: wpa_supplicant.conf" "awk '/ssid=\"My Net\"/{a=1} /psk=\"secret123\"/{b=1} END{exit !(a&&b)}' $D/cfg/wpa_supplicant.conf"
check "indoor: wpa mode 600" "[ \"\$(stat -c %a $D/cfg/wpa_supplicant.conf)\" = 600 ]"
check "indoor: mqtt" "[ \"\$(cat $D/cfg/openlsc/mqtt)\" = \"\$(printf 'enabled=1\nhost=broker.lan\nport=1883\nuser=cam')\" ] && [ \"\$(cat $D/cfg/openlsc/mqtt_pass)\" = 'p=q' ]"
check "indoor: ntp" "[ \"\$(cat $D/cfg/openlsc/ntp)\" = \"\$(printf 'server=pool.ntp.org\nserver=time.example.org')\" ]"
ha1=$(printf 'viewer:openlsc:longpassword' | md5sum | awk '{print $1}')
check "indoor: rtsp_auth" "[ \"\$(cat $D/cfg/openlsc/rtsp_auth)\" = 'viewer:openlsc:$ha1' ]"
check "indoor: credentials" "[ \"\$(cat $D/cfg/openlsc/credentials)\" = \"\$(printf 'user=viewer\npass=longpassword')\" ]"
check "indoor: md" "[ \"\$(cat $D/cfg/openlsc/md)\" = \"\$(printf 'enabled=1\nsensitivity=medium\npreroll=10\nperson=0')\" ]"
check "indoor: no SSH key written (the firmware has no SSH)" "[ ! -e $D/cfg/dropbear ] && [ ! -e $D/card/openlsc/authorized_keys ]"
check "indoor: hostname" "[ \"\$(cat $D/cfg/openlsc/hostname)\" = indoor-cam ]"
check "indoor: disarmed" "[ ! -e $D/card/_ht_ap_mode.conf ] && [ -e $D/card/_ht_ap_mode.conf.done ] && [ ! -e $D/card/hostapd ] && [ -e $D/card/OPENLSC_MAINTENANCE.done ]"
check "indoor: the Akam flag disarmed too" "[ ! -e $D/card/AKAM_MAINTENANCE ] && [ -e $D/card/AKAM_MAINTENANCE.done ]"
check "indoor: no secret in the log" "! awk '/secret123|longpassword|p=q/{f=1} END{exit !f}' $D/out.log $D/card/installer/log/indoor.log"
sleep 5; check "indoor: reboot requested" "[ -f /tmp/inst-test-rebooted ]"

D=$T/indoor2; indoor_setup "$D" bad; stock=$(md5of "$D"/dev/mtdblock7)
if indoor_run "$D"; then bad "indoor: failed write exits non-zero"; else ok "indoor: failed write exits non-zero"; fi
check "indoor: stock restored" "[ \"\$(md5of $D/dev/mtdblock7)\" = $stock ]"
check "indoor: not disarmed after failure" "[ -e $D/card/_ht_ap_mode.conf ]"

D=$T/indoor3; indoor_setup "$D" good; echo x >> "$D"/card/installer/payload/indoor/app.squashfs; stock=$(md5of "$D"/dev/mtdblock7)
if indoor_run "$D"; then bad "indoor: damaged image refused"; else ok "indoor: damaged image refused"; fi
check "indoor: flash untouched" "[ \"\$(md5of $D/dev/mtdblock7)\" = $stock ] && [ ! -d $D/card/backup ]"

D=$T/indoor4; indoor_setup "$D" good; sed -i 's/^mode=stock/mode=ours/' "$D"/inst/info; app=$(md5of "$D"/dev/mtdblock7)
if indoor_run "$D"; then ok "indoor ours: settings only"; else bad "indoor ours: settings only"; cat "$D"/out.log; fi
check "indoor ours: APP untouched, no backup" "[ \"\$(md5of $D/dev/mtdblock7)\" = $app ] && [ ! -d $D/card/backup ] && [ -f $D/cfg/openlsc/mqtt ]"

# a second accepted stock image (as LSC 3215672.3 + .2): the camera holds the second one
D=$T/indoor7; indoor_setup "$D" good; F7=$D/card/installer/payload/indoor/facts; s2=$(md5of "$D"/dev/mtdblock7)
awk -v o=0123456789abcdef0123456789abcdef '/^STOCK_MD5=/ { $0 = "STOCK_MD5=" o " " substr($0, 11) } { print } END { print "STOCK_" o "=other stock" }' "$F7" > "$F7".new && mv "$F7".new "$F7"
if indoor_run "$D"; then ok "indoor second stock: install exits 0"; else bad "indoor second stock: install exits 0"; cat "$D"/out.log; fi
check "indoor second stock: APP written, label logged" "cmp -s $D/dev/mtdblock7 $D/card/installer/payload/indoor/app.squashfs && awk '/stock APP: test stock/{f=1} END{exit !f}' $D/out.log"
D=$T/indoor8; indoor_setup "$D" bad; F8=$D/card/installer/payload/indoor/facts; s2=$(md5of "$D"/dev/mtdblock7)
awk -v o=0123456789abcdef0123456789abcdef '/^STOCK_MD5=/ { $0 = "STOCK_MD5=" o " " substr($0, 11) } { print } END { print "STOCK_" o "=other stock" }' "$F8" > "$F8".new && mv "$F8".new "$F8"
if indoor_run "$D"; then bad "indoor second stock: failed write exits non-zero"; else ok "indoor second stock: failed write exits non-zero"; fi
check "indoor second stock: its own stock restored" "[ \"\$(md5of $D/dev/mtdblock7)\" = $s2 ]"
D=$T/indoor9; indoor_setup "$D" good; F9=$D/card/installer/payload/indoor/facts
awk '!/^STOCK_[0-9a-f]+=/' "$F9" > "$F9".new && mv "$F9".new "$F9"; app=$(md5of "$D"/dev/mtdblock7)
if indoor_run "$D"; then bad "indoor: unlisted stock refused"; else ok "indoor: unlisted stock refused"; fi
check "indoor: unlisted stock, flash untouched" "[ \"\$(md5of $D/dev/mtdblock7)\" = $app ]"

D=$T/indoor5; indoor_setup "$D" good; sed -i 's/^mode=stock/mode=blocked/' "$D"/inst/info
sleep 5; rm -f /tmp/inst-test-rebooted   # let the earlier cases' delayed reboot (sleep 4) land first
sums=$(cat "$D"/dev/mtdblock* | md5sum)
if INST_MTD=$D/mtd INST_DEV=$D/dev INST_DROP=/dev/null INST_CARD=$D/card sh "$D"/inst/scripts/backup-only.sh "$D"/inst > "$D"/out.log 2>&1
then ok "backup only: exits 0"; else bad "backup only: exits 0"; cat "$D"/out.log; fi
B=$D/card/backup/indoor-0200005e1002
check "backup only: 8 partitions, MD5SUMS" "[ \$(awk 'END { print NR }' $B/MD5SUMS) -eq 8 ] && [ \$(ls $B/*.bin | wc -l) -eq 8 ]"
check "backup only: copies match" "(cd $B && md5sum -c -s MD5SUMS)"
check "backup only: APP copy is the flash" "cmp -s $B/mtd7-APP.bin $D/dev/mtdblock7"
check "backup only: INFO.txt" "awk '/^## \\/proc\\/mtd/{a=1} /\"APP\"/{b=1} END{exit !(a&&b)}' $B/INFO.txt"
check "backup only: flash, settings and card hooks untouched" "[ \"\$(cat $D/dev/mtdblock* | md5sum)\" = \"$sums\" ] && [ -z \"\$(ls $D/cfg)\" ] && [ -e $D/card/_ht_ap_mode.conf ]"
sleep 1; check "backup only: no restart" "[ ! -f /tmp/inst-test-rebooted ]"
D=$T/indoor6; indoor_setup "$D" good; sed -i 's/^mode=stock/mode=blocked/' "$D"/inst/info; mkdir -p "$D"/card/backup/indoor-0200005e1002
INST_MTD=$D/mtd INST_DEV=$D/dev INST_DROP=/dev/null INST_CARD=$D/card sh "$D"/inst/scripts/backup-only.sh "$D"/inst > "$D"/out.log 2>&1
check "backup only: a second backup gets a new directory" "[ -f $D/card/backup/indoor-0200005e1002.2/MD5SUMS ]"

D=$T/indoor14; indoor_setup "$D" good; sed -i '/^mqtt_/d' "$D"/inst/answers
if indoor_run "$D"; then ok "indoor no mqtt: install exits 0"; else bad "indoor no mqtt: install exits 0"; cat "$D"/out.log; fi
check "indoor no mqtt: no mqtt config" "[ ! -e $D/cfg/openlsc/mqtt ] && [ ! -e $D/cfg/openlsc/mqtt_pass ]"
sleep 5

# Akam installs: a camera running an Akam image keeps reading /etc/config/akam and the realm akam
D=$T/indoor15; indoor_setup "$D" good; sed -i 's/^mode=stock/mode=ours/' "$D"/inst/info; echo confdir=akam >> "$D"/inst/info
if indoor_run "$D"; then ok "indoor Akam image: settings only"; else bad "indoor Akam image: settings only"; cat "$D"/out.log; fi
ha1=$(printf 'viewer:akam:longpassword' | md5sum | awk '{print $1}')
check "indoor Akam image: settings in akam/, realm akam" "[ \"\$(cat $D/cfg/akam/rtsp_auth)\" = 'viewer:akam:$ha1' ] && [ -f $D/cfg/akam/mqtt ] && ! grep -q node_prefix $D/cfg/akam/mqtt && [ ! -e $D/cfg/openlsc ]"
# an OpenLSC camera migrated from an Akam install: the pinned MQTT base topic and node prefix stay
D=$T/indoor16; indoor_setup "$D" good; sed -i 's/^mode=stock/mode=ours/' "$D"/inst/info; echo confdir=openlsc >> "$D"/inst/info
mkdir -p "$D"/cfg/openlsc; printf 'enabled=1\nhost=old\nport=1883\nuser=x\nbase_topic=akam/akam-1002\nnode_prefix=akam\n' > "$D"/cfg/openlsc/mqtt
if indoor_run "$D"; then ok "indoor migrated: settings only"; else bad "indoor migrated: settings only"; cat "$D"/out.log; fi
check "indoor migrated: new broker, pins kept" "[ \"\$(cat $D/cfg/openlsc/mqtt)\" = \"\$(printf 'enabled=1\nhost=broker.lan\nport=1883\nuser=cam\nbase_topic=akam/akam-1002\nnode_prefix=akam')\" ]"
# an OpenLSC image whose first boot has not migrated /etc/config/akam yet: the installer migrates first
D=$T/indoor17; indoor_setup "$D" good; sed -i 's/^mode=stock/mode=ours/' "$D"/inst/info; echo confdir=openlsc >> "$D"/inst/info
mkdir -p "$D"/root/etc/config/akam "$D"/root/usr/sbin "$D"/root/tmp
cp "$REPO"/firmware/board/av130/openlsc_hostname.sh "$D"/root/usr/sbin/; chmod 755 "$D"/root/usr/sbin/openlsc_hostname.sh
printf 'enabled=1\nhost=old\nport=1883\nuser=x\n' > "$D"/root/etc/config/akam/mqtt; echo garage > "$D"/root/etc/config/akam/hostname
echo kept > "$D"/root/etc/config/akam/ntp
if INST_MTD=$D/mtd INST_DEV=$D/dev INST_DROP=/dev/null INST_CARD=$D/card INST_CFG=$D/root/etc/config INST_ROOT=$D/root \
  sh "$D"/inst/scripts/install-indoor.sh "$D"/inst > "$D"/out.log 2>&1; then ok "indoor unmigrated: install exits 0"; else bad "indoor unmigrated: install exits 0"; cat "$D"/out.log; fi
C=$D/root/etc/config
check "indoor unmigrated: migrated, then the answers written" "[ -d $C/akam ] && [ \"\$(cat $C/openlsc/hostname)\" = indoor-cam ] && grep -qx base_topic=akam/garage $C/openlsc/mqtt && grep -qx node_prefix=akam $C/openlsc/mqtt && grep -qx host=broker.lan $C/openlsc/mqtt"
sleep 5

# ---------------- feature detection (settings-only mode) ----------------
# shellcheck source=installer/scripts/lib.sh
. "$W"/scripts/lib.sh
FR=$T/featroot; mkdir -p "$FR"/usr/sbin "$FR"/usr/bin
ALL=wifi,hostname,mqtt,ntp,rtsp,md,person
check "features: nothing of OpenLSC -> wifi only" "[ \"\$(indoor_features $FR $ALL)\" = wifi ]"
touch "$FR"/usr/sbin/openlsc_ntp.sh "$FR"/usr/sbin/openlsc_mqtt.sh
printf 'xx\000/etc/config/openlsc/md\000yy' > "$FR"/usr/bin/ak_rtsp
check "features: ntp, mqtt, md; no person without openlsc_npu" "[ \"\$(indoor_features $FR $ALL)\" = wifi,mqtt,ntp,md ]"
touch "$FR"/usr/sbin/openlsc_hostname.sh "$FR"/usr/sbin/openlsc_rtsp_auth.sh "$FR"/usr/bin/openlsc_npu
check "features: full OpenLSC" "[ \"\$(indoor_features $FR $ALL)\" = $ALL ]"
touch "$FR"/usr/sbin/openlsc_relay.sh "$FR"/usr/sbin/openlsc_ssh.sh
check "features: relay and ssh are never offered" "[ \"\$(indoor_features $FR wifi,ssh,relay,md)\" = wifi,md ]"
rm "$FR"/usr/sbin/openlsc_relay.sh "$FR"/usr/sbin/openlsc_ssh.sh
check "features: limited to the card's list" "[ \"\$(indoor_features $FR wifi,ntp,md)\" = wifi,ntp,md ]"
rm "$FR"/usr/bin/ak_rtsp; check "features: no md, no person when ak_rtsp lacks md" "[ \"\$(indoor_features $FR $ALL)\" = wifi,hostname,mqtt,ntp,rtsp ]"
AR=$T/akamroot; mkdir -p "$AR"/usr/sbin "$AR"/usr/bin   # an Akam image (for Akam installs): the same helpers named akam_*
touch "$AR"/usr/sbin/akam_hostname.sh "$AR"/usr/sbin/akam_mqtt.sh "$AR"/usr/sbin/akam_ntp.sh "$AR"/usr/sbin/akam_rtsp_auth.sh "$AR"/usr/bin/akam_npu
printf 'xx\000/etc/config/akam/md\000yy' > "$AR"/usr/bin/ak_rtsp
check "features: an Akam image" "[ \"\$(indoor_features $AR $ALL)\" = $ALL ]"
cp "$REPO"/firmware/board/av100/overlay/bin/main.sh "$T"/main.sh || { bad "solar features: no firmware/board/av100/overlay/bin/main.sh"; : > "$T"/main.sh; }
SALL=wifi,mqtt,ntp,aic_mqtt,power
check "solar features: image main.sh imports all" "[ \"\$(solar_features $T/main.sh $SALL)\" = $SALL ]"
# shellcheck disable=SC2016 # the literal text of an older main.sh
printf 'if [ -f $P/wifi.env ]\nif [ -f $P/mqtt.env ]\n' > "$T"/old-main.sh
check "solar features: older main.sh, wifi and mqtt only" "[ \"\$(solar_features $T/old-main.sh $SALL)\" = wifi,mqtt ]"

# ---------------- facts (indoor_facts) per card kind ----------------
# facts CASE_DIR [ROOT]: indoor_facts into CASE_DIR/inst/info against the case's fake flash (ROOT: the running firmware)
facts() {
  ( set +e; MTD=$1/mtd; DEV=$1/dev; DROP=/dev/null; CARDLOG=; INST_ROOT=${2:-$1/noroot}; INST_CFG=$1/cfg
    indoor_facts "$1"/inst/info "$1"/card 02:00:00:5e:10:02 ) > /dev/null 2>&1
}
fk() { kv "$1"/inst/info "$2"; }
mkours() { mkdir -p "$1"/usr/sbin; printf '#!/bin/sh\n' > "$1"/usr/sbin/openlsc_net.sh; chmod 755 "$1"/usr/sbin/openlsc_net.sh; }
setcard() {  # setcard CASE_DIR KIND: the card's payload facts say CARD=KIND (no image, no features, as build-card.py writes)
  F=$1/card/installer/payload/indoor/facts
  awk -v k="$2" 'BEGIN { print "CARD=" k } !/^(IMAGE_MD5|FLASH_TOOL_MD5|features)=/ { print } END { print "features=" }' "$F" > "$F".new && mv "$F".new "$F"
}
D=$T/facts1; indoor_setup "$D" good; facts "$D"
check "facts: install card on stock: card=install, mode=stock, label, features" "[ \"\$(fk $D card)\" = install ] && [ \"\$(fk $D mode)\" = stock ] && [ \"\$(fk $D firmware)\" = 'stock (test stock)' ] && [ \"\$(fk $D features)\" = wifi,hostname,mqtt,ntp,rtsp,md ]"
D=$T/facts2; indoor_setup "$D" good; setcard "$D" backup; facts "$D"
check "facts: backup card on stock: backup only (mode=blocked), firmware named, no problem, no features" "[ \"\$(fk $D card)\" = backup ] && [ \"\$(fk $D mode)\" = blocked ] && [ \"\$(fk $D running)\" = stock ] && [ \"\$(fk $D firmware)\" = 'stock (test stock)' ] && [ -z \"\$(fk $D problem)\" ] && [ -z \"\$(fk $D features)\" ]"
sums=$(cat "$D"/dev/mtdblock* | md5sum)
INST_MTD=$D/mtd INST_DEV=$D/dev INST_DROP=/dev/null INST_CARD=$D/card sh "$D"/inst/scripts/backup-only.sh "$D"/inst > "$D"/out.log 2>&1
check "backup card: complete backup, flash, settings and hooks untouched" "[ -f $D/card/backup/indoor-0200005e1002/MD5SUMS ] && [ \"\$(cat $D/dev/mtdblock* | md5sum)\" = \"$sums\" ] && [ -z \"\$(ls $D/cfg)\" ] && [ -e $D/card/_ht_ap_mode.conf ] && [ -e $D/card/hostapd ]"
check "backup card: INFO.txt names the card and the camera" "awk '/^card=backup$/{a=1} /^mac=02:00:00:5e:10:02$/{b=1} END{exit !(a&&b)}' $D/card/backup/indoor-0200005e1002/INFO.txt"
D=$T/facts3; indoor_setup "$D" good; setcard "$D" backup; mkpart "$D"/dev/mtdblock7 64; mkours "$D"/root; facts "$D" "$D"/root
check "facts: backup card on OpenLSC: backup only, firmware OpenLSC" "[ \"\$(fk $D mode)\" = blocked ] && [ \"\$(fk $D running)\" = ours ] && [ \"\$(fk $D firmware)\" = OpenLSC ]"
D=$T/facts4; indoor_setup "$D" good; setcard "$D" backup; mkpart "$D"/dev/mtdblock7 64; facts "$D"
check "facts: backup card on unknown firmware: backup only, no problem text" "[ \"\$(fk $D mode)\" = blocked ] && [ \"\$(fk $D running)\" = unknown ] && [ -z \"\$(fk $D problem)\" ]"
D=$T/facts5; indoor_setup "$D" good; mkpart "$D"/dev/mtdblock7 64; facts "$D"
check "facts: install card on unknown firmware: blocked with the problem text" "[ \"\$(fk $D mode)\" = blocked ] && awk '/^problem=This firmware is neither/{f=1} END{exit !f}' $D/inst/info"
D=$T/facts6; indoor_setup "$D" good; mkpart "$D"/dev/mtdblock7 64; mkours "$D"/root; mkdir -p "$D"/cfg/openlsc; echo garage > "$D"/cfg/openlsc/hostname; facts "$D" "$D"/root
check "facts: install card on OpenLSC: settings only, hostname shown" "[ \"\$(fk $D mode)\" = ours ] && [ \"\$(fk $D hostname)\" = garage ] && [ \"\$(fk $D features)\" = wifi ]"
D=$T/facts7; indoor_setup "$D" good; awk '$4 == "\"APP\"" { $2 = "00400000" } { print }' "$D"/mtd > "$D"/mtd.new && mv "$D"/mtd.new "$D"/mtd; facts "$D"
check "facts: unexpected partition table: blocked with the problem text" "[ \"\$(fk $D mode)\" = blocked ] && awk '/^problem=Unexpected partition table/{f=1} END{exit !f}' $D/inst/info"

# ---------------- back to the original firmware (restore-indoor.sh) ----------------
# restore_setup CASE_DIR: a camera whose card holds its backup made on stock (backup-only.sh), then OpenLSC installed:
# APP = the image, CONFIG = OpenLSC's settings. The stock CONFIG carries a fake Wi-Fi password that must never be logged.
restore_setup() {
  indoor_setup "$1" good
  printf 'ssid="Home"\npsk="wifisecret42"\n' | dd of="$1"/dev/mtdblock6 conv=notrunc 2>/dev/null
  INST_MTD=$1/mtd INST_DEV=$1/dev INST_DROP=/dev/null INST_CARD=$1/card sh "$1"/inst/scripts/backup-only.sh "$1"/inst > /dev/null 2>&1
  cp "$1"/card/installer/payload/indoor/app.squashfs "$1"/dev/mtdblock7
  mkpart "$1"/dev/mtdblock6 8
  mkours "$1"/root
  facts "$1" "$1"/root
}
restore_run() {
  INST_MTD=$1/mtd INST_DEV=$1/dev INST_DROP=/dev/null INST_CARD=$1/card INST_CFG=$1/cfg INST_TMP=$1/tmp \
    sh "$1"/inst/scripts/restore-indoor.sh "$1"/inst > "$1"/out.log 2>&1
}
# set_flash_tool CASE_DIR SCRIPT: another fake flash_tool on the card (its digest updated in the facts)
set_flash_tool() {
  FT=$1/card/installer/payload/indoor/flash_tool; printf '%s\n' "$2" > "$FT"
  F=$1/card/installer/payload/indoor/facts
  awk -v m="$(md5of "$FT")" '/^FLASH_TOOL_MD5=/ { $0 = "FLASH_TOOL_MD5=" m } { print }' "$F" > "$F".new && mv "$F".new "$F"
}
mkdir -p "$T"/rs; sleep 5; rm -f /tmp/inst-test-rebooted
BK=card/backup/indoor-0200005e1002

D=$T/restore1; restore_setup "$D"; others=$(cat "$D"/dev/mtdblock[0-5] | md5sum)
check "restore facts: OpenLSC + this camera's backup: restore offered, stock named" "[ \"\$(fk $D restore)\" = indoor-0200005e1002 ] && [ \"\$(fk $D restore_firmware)\" = 'test stock' ] && [ \"\$(fk $D mode)\" = ours ]"
if restore_run "$D"; then ok "restore: exits 0"; else bad "restore: exits 0"; cat "$D"/out.log; fi
check "restore: APP is the backup's" "cmp -s $D/dev/mtdblock7 $D/$BK/mtd7-APP.bin"
check "restore: CONFIG is the backup's" "cmp -s $D/dev/mtdblock6 $D/$BK/mtd6-CONFIG.bin"
check "restore: UBOOT, ENV, ENVBK, DTB, KERNEL, ROOTFS never written" "[ \"\$(cat $D/dev/mtdblock[0-5] | md5sum)\" = \"$others\" ]"
check "restore: disarmed" "[ ! -e $D/card/_ht_ap_mode.conf ] && [ -e $D/card/_ht_ap_mode.conf.done ] && [ -e $D/card/OPENLSC_MAINTENANCE.done ] && [ -e $D/card/hostapd.done ]"
check "restore: no secret in the logs" "! awk '/wifisecret42/{f=1} END{exit !f}' $D/out.log $D/card/installer/log/indoor.log"
check "restore: progress in 6 steps" "awk '/STEP 6\/6/{f=1} END{exit !f}' $D/out.log"
sleep 5; check "restore: reboot requested" "[ -f /tmp/inst-test-rebooted ]"
rm -f /tmp/inst-test-rebooted

D=$T/restore2; restore_setup "$D"; sed -i 's/^mac=.*/mac=02:00:00:5e:10:99/' "$D"/inst/info; app=$(md5of "$D"/dev/mtdblock7); cfg=$(md5of "$D"/dev/mtdblock6)
if restore_run "$D"; then bad "restore: another camera's backup refused"; else ok "restore: another camera's backup refused"; fi
check "restore wrong camera: flash untouched, still armed" "[ \"\$(md5of $D/dev/mtdblock7)\" = $app ] && [ \"\$(md5of $D/dev/mtdblock6)\" = $cfg ] && [ -e $D/card/_ht_ap_mode.conf ]"
( set +e; MTD=$D/mtd; DEV=$D/dev; DROP=/dev/null; CARDLOG=; INST_ROOT=$D/root; INST_CFG=$D/cfg; indoor_facts "$D"/inst/info2 "$D"/card 02:00:00:5e:10:99 ) > /dev/null 2>&1
check "restore facts: no restore for another camera" "[ -z \"\$(kv $D/inst/info2 restore)\" ]"
mv "$D"/$BK "$D"/card/backup/garage-cam; printf '#\nmodel=indoor\nmac=02:00:00:5E:10:99\n' > "$D"/card/backup/garage-cam/INFO.txt.new
awk 'NR > 1' "$D"/card/backup/garage-cam/INFO.txt | awk '!/^(mac|model)=/' >> "$D"/card/backup/garage-cam/INFO.txt.new; mv "$D"/card/backup/garage-cam/INFO.txt.new "$D"/card/backup/garage-cam/INFO.txt
check "restore facts: a renamed folder is found by INFO.txt mac=" "( set +e; MTD=$D/mtd; DEV=$D/dev; DROP=/dev/null; CARDLOG=; INST_ROOT=$D/root; INST_CFG=$D/cfg; indoor_facts $D/inst/info3 $D/card 02:00:00:5e:10:99 ) >/dev/null 2>&1; [ \"\$(kv $D/inst/info3 restore)\" = garage-cam ]"

D=$T/restore3; restore_setup "$D"; rm "$D"/$BK/MD5SUMS; app=$(md5of "$D"/dev/mtdblock7)
if restore_run "$D"; then bad "restore: incomplete backup (no MD5SUMS) refused"; else ok "restore: incomplete backup (no MD5SUMS) refused"; fi
check "restore incomplete: flash untouched, the reason logged" "[ \"\$(md5of $D/dev/mtdblock7)\" = $app ] && awk '/no MD5SUMS/{f=1} END{exit !f}' $D/out.log"
D=$T/restore4; restore_setup "$D"; printf 'x' | dd of="$D"/$BK/mtd6-CONFIG.bin bs=1 seek=100 conv=notrunc 2>/dev/null; app=$(md5of "$D"/dev/mtdblock7)
if restore_run "$D"; then bad "restore: damaged backup refused"; else ok "restore: damaged backup refused"; fi
check "restore damaged: flash untouched" "[ \"\$(md5of $D/dev/mtdblock7)\" = $app ] && awk '/mtd6-CONFIG.bin is damaged/{f=1} END{exit !f}' $D/out.log"
D=$T/restore5; restore_setup "$D"; F5=$D/card/installer/payload/indoor/facts; awk '!/^STOCK_[0-9a-f]+=/' "$F5" > "$F5".new && mv "$F5".new "$F5"; app=$(md5of "$D"/dev/mtdblock7)
if restore_run "$D"; then bad "restore: APP not a known stock refused"; else ok "restore: APP not a known stock refused"; fi
check "restore unknown stock: flash untouched" "[ \"\$(md5of $D/dev/mtdblock7)\" = $app ] && awk '/not a known stock firmware/{f=1} END{exit !f}' $D/out.log"
# CONFIG busy (neither unmount nor read-only remount works): the original APP is written, CONFIG is NOT written
# underneath the live file system, and the camera still restarts into the original firmware.
D=$T/restore10; restore_setup "$D"; mkdir -p "$D"/busybin; printf '#!/bin/sh\nexit 1\n' > "$D"/busybin/umount
cp "$D"/busybin/umount "$D"/busybin/mount; chmod 755 "$D"/busybin/umount "$D"/busybin/mount; cfg=$(md5of "$D"/dev/mtdblock6)
rm -f /tmp/inst-test-rebooted
if PATH=$D/busybin:$PATH restore_run "$D"; then ok "restore, CONFIG busy: exits 0"; else bad "restore, CONFIG busy: exits 0"; cat "$D"/out.log; fi
check "restore, CONFIG busy: APP is the backup's" "cmp -s $D/dev/mtdblock7 $D/$BK/mtd7-APP.bin"
check "restore, CONFIG busy: CONFIG not written underneath the mount" "[ \"\$(md5of $D/dev/mtdblock6)\" = $cfg ] && ! awk '/flash_tool mtd6/{f=1} END{exit !f}' $D/out.log"
check "restore, CONFIG busy: the owner is told" "awk '/CONFIG is in use/{f=1} END{exit !f}' $D/out.log"
check "restore, CONFIG busy: disarmed" "[ -e $D/card/_ht_ap_mode.conf.done ] && [ -e $D/card/OPENLSC_MAINTENANCE.done ]"
sleep 5; check "restore, CONFIG busy: reboot requested" "[ -f /tmp/inst-test-rebooted ]"; rm -f /tmp/inst-test-rebooted
# OpenLSC's video service is paused, not killed (a killed wrapper is restarted by the stock watchdog and takes the AP down)
D=$T/restore11; restore_setup "$D"; mkdir -p "$D"/svc
printf '#!/bin/sh\nwhile :; do sleep 1; done\n' > "$D"/svc/ak_rtsp_wrapper; chmod 755 "$D"/svc/ak_rtsp_wrapper
"$D"/svc/ak_rtsp_wrapper & WPID=$!; sleep 1
rm -f /tmp/inst-test-rebooted
if restore_run "$D"; then ok "restore, video service: exits 0"; else bad "restore, video service: exits 0"; fi
check "restore, video service: wrapper paused (stopped), not killed" "awk '{ exit \$3 != \"T\" }' /proc/$WPID/stat"
kill -CONT "$WPID" 2>/dev/null; kill "$WPID" 2>/dev/null; wait "$WPID" 2>/dev/null || true
sleep 5; rm -f /tmp/inst-test-rebooted
D=$T/restore6; restore_setup "$D"; sed -i 's/^running=.*/running=stock/' "$D"/inst/info
if restore_run "$D"; then bad "restore: refused when the camera does not run OpenLSC"; else ok "restore: refused when the camera does not run OpenLSC"; fi

# verification failures: the original APP never verifies -> OpenLSC written back, no restart, card armed
D=$T/restore7; restore_setup "$D"
# shellcheck disable=SC2016 # a fake flash_tool script
set_flash_tool "$D" '#!/bin/sh
case "$1" in */app.bin) head -c 1000 /dev/urandom > "$2"; exit 1 ;; *) cat "$1" > "$2" ;; esac'
app=$(md5of "$D"/dev/mtdblock7); cfg=$(md5of "$D"/dev/mtdblock6)
if restore_run "$D"; then bad "restore: APP that does not verify exits non-zero"; else ok "restore: APP that does not verify exits non-zero"; fi
check "restore APP failure: OpenLSC written back, CONFIG untouched, 3 tries" "[ \"\$(md5of $D/dev/mtdblock7)\" = $app ] && [ \"\$(md5of $D/dev/mtdblock6)\" = $cfg ] && [ \$(awk '/flash_tool mtd7 app.bin try/{n++} END{print n}' $D/out.log) -eq 3 ] && awk '/camera is unchanged/{f=1} END{exit !f}' $D/out.log"
check "restore APP failure: still armed" "[ -e $D/card/_ht_ap_mode.conf ] && [ -e $D/card/OPENLSC_MAINTENANCE ]"
D=$T/restore8; restore_setup "$D"
# shellcheck disable=SC2016 # a fake flash_tool script
set_flash_tool "$D" '#!/bin/sh
case "$1" in */app.bin | */cur7.bin) head -c 1000 /dev/urandom > "$2"; exit 1 ;; *) cat "$1" > "$2" ;; esac'
if restore_run "$D"; then bad "restore: APP that is neither exits non-zero"; else ok "restore: APP that is neither exits non-zero"; fi
check "restore neither: KEEP THE CAMERA POWERED" "awk '/KEEP THE CAMERA POWERED/{f=1} END{exit !f}' $D/out.log && [ -e $D/card/_ht_ap_mode.conf ]"
# the original CONFIG never verifies -> the previous CONFIG written back, the original APP stays, no restart
D=$T/restore9; restore_setup "$D"
# shellcheck disable=SC2016 # a fake flash_tool script
set_flash_tool "$D" '#!/bin/sh
case "$1" in */config.bin) head -c 100 /dev/urandom > "$2"; exit 1 ;; *) cat "$1" > "$2" ;; esac'
cfg=$(md5of "$D"/dev/mtdblock6)
if restore_run "$D"; then bad "restore: CONFIG that does not verify exits non-zero"; else ok "restore: CONFIG that does not verify exits non-zero"; fi
check "restore CONFIG failure: original APP, previous CONFIG, still armed" "cmp -s $D/dev/mtdblock7 $D/$BK/mtd7-APP.bin && [ \"\$(md5of $D/dev/mtdblock6)\" = $cfg ] && [ -e $D/card/_ht_ap_mode.conf ]"
sleep 5; check "restore failures: no restart" "[ ! -f /tmp/inst-test-rebooted ]"

# the restore card itself (CARD=restore): restore offered on OpenLSC, a clear problem on stock
D=$T/restore10; restore_setup "$D"; F10=$D/card/installer/payload/indoor/facts
awk 'BEGIN { print "CARD=restore" } !/^(IMAGE_MD5|features)=/ { print } END { print "features=" }' "$F10" > "$F10".new && mv "$F10".new "$F10"; facts "$D" "$D"/root
check "restore card on OpenLSC: restore offered, no install (mode=blocked, no features)" "[ \"\$(fk $D card)\" = restore ] && [ \"\$(fk $D restore)\" = indoor-0200005e1002 ] && [ \"\$(fk $D mode)\" = blocked ] && [ -z \"\$(fk $D features)\" ]"
cp "$D"/$BK/mtd7-APP.bin "$D"/dev/mtdblock7; facts "$D"
check "restore card on stock: nothing to restore, says so" "[ -z \"\$(fk $D restore)\" ] && awk '/^problem=This camera already runs its original firmware/{f=1} END{exit !f}' $D/inst/info"
check "install backups carry INFO.txt with the camera's mac" "awk '/^mac=02:00:00:5E:10:02$/{f=1} END{exit !f}' $T/indoor1/card/backup/indoor-0200005e1002/INFO.txt"

# ---------------- solar ----------------
solar_setup() {   # $1 = case dir; $2 = good|bad write
  D=$1; rm -rf "$D"; mkdir -p "$D"/dev "$D"/card/installer/payload/solar "$D"/card/test_shell "$D"/inst/bin
  cp -r "$W"/scripts "$D"/inst/
  cp "$T"/fakebin/osl "$D"/inst/bin/osl
  echo "dev:    size   erasesize  name" > "$D"/mtd
  n=0
  for p in UBOOT:8 ENV:4 KERNEL:16 FACTORY:4 APP1:16 CONFIG:8 APP2:64; do
    name=${p%%:*}; kb=${p##*:}
    mkpart "$D"/dev/mtdblock$n "$kb"
    size=$(printf '%08x' $((kb * 1024))); [ "$name" = APP2 ] && size=0042c000
    echo "mtd$n: $size 00010000 \"$name\"" >> "$D"/mtd
    n=$((n+1))
  done
  S=$D/card/installer/payload/solar
  cp "$D"/dev/mtdblock6 "$S"/app2-stock.img
  mkpart "$S"/app2-candidate.img 64
  if [ "$2" = bad ]; then chmod 444 "$D"/dev/mtdblock6; fi
  printf 'STOCK_MD5=%s\nIMAGE_MD5=%s\nfeatures=wifi,mqtt,ntp,aic_mqtt,power\n' \
    "$(md5of "$S"/app2-stock.img)" "$(md5of "$S"/app2-candidate.img)" > "$S"/facts
  touch "$D"/card/test_shell/go
  printf 'model=solar\nmac=02:00:00:5e:10:01\nmode=stock\nbattery=80\n' > "$D"/inst/info
  cat > "$D"/inst/answers <<'EOF'
wifi_ssid=IoT
wifi_pass=secret123
mqtt_host=broker.example.org
mqtt_port=42720
mqtt_user=cam-1
mqtt_pass=mqttpass
ntp1=time.example.org
aic_host=192.0.2.10
aic_port=42719
aic_client=aic-1
aic_user=cam-1
aic_pass=aicpass
autosleep=1
awake_s=300
confirm=1
EOF
}
solar_run() {
  D=$1
  printf '#!/bin/sh\nwhile :; do sleep 1; done\n' > "$T"/hbfeed; chmod 755 "$T"/hbfeed
  "$T"/hbfeed & HB=$!; sleep 0.2
  INST_MTD=$D/mtd INST_DEV=$D/dev INST_DROP=/dev/null INST_CARD=$D/card sh "$D"/inst/scripts/install-solar.sh "$D"/inst > "$D"/out.log 2>&1
  rc=$?; kill $HB 2>/dev/null; return $rc
}

D=$T/solar1; solar_setup "$D" good
if solar_run "$D"; then ok "solar: install exits 0"; else bad "solar: install exits 0"; cat "$D"/out.log; fi
K=$D/card/openlsc
check "solar: backup complete" "[ -f $D/card/backup/solar-0200005e1001/MD5SUMS ]"
check "solar: APP2 written" "cmp -s $D/dev/mtdblock6 $D/card/installer/payload/solar/app2-candidate.img"
check "solar: wifi.env" "[ \"\$(cat $K/wifi.env)\" = \"\$(printf 'SSID=IoT\nPASS=secret123')\" ]"
check "solar: mqtt.env" "awk '/^MQTT_HOST=broker.example.org$/{a=1} /^MQTT_PORT=42720$/{b=1} /^MQTT_USER=cam-1$/{c=1} /^MQTT_PASS=mqttpass$/{d=1} END{exit !(a&&b&&c&&d)}' $K/mqtt.env"
check "solar: aic-mqtt.conf 5 lines" "[ \"\$(cat $K/aic-mqtt.conf)\" = \"\$(printf '192.0.2.10\n42719\naic-1\ncam-1\naicpass')\" ]"
check "solar: power.conf" "[ \"\$(cat $K/power.conf)\" = \"\$(printf 'autosleep=1\nawake_s=300\nevent_s=60')\" ]"
check "solar: no relay files" "[ ! -e $K/relay ]"
check "solar: ntp.conf" "[ \"\$(cat $K/ntp.conf)\" = server=time.example.org ]"
check "solar: disarmed" "[ ! -e $D/card/test_shell/go ] && [ -e $D/card/test_shell/.go.installer-done ]"
check "solar: no secret in the log" "! awk '/secret123|mqttpass|aicpass/{f=1} END{exit !f}' $D/out.log $D/card/installer/log/solar.log"

D=$T/solar2; solar_setup "$D" good; sed -i 's/^battery=80/battery=20/' "$D"/inst/info; app=$(md5of "$D"/dev/mtdblock6)
if solar_run "$D"; then bad "solar: low battery refused"; else ok "solar: low battery refused"; fi
check "solar: flash untouched on low battery" "[ \"\$(md5of $D/dev/mtdblock6)\" = $app ]"

D=$T/solar3; solar_setup "$D" good; sed -i 's/^mode=stock/mode=ours/' "$D"/inst/info; app=$(md5of "$D"/dev/mtdblock6)
if solar_run "$D"; then ok "solar ours: settings only"; else bad "solar ours: settings only"; cat "$D"/out.log; fi
check "solar ours: APP2 untouched, no backup" "[ \"\$(md5of $D/dev/mtdblock6)\" = $app ] && [ ! -d $D/card/backup ] && [ -f $D/card/openlsc/wifi.env ]"

# an Akam image on the solar camera reads akam/ on the card (solar-start.sh writes carddir=akam)
D=$T/solar4; solar_setup "$D" good; sed -i 's/^mode=stock/mode=ours/' "$D"/inst/info; echo carddir=akam >> "$D"/inst/info
if solar_run "$D"; then ok "solar Akam image: settings only"; else bad "solar Akam image: settings only"; cat "$D"/out.log; fi
check "solar Akam image: settings in akam/" "[ -f $D/card/akam/wifi.env ] && [ ! -e $D/card/openlsc ]"

rm -rf "$T"
if [ $fails -eq 0 ]; then echo "script tests: ok"; else echo "script tests: $fails failure(s)"; exit 1; fi
