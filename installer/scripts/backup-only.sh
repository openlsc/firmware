#!/bin/sh
# backup-only.sh DIR: run by setupd for POST /api/backup. Copies the whole flash to the card (every partition read
# twice and compared) plus INFO.txt with what is needed to study an unknown firmware. Writes nothing to the camera
# and does not restart it.
DIR=$1
model=$(awk -F= '$1 == "model" { print $2; exit }' "$DIR"/info 2>/dev/null)
case $model in indoor) CARD=${INST_CARD:-/tmp/sd} ;; *) CARD=${INST_CARD:-/tmp/sdcard} ;; esac
mkdir -p "$CARD"/installer/log
CARDLOG=$CARD/installer/log/${model:-camera}.log
# shellcheck source=installer/scripts/lib.sh
. "$DIR"/scripts/lib.sh
mac=$(kv "$DIR"/info mac)

step "1/2 collecting the camera's facts"
B=$(backup_dir "$CARD" "${model:-camera}" "$mac")
backup_info "$B" "flash backup made by the installer card (backup only, nothing written)"
log "camera: $model $mac, $(kv "$DIR"/info firmware)"

step "2/2 backing up the whole flash to the card (read twice)"
backup_flash "$B"
log "backup complete: ${B#"$CARD"/} ($(awk 'END { print NR }' "$B/MD5SUMS") partitions)"
log "done. Nothing was written to the camera. Power it off and take the card out."
exit 0
