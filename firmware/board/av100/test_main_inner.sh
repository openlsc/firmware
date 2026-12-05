# shellcheck shell=sh
# shellcheck disable=SC2016 # expect evals its single-quoted checks later: the $ is for that eval
# Inner half of test_main_sh.sh; runs as root inside a throwaway busybox container.
set -u
# shellcheck source=firmware/board/av100/test_stock_env.sh
. /t/test_stock_env.sh
fail=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }
expect() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

setup() {   # $1: mount behaviour (ok | fail-once | fail)
  # shellcheck disable=SC2114 # a throwaway container: /mnt is the fake card mount point
  rm -rf /etc/config/akam /tmp/sdcard /var/log/akam.log /tmp/ak.log /tmp/rescue.log /tmp/mnt.state /mnt
  mkdir -p /sbin /usr/bin /usr/share/akam /etc/akam /mnt /tmp/sdcard/akam /var/log /usr/modules
  echo "$1" > /tmp/mnt.state
  : > /usr/share/akam/erased-128k; : > /mnt/216-15fps-mo.conf
  # mount: jffs2 on mtdblock8 per /tmp/mnt.state; everything else is a no-op
  cat > /bin/mount <<'EOF'
#!/bin/sh
case "$*" in *jffs2*)
  s=$(cat /tmp/mnt.state)
  case $s in ok) exit 0;; fail-once) echo ok > /tmp/mnt.state; exit 1;; *) exit 1;; esac;;
esac
exit 0
EOF
  printf '#!/bin/sh\nexit 0\n' > /sbin/insmod
  for c in syslogd klogd; do printf '#!/bin/sh\nexit 0\n' > /sbin/$c; done
  printf '#!/bin/sh\nwhile :; do sleep 1; done\n' > /usr/bin/hbfeed
  cat > /usr/bin/osl <<'EOF'
#!/bin/sh
# GET_MAC goes to its own record so the 0x18/0x62 checks keep reading /tmp/osl.args
if [ "$2" = 25 ]; then echo "$@" >> /tmp/osl25.args; echo "tx cmd 0x25 len 0"; sleep 1; [ -f /tmp/mac.fix ] && echo 02:00:00:5E:10:01 > /tmp/mac.now; exit 0; fi
echo "$@" > /tmp/osl.args
EOF
  printf '#!/bin/sh\necho "$@" >> /tmp/ifconfig.args\n[ "$1" = iot0 ] && echo "iot0      Link encap:Ethernet  HWaddr $(cat /tmp/mac.now 2>/dev/null || echo 88:00:33:77:69:FF)"\nexit 0\n' > /tmp/ifconfig.stub
  rm -f /bin/ifconfig /sbin/ifconfig; cp /tmp/ifconfig.stub /sbin/ifconfig; chmod 755 /sbin/ifconfig
  rm -f /tmp/osl25.args /tmp/mac.now /tmp/mac.fix /tmp/ifconfig.args /tmp/akam.getmac
  printf '#!/bin/sh\necho "[power] wake timer"\nsleep 30\n' > /usr/bin/ak_rtsp
  chmod 755 /bin/mount /sbin/insmod /sbin/syslogd /sbin/klogd /usr/bin/hbfeed /usr/bin/osl /usr/bin/ak_rtsp
  rm -f /tmp/osl.args /tmp/akam.hold /tmp/relay.args /tmp/relay.log
  printf '#!/bin/sh\necho "$@" >> /tmp/relay.args\necho "[relay] stub"\nsleep 30\n' > /usr/bin/camera-relay; chmod 755 /usr/bin/camera-relay
  # /tmp/sdcard must look mounted in /proc/mounts: a tmpfs there does that
  mount -t tmpfs none /tmp/sdcard 2>/dev/null || true
  mkdir -p /tmp/sdcard/akam
}
run() { ( cd / && AKAM_HOLD_S=${HOLD:-180} timeout 20 sh /t/overlay/bin/main.sh > /dev/null 2>&1 ); sleep "${WAIT:-2}"; }
# shellcheck disable=SC2046 # one positional parameter per frame byte
frame_ok() { set -- $(cat /tmp/osl.args 2>/dev/null); [ $# -eq 68 ] && [ "$1 $2 $3 $4 $5 $6 $7 $8" = "778 18 2c 01 61 6b 61 6d" ]; }
# main.sh's own subshells go first: the one that waits for ak_rtsp would otherwise log "ak_rtsp exit" and start a
# fallback sleep when its ak_rtsp is killed here, sometimes into the next case's fresh log.
cleanup() {
  for pat in 'main[.]sh' 'hbfeed|ak_rtsp|camera-relay|while true|rescue'; do
    for p in $(ps -o pid,args | awk -v pat="$pat" '$0 ~ pat && !/awk/{print $1}'); do kill -9 "$p" 2>/dev/null; done
  done
}

# 1. First boot: provisioning, allowed rescue, counter reset
setup ok
printf 'SSID="My Net"\nPASS=\x27p@ss word\x27\n' > /tmp/sdcard/akam/wifi.env
printf 'MQTT_HOST=broker.lan\nMQTT_PORT=42720\nMQTT_USER=cam-x\nMQTT_PASS=s3cr=t\n' > /tmp/sdcard/akam/mqtt.env
printf 'autosleep=0\n' > /tmp/sdcard/akam/power.conf
printf '192.0.2.1\n42719\naic-x\nu\np' > /tmp/sdcard/akam/aic-mqtt.conf; chmod 755 /tmp/sdcard/akam/aic-mqtt.conf
printf '#!/bin/sh\n: > /tmp/rescued\n' > /tmp/sdcard/akam/rescue.sh     # an allowed rescue script
md5sum /tmp/sdcard/akam/rescue.sh | awk '{print $1"  test-rescue.sh"}' > /etc/akam/rescue.md5
mkdir -p /etc/config/akam; printf 'x' > /etc/config/akam/tuya_user.db
run
# shellcheck disable=SC2034 # used by the expect checks
A=/etc/config/akam
expect "wifi converted, quotes stripped" '[ "$(cat $A/wifi)" = "$(printf "ssid=My Net\npass=p@ss word")" ]'
expect "mqtt converted" 'awk "/^host=broker.lan$/{h=1} /^port=42720$/{p=1} /^user=cam-x$/{u=1} /^base_topic=cam-x$/{b=1} END{exit !(h&&p&&u&&b)}" $A/mqtt'
expect "mqtt_pass keeps = and has no newline" '[ "$(cat $A/mqtt_pass)" = "s3cr=t" ] && [ $(wc -c < $A/mqtt_pass) -eq 6 ]'
expect "power copied" '[ "$(cat $A/power)" = "autosleep=0" ]'
expect "card files renamed" '[ -f /tmp/sdcard/akam/wifi.env.imported ] && [ ! -f /tmp/sdcard/akam/wifi.env ] && [ -f /tmp/sdcard/akam/mqtt.env.imported ]'
expect "tuya db removed" '[ ! -f $A/tuya_user.db ]'
expect "rescue ran" 'awk "/rescue: running/{f=1} END{exit !f}" /var/log/akam.log'
expect "ak_rtsp launched" 'awk "/ak_rtsp launched/{f=1} END{exit !f}" /var/log/akam.log'
expect "short-boot counter reset" '[ "$(cat $A/.short_boots)" = 0 ]'
expect "no secret in the log" '! awk "/s3cr=t|p@ss/{f=1} END{exit !f}" /var/log/akam.log'
expect "aic_mqtt is mode 0600 (ak_rtsp rejects anything else)" '[ "$(ls -l $A/aic_mqtt | cut -c1-10)" = "-rw-------" ]'
expect "settings private" '[ "$(ls -l $A/mqtt_pass | cut -c1-10)" = "-rw-------" ]'
cleanup

# 2. Disallowed rescue script is ignored; mqtt.env without host is not imported
setup ok
echo 'echo pwned > /tmp/pwned' > /tmp/sdcard/akam/rescue.sh
printf 'MQTT_USER=u\nMQTT_PASS=p\n' > /tmp/sdcard/akam/mqtt.env
run
expect "disallowed rescue ignored" 'awk "/not allowed, ignored/{f=1} END{exit !f}" /var/log/akam.log && [ ! -f /tmp/pwned ]'
expect "mqtt.env without host kept on card" '[ -f /tmp/sdcard/akam/mqtt.env ] && [ ! -f /etc/config/akam/mqtt ]'
expect "default power written" '[ "$(head -1 /etc/config/akam/power)" = "autosleep=1" ]'
cleanup

# 3. CONFIG that does not mount is erased once, then mounted
setup fail-once
run
expect "erase fallback" 'awk "/erasing mtdblock8/{e=1} /mounted after erase/{m=1} END{exit !(e&&m)}" /var/log/akam.log'
cleanup

# 4. Safe mode after 4 short boots: no ak_rtsp; the 5th short boot retries
setup ok
mkdir -p /etc/config/akam; echo 4 > /etc/config/akam/.short_boots
run
expect "safe mode skips ak_rtsp" 'awk "/safe mode: heartbeat only/{s=1} /ak_rtsp launched/{l=1} END{exit !(s&&!l)}" /var/log/akam.log'
expect "counter kept counting" '[ "$(cat /etc/config/akam/.short_boots)" = 5 ]'
expect "safe mode does not sleep before the window ends" '[ ! -f /tmp/osl.args ]'
cleanup
setup ok
mkdir -p /etc/config/akam; echo 6 > /etc/config/akam/.short_boots
HOLD=2 WAIT=5 run
expect "safe mode ends in a deep-sleep request" 'frame_ok && awk "/safe mode: deep sleep after/{f=1} END{exit !f}" /var/log/akam.log'
expect "heartbeat stopped before the sleep request" '[ -z "$(ps -o args | awk "/hbfeed/ && !/awk/")" ]'
cleanup
setup ok
mkdir -p /etc/config/akam; echo 6 > /etc/config/akam/.short_boots; touch /tmp/akam.hold
HOLD=1 WAIT=5 run
expect "akam.hold extends the rescue window" '[ ! -f /tmp/osl.args ]'
cleanup
# ak_rtsp exiting must not leave hbfeed running for ever either
setup ok
printf '#!/bin/sh\nexit 3\n' > /usr/bin/ak_rtsp
HOLD=2 WAIT=6 run
expect "ak_rtsp exit ends in a deep-sleep request" 'frame_ok && awk "/after ak_rtsp exit: deep sleep after/{f=1} END{exit !f}" /var/log/akam.log'
cleanup
setup ok
mkdir -p /etc/config/akam; echo 5 > /etc/config/akam/.short_boots
run
expect "5th short boot retries ak_rtsp" 'awk "/ak_rtsp launched/{f=1} END{exit !f}" /var/log/akam.log'
cleanup

# 5. Wi-Fi file with shell code is parsed, not run
setup ok
printf 'SSID=$(touch /tmp/ran)\nPASS=x\n' > /tmp/sdcard/akam/wifi.env
run
expect "wifi.env not executed" '[ ! -f /tmp/ran ] && awk "NR==1" /etc/config/akam/wifi | awk "/touch/{f=1} END{exit !f}"'
cleanup

# 6. Rehearsal: CONFIG never mounted or erased, card files kept, settings in the payload's directory
setup fail
cat > /bin/mount <<'EOF'
#!/bin/sh
echo "$*" >> /tmp/mount.calls
exit 1
EOF
chmod 755 /bin/mount; rm -f /tmp/mount.calls
printf 'SSID=net\nPASS=pw\n' > /tmp/sdcard/akam/wifi.env
( cd / && AKAM_REHEARSAL=1 timeout 20 sh /t/overlay/bin/main.sh > /dev/null 2>&1 ); sleep 2
expect "rehearsal never mounts or erases CONFIG" '! awk "/jffs2|mtdblock8/{f=1} END{exit !f}" /tmp/mount.calls 2>/dev/null && ! awk "/erasing/{f=1} END{exit !f}" /var/log/akam.log'
expect "rehearsal keeps card files" '[ -f /tmp/sdcard/akam/wifi.env ] && [ -f /etc/config/akam/wifi ]'
cleanup

# 7. A requested reboot: no heartbeat restart and no fallback sleep after ak_rtsp stops
setup ok
printf '#!/bin/sh\nsleep 3\nexit 9\n' > /usr/bin/ak_rtsp
( cd / && AKAM_HOLD_S=1 timeout 20 sh /t/overlay/bin/main.sh > /dev/null 2>&1 ) &
sleep 1; touch /tmp/akam.reboot; sleep 6
expect "reboot flag stops the hbfeed restart" '! awk "/heartbeat back to hbfeed/{f=1} END{exit !f}" /var/log/akam.log && [ ! -f /tmp/osl.args ]'
rm -f /tmp/akam.reboot
cleanup

# 8. Network handover: once ak_rtsp reports the network, 0x62 01 goes out on netlink port 779 and a bench card
#    gets the network state before and after
setup ok
mkdir -p /tmp/sdcard/akam/logs
printf '#!/bin/sh\necho "[power] iot0 192.0.2.2/255.255.255.0 gw 192.0.2.1"\necho "[power] network up 0.1 s after the connect"\nsleep 30\n' > /usr/bin/ak_rtsp
WAIT=9 run   # GET_MAC takes 6 s here (3 tries, iot0 keeps the default) and 0x62 waits for it
expect "0x62 01 sent on port 779 after the network line" '[ "$(cat /tmp/osl.args 2>/dev/null)" = "779 62 01" ] && awk "/0x62 01 sent/{f=1} END{exit !f}" /var/log/akam.log'
expect "0x62 waits for GET_MAC (one netlink port)" 'awk "/iot0 MAC/{m=NR} /0x62 01 sent/{s=NR} END{exit !(m && s > m)}" /var/log/akam.log && ! grep -q "Address already in use" /var/log/akam.log'
expect "network state recorded on a bench card" 'awk "/== network up/{n=1} /network up 0.1 s/{l=1} END{exit !(n&&l)}" /tmp/sdcard/akam/logs/net.log'
cleanup

# 9. iot0 MAC: GET_MAC (0x25, no data) from port 779 until iot0 leaves the driver default, at most 3 times
setup ok
: > /tmp/mac.fix
WAIT=4 run
expect "GET_MAC sent once when the reply fixes iot0" '[ "$(cat /tmp/osl25.args 2>/dev/null)" = "779 25" ]'
expect "fixed MAC logged" 'awk "/iot0 MAC 02:00:00:5E:10:01 after GET_MAC x1 \(ok\)/{f=1} END{exit !f}" /var/log/akam.log'
cleanup
setup ok
WAIT=8 run
expect "GET_MAC tried 3 times while iot0 keeps the default" '[ "$(awk "END{print NR}" /tmp/osl25.args 2>/dev/null)" = 3 ]'
expect "default MAC logged as still default" 'awk "/iot0 MAC 88:00:33:77:69:FF after GET_MAC x3 \(still default\)/{f=1} END{exit !f}" /var/log/akam.log'
expect "iot0 only read, never reconfigured" 'grep -qx iot0 /tmp/ifconfig.args && ! grep -q "^iot0 " /tmp/ifconfig.args'
cleanup

# 10. A changed image clears the audio-out crash guard once; the same image keeps it
setup ok
mkdir -p /etc/config/akam; echo "ak_rtsp sha256 new" > /etc/akam/image; echo "ak_rtsp sha256 old" > /etc/config/akam/image.seen
: > /etc/config/akam/audio_out.trying
run
expect "new image clears the guard" '[ ! -f /etc/config/akam/audio_out.trying ] && [ "$(cat /etc/config/akam/image.seen)" = "ak_rtsp sha256 new" ]'
cleanup
setup ok
mkdir -p /etc/config/akam; echo "ak_rtsp sha256 new" > /etc/akam/image; echo "ak_rtsp sha256 new" > /etc/config/akam/image.seen
: > /etc/config/akam/audio_out.trying
run
expect "same image keeps the guard" '[ -f /etc/config/akam/audio_out.trying ]'
rm -f /etc/akam/image
cleanup

# 11. Camera relay and NTP: imported once from the card, the key private, the client started after the network line
setup ok
mkdir -p /tmp/sdcard/akam/relay /tmp/sdcard/akam/logs
for f in ca.pem cert.pem key.pem; do echo "pem $f" > /tmp/sdcard/akam/relay/$f; done
echo 192.0.2.7:443 > /tmp/sdcard/akam/relay/address; echo abcd > /tmp/sdcard/akam/relay/time-key; echo junk > /tmp/sdcard/akam/relay/camera-relay
echo relay.example.org > /tmp/sdcard/akam/relay/server-name
printf 'server=192.0.2.1\nserver=bad name; rm -rf /\n# note\n' > /tmp/sdcard/akam/ntp.conf
printf '#!/bin/sh\necho "[power] network up 0.1 s after the connect"\nsleep 30\n' > /usr/bin/ak_rtsp
WAIT=4 run
R=/etc/config/akam/relay
expect "relay identity imported, nothing else" '[ "$(cat $R/key.pem)" = "pem key.pem" ] && [ -f $R/ca.pem ] && [ -f $R/cert.pem ] && [ "$(cat $R/server-name)" = relay.example.org ] && [ ! -e $R/camera-relay ]'
expect "relay files private" '[ "$(ls -l $R/key.pem | cut -c1-10)" = "-rw-------" ]'
expect "relay directory renamed on the card" '[ -d /tmp/sdcard/akam/relay.imported ] && [ ! -e /tmp/sdcard/akam/relay ]'
expect "ntp: only valid server lines kept" '[ "$(cat /etc/config/akam/ntp)" = "server=192.0.2.1" ] && [ -f /tmp/sdcard/akam/ntp.conf.imported ]'
expect "relay started with the imported identity" '[ "$(cat /tmp/relay.args 2>/dev/null)" = "camera -address 192.0.2.7:443 -server-name relay.example.org -time-key-sha256 abcd -ca $R/ca.pem -cert $R/cert.pem -key $R/key.pem" ]'
expect "relay log mirrored on a bench card" 'sleep 4; grep -q "relay. stub" /tmp/sdcard/akam/logs/relay.log'
expect "no key material in the log" '! grep -q "pem key" /var/log/akam.log'
cleanup
# renewed certificates in the image: replace the two public files once, never the key; a later card import wins
setup ok
mkdir -p $R /etc/akam/relay; for f in ca.pem cert.pem key.pem; do echo "old $f" > $R/$f; done
echo "new ca" > /etc/akam/relay/ca.pem; echo "new cert" > /etc/akam/relay/cert.pem
run
expect "image certificates replace the camera's, key kept" '[ "$(cat $R/cert.pem)" = "new cert" ] && [ "$(cat $R/ca.pem)" = "new ca" ] && [ "$(cat $R/key.pem)" = "old key.pem" ] && grep -q "replaced by the image" /var/log/akam.log'
expect "replaced files private" '[ "$(ls -l $R/cert.pem | cut -c1-10)" = "-rw-------" ]'
cleanup
setup ok
mkdir -p /tmp/sdcard/akam/relay; for f in ca.pem cert.pem key.pem; do echo "card $f" > /tmp/sdcard/akam/relay/$f; done
run
expect "a card import wins over the same image's certificates" '[ "$(cat $R/cert.pem)" = "card cert.pem" ] && ! grep -q "replaced by the image" /var/log/akam.log'
cleanup; rm -f /var/log/akam.log          # the next boot of the same camera: no setup, CONFIG is kept
run
expect "and stays on the next boot" '[ "$(cat $R/cert.pem)" = "card cert.pem" ] && ! grep -q "replaced by the image" /var/log/akam.log'
cleanup
setup ok
mkdir -p $R; for f in ca.pem cert.pem key.pem; do echo "old $f" > $R/$f; done; echo "newer cert" > /etc/akam/relay/cert.pem
run
expect "a different pair in a later image is applied again" '[ "$(cat $R/cert.pem)" = "newer cert" ]'
cleanup
setup ok
run
expect "no key in CONFIG: image certificates are not installed alone" '[ ! -e $R/cert.pem ]'
rm -rf /etc/akam/relay
cleanup
# no built-in relay: an identity in CONFIG without an address (or with one that is not HOST:PORT) starts nothing
setup ok
mkdir -p $R; for f in ca.pem cert.pem key.pem; do echo x > $R/$f; done
printf '#!/bin/sh\necho "[power] network up 0.1 s after the connect"\nsleep 30\n' > /usr/bin/ak_rtsp
WAIT=4 run
expect "identity without an address: no client" '[ ! -f /tmp/relay.args ] && grep -q "camera relay: no relay address" /var/log/akam.log'
cleanup
for bad in relay.example.org relay.example.org: :443 "-x:1" "relay;reboot:443"; do
  setup ok
  mkdir -p $R; for f in ca.pem cert.pem key.pem; do echo x > $R/$f; done; echo "$bad" > $R/address
  printf '#!/bin/sh\necho "[power] network up 0.1 s after the connect"\nsleep 30\n' > /usr/bin/ak_rtsp
  WAIT=3 run
  expect "address '$bad' (not HOST:PORT): no client" '[ ! -f /tmp/relay.args ] && grep -q "camera relay: no relay address" /var/log/akam.log'
  cleanup
done
# second boot: identity and address kept from CONFIG; no time-key or server-name: neither option is passed
setup ok
mkdir -p $R; for f in ca.pem cert.pem key.pem; do echo x > $R/$f; done; echo relay.example.org:8443 > $R/address
printf '#!/bin/sh\necho "[power] network up 0.1 s after the connect"\nsleep 30\n' > /usr/bin/ak_rtsp
WAIT=4 run
expect "identity with an address: the client gets -address" '[ "$(head -n 1 /tmp/relay.args 2>/dev/null)" = "camera -address relay.example.org:8443 -ca $R/ca.pem -cert $R/cert.pem -key $R/key.pem" ]'
cleanup
# a server-name or time-key that could be read as an option is dropped, the client still starts
setup ok
mkdir -p $R; for f in ca.pem cert.pem key.pem; do echo x > $R/$f; done; echo 192.0.2.7:443 > $R/address
echo "-key" > $R/server-name; echo "zz" > $R/time-key
printf '#!/bin/sh\necho "[power] network up 0.1 s after the connect"\nsleep 30\n' > /usr/bin/ak_rtsp
WAIT=4 run
expect "bad server-name and time-key dropped" '[ "$(head -n 1 /tmp/relay.args 2>/dev/null)" = "camera -address 192.0.2.7:443 -ca $R/ca.pem -cert $R/cert.pem -key $R/key.pem" ]'
cleanup
setup ok
mkdir -p /tmp/sdcard/akam/relay; echo x > /tmp/sdcard/akam/relay/ca.pem
WAIT=3 run
expect "incomplete bundle: not imported, relay not started" '[ ! -e /etc/config/akam/relay ] && [ -d /tmp/sdcard/akam/relay ] && [ ! -f /tmp/relay.args ] && grep -q "camera relay: no identity" /var/log/akam.log'
cleanup

if [ $fail = 0 ]; then echo "all main.sh tests passed"; else echo "main.sh tests FAILED"; exit 1; fi
