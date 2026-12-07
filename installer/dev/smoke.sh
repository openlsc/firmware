#!/bin/sh
# smoke.sh "SETUPD COMMAND": starts setupd on a fake install dir and drives its API with busybox wget.
set -eu
CMD=$1
D=$(mktemp -d)
cat > "$D/info" <<EOF
model=indoor
mac=02:00:00:5e:10:02
mode=stock
firmware=stock
features=wifi,hostname,mqtt,ntp,rtsp,md,person
EOF
printf 'Home\t-40\nNeighbour\t-80\n' > "$D/scan"
cat > "$D/install.sh" <<'EOF'
echo "step 1/1: pretend"
grep -q '^wifi_ssid=Home$' "$1/answers" && echo answers-ok
exit 0
EOF
$CMD -d "$D" -p 18080 &
PID=$!
trap 'kill $PID 2>/dev/null; rm -rf "$D"' EXIT
i=0; until wget -qO- http://127.0.0.1:18080/api/info > "$D/out.json" 2>/dev/null; do i=$((i+1)); [ $i -lt 50 ] || exit 1; sleep 0.2; done
{ grep -q '"model":"indoor"' "$D/out.json" && grep -q '"ssid":"Neighbour"' "$D/out.json"; } || { cat "$D/out.json"; exit 1; }
wget -qO- http://127.0.0.1:18080/ | grep -q '<title>Camera setup</title>'
# rejected: no confirm
if wget -qO- --post-data 'wifi_ssid=Home' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18080/api/install 2>/dev/null; then echo "accepted without confirm"; exit 1; fi
wget -qO- --post-data 'wifi_ssid=Home&wifi_pass=secret123&rtsp_user=viewer&rtsp_pass=longpassword&md_enabled=0&confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18080/api/install | grep -q started
i=0; until wget -qO- http://127.0.0.1:18080/api/status | grep -q '"exit":0'; do i=$((i+1)); [ $i -lt 50 ] || exit 1; sleep 0.2; done
wget -qO- http://127.0.0.1:18080/api/status | grep -q answers-ok
# a second install is refused
if wget -qO- --post-data 'wifi_ssid=Home&confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18080/api/install 2>/dev/null; then echo "second install accepted"; exit 1; fi
# backup job on a second instance (blocked firmware): needs confirm, runs backup.sh, reports job=backup
D2=$(mktemp -d)
printf 'model=indoor\nmac=02:00:00:5e:10:03\nmode=blocked\nfirmware=unknown\nfeatures=wifi\n' > "$D2/info"
printf 'echo backup-ran\nexit 0\n' > "$D2/backup.sh"
$CMD -d "$D2" -p 18081 &
PID2=$!
trap 'kill $PID $PID2 2>/dev/null; rm -rf "$D" "$D2"' EXIT
i=0; until wget -qO- http://127.0.0.1:18081/api/info > /dev/null 2>&1; do i=$((i+1)); [ $i -lt 50 ] || exit 1; sleep 0.2; done
# no install.sh in the directory (backup card, unknown firmware): the install is refused, nothing starts
if wget -qO- --post-data 'confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18081/api/install 2>/dev/null; then echo "install accepted without install.sh"; exit 1; fi
# no restore.sh (the facts offer no restore): refused, nothing starts
if wget -qO- --post-data 'confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18081/api/restore 2>/dev/null; then echo "restore accepted without restore.sh"; exit 1; fi
wget -qO- http://127.0.0.1:18081/api/status | grep -q '"started":false'
if wget -qO- --post-data 'x=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18081/api/backup 2>/dev/null; then echo "backup without confirm"; exit 1; fi
wget -qO- --post-data 'confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18081/api/backup | grep -q started
i=0; until wget -qO- http://127.0.0.1:18081/api/status | grep -q '"exit":0'; do i=$((i+1)); [ $i -lt 50 ] || exit 1; sleep 0.2; done
wget -qO- http://127.0.0.1:18081/api/status | grep -q '"job":"backup"' && wget -qO- http://127.0.0.1:18081/api/status | grep -q backup-ran
wget -qO- http://127.0.0.1:18081/api/info | grep -q '"job":"backup"'
if wget -qO- --post-data 'confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18081/api/backup 2>/dev/null; then echo "second job accepted"; exit 1; fi
# restore job on a third instance (OpenLSC running, a backup of this camera on the card): confirm, restore.sh, job=restore
D3=$(mktemp -d)
printf 'model=indoor\nmac=02:00:00:5e:10:04\ncard=restore\nrunning=ours\nmode=blocked\nfirmware=OpenLSC\nfeatures=\nrestore=indoor-0200005e1004\n' > "$D3/info"
printf 'echo restore-ran\nexit 0\n' > "$D3/restore.sh"
printf 'echo backup-ran\nexit 0\n' > "$D3/backup.sh"
$CMD -d "$D3" -p 18082 &
PID3=$!
trap 'kill $PID $PID2 $PID3 2>/dev/null; rm -rf "$D" "$D2" "$D3"' EXIT
i=0; until wget -qO- http://127.0.0.1:18082/api/info > /dev/null 2>&1; do i=$((i+1)); [ $i -lt 50 ] || exit 1; sleep 0.2; done
wget -qO- http://127.0.0.1:18082/api/info | grep -q '"restore":"indoor-0200005e1004"'
if wget -qO- --post-data 'x=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18082/api/restore 2>/dev/null; then echo "restore without confirm"; exit 1; fi
wget -qO- --post-data 'confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18082/api/restore | grep -q started
i=0; until wget -qO- http://127.0.0.1:18082/api/status | grep -q '"exit":0'; do i=$((i+1)); [ $i -lt 50 ] || exit 1; sleep 0.2; done
wget -qO- http://127.0.0.1:18082/api/status | grep -q '"job":"restore"' && wget -qO- http://127.0.0.1:18082/api/status | grep -q restore-ran
if wget -qO- --post-data 'confirm=1' --header 'Content-Type: application/x-www-form-urlencoded' http://127.0.0.1:18082/api/backup 2>/dev/null; then echo "second job accepted"; exit 1; fi
echo "smoke ok: $CMD"
