#!/bin/sh
# make-card.sh: one command for owners of the indoor camera (LSC Smart Indoor 1080p, 3215672.3 and .2). Builds a
# microSD card image; every build step runs in a container (podman or docker), so it works the same on macOS, on
# Linux and on Windows inside WSL2. Guide: docs/guide/indoor-camera.md.
#
#   installer/make-card.sh backup                 backup card   -> installer/out/openlsc-backup-card.img.xz (+ .sha256)
#   installer/make-card.sh install BACKUP_DIR     install card  -> installer/out/openlsc-install-card.img.xz
#   installer/make-card.sh restore BACKUP_DIR     restore card  -> installer/out/openlsc-restore-card.img.xz
#   installer/make-card.sh update BACKUP_DIR      update card   -> installer/out/openlsc-update-card.img.xz
#
# BACKUP_DIR is the folder the backup card wrote (backup/indoor-<mac>/ on the card, copied to the computer). install
# also takes a UART backup (mtdblock0.bin ... mtdblock7.bin); restore needs the card's backup (MD5SUMS, the MAC).
# The restore card holds the camera's original firmware (APP) only, which the camera's boot loader writes back at
# power-on (docs/manual/flash-and-restore.md); the backup folder itself is not put on the card.
# The update card is built like the install card (the firmware from the backup), but carries only that image for the
# same boot loader path: for a camera that already runs OpenLSC, settings kept, no setup page.
# install checks the backup, builds the firmware from it (tools/build/bootstrap.sh when needed, make,
# firmware/board/av130/build_firmware.sh), the installer programs when missing or older than their sources
# (installer/dev/container-build.sh, installer/hostapd/build.sh), then the card (installer/build-card.py).
#
# Options:  --i-understand-untested   install, update: build for a stock firmware OpenLSC is not validated on (the .2)
#           --ota-pub FILE            install, update: YOUR network update public key (openlsc-sign keygen) in the
#                                     firmware. Without it the camera takes no network update, only update cards.
#                                     A file named .key, or one only you can read, is refused as the secret key.
# Environment:
#   OPENLSC_OTA_PUB      the same as --ota-pub FILE (install, update): set it once, so that an update card does not
#                        leave the key out by mistake. --ota-pub wins. sign_image.sh reads it too.
#   CONTAINER            podman or docker (default: podman when installed, else docker)
#   OPENLSC_DEV_IMAGE    the build image (default openlsc-dev, built from tools/ci/dev.Containerfile when missing)
#   OPENLSC_TEST_INDOOR_STOCK  tests only: a file accepted as one more stock APP (tests/make_card_test.sh)
# Exit status: 0 card built, 2 wrong command line, 3 no container engine or it is not running, 4 a problem with the
# backup folder, 5 a build step failed (its log is in installer/out/logs/).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
OUT=$HERE/out
LOGS=$OUT/logs
IMAGE=${OPENLSC_DEV_IMAGE:-openlsc-dev}

say() { printf '%s\n' "$*"; }
# fail STATUS LINE...: the problem and what to do, in plain words, then exit STATUS.
fail() {
  _st=$1; shift
  say "" >&2
  say "PROBLEM: $1" >&2; shift
  for _l in "$@"; do say "  $_l" >&2; done
  exit "$_st"
}
usage() {
  say "usage: installer/make-card.sh backup" >&2
  say "       installer/make-card.sh install BACKUP_FOLDER [--i-understand-untested] [--ota-pub FILE]" >&2
  say "       installer/make-card.sh restore BACKUP_FOLDER" >&2
  say "       installer/make-card.sh update BACKUP_FOLDER [--i-understand-untested] [--ota-pub FILE]" >&2
  say "Guide: docs/guide/indoor-camera.md" >&2
  exit 2
}

# ---------------------------------------------------------------- command line
[ $# -ge 1 ] || usage
KIND=$1; shift
BACKUP=; UNTESTED=; OTA_PUB=
case $KIND in install | update) OTA_PUB=${OPENLSC_OTA_PUB:-} ;; esac
case $KIND in
  backup) [ $# -eq 0 ] || usage ;;
  install | restore | update)
    [ $# -ge 1 ] || { say "make-card.sh $KIND needs the backup folder." >&2; usage; }
    BACKUP=$1; shift
    while [ $# -gt 0 ]; do
      case $1 in
        --i-understand-untested) [ "$KIND" != restore ] || usage; UNTESTED=--i-understand-untested ;;
        --ota-pub) [ "$KIND" != restore ] && [ $# -ge 2 ] || usage; OTA_PUB=$2; shift ;;
        *) usage ;;
      esac
      shift
    done ;;
  -h | --help) usage ;;
  *) say "unknown card kind: $KIND" >&2; usage ;;
esac

# ---------------------------------------------------------------- the network update key (public half only)
OTA_KEY=
if [ -n "$OTA_PUB" ]; then
  [ -f "$OTA_PUB" ] || fail 2 "the network update key $OTA_PUB was not found."
  # The secret key is 64 hex digits too. openlsc-sign keygen names it as you say (.key in the guide) and makes it
  # readable by you only (0600), the public key by everyone: those two signs tell them apart.
  OTA_MODE=$(stat -L -c %a "$OTA_PUB" 2>/dev/null || stat -L -f %Lp "$OTA_PUB" 2>/dev/null) || OTA_MODE=
  case "$OTA_PUB" in *.key) OTA_MODE=00 ;; esac
  case "$OTA_MODE" in
    '' | *00) fail 2 "$OTA_PUB looks like the SECRET key (its name ends in .key, or only you can read it)." \
      "Give the .pub file that openlsc-sign keygen wrote. The secret key must never go into a firmware." \
      "If this file is the public key: name it .pub and run chmod 644 on it." ;;
  esac
  OTA_KEY=$(head -n 1 "$OTA_PUB")
  { [ "$(wc -c <"$OTA_PUB" | tr -d ' ')" -le 65 ] && printf '%s\n' "$OTA_KEY" | grep -qxE '[0-9a-f]{64}'; } ||
    fail 2 "$OTA_PUB is not a public key (64 hex digits, as openlsc-sign keygen writes it)." \
      "Give the .pub file that openlsc-sign keygen wrote."
fi

# ---------------------------------------------------------------- the backup folder (on the computer, read only)
# md5_of FILE: its MD5 with whatever the computer has (md5sum: Linux, WSL; md5: macOS).
md5_of() {
  if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | awk '{ print $1 }'
  elif command -v md5 >/dev/null 2>&1; then md5 -q "$1"
  else openssl md5 -r "$1" | awk '{ print $1 }'; fi
}
# The stock APPs the cards accept: the digests pinned in build-card.py (one list for both).
KNOWN=$(awk -F'"' '/^INDOOR_STOCK_APP_MD5 = / { print $2 " 3" } /^INDOOR2_STOCK_APP_MD5 = / { print $2 " 2" } /^OUTDOOR_STOCK_APP_MD5 = / { print $2 " o" }' "$HERE/build-card.py")
if [ -n "${OPENLSC_TEST_INDOOR_STOCK:-}" ]; then KNOWN="$KNOWN
$(md5_of "$OPENLSC_TEST_INDOOR_STOCK") 3"; fi
BNAME=; APP=; NAMING=
if [ -n "$BACKUP" ]; then
  [ -d "$BACKUP" ] || fail 4 "the backup folder $BACKUP was not found." \
    "Give the folder that holds mtd7-APP.bin and MD5SUMS (it was in backup/ on the backup card)." \
    "Tip: type the command up to the space, then drag the folder from Finder or Explorer into the terminal window."
  BACKUP=$(cd "$BACKUP" && pwd)
  case $BACKUP in *:* | *,*) fail 4 "the path of the backup folder contains ':' or ','." "Move or rename the folder so that its path has neither, then try again." ;; esac
  BNAME=${BACKUP##*/}
  if [ -f "$BACKUP/mtd7-APP.bin" ]; then NAMING=card; APP=$BACKUP/mtd7-APP.bin
  elif [ -f "$BACKUP/mtdblock7.bin" ]; then NAMING=uart; APP=$BACKUP/mtdblock7.bin
  else fail 4 "$BACKUP is not a camera backup: it has no mtd7-APP.bin." "Give the folder the backup card wrote (backup/indoor-<letters and digits>/), not the folder above or below it."
  fi
  if [ "$NAMING" = card ]; then
    [ -f "$BACKUP/MD5SUMS" ] || fail 4 "the backup in $BACKUP is incomplete: it has no MD5SUMS." \
      "The camera writes MD5SUMS last. Run the backup card again and wait until the page says the backup is done."
    bad=
    while read -r sum name; do
      [ -n "$name" ] || continue
      [ -f "$BACKUP/$name" ] && [ "$(md5_of "$BACKUP/$name")" = "$sum" ] || bad="$bad $name"
    done < "$BACKUP/MD5SUMS"
    [ -z "$bad" ] || fail 4 "the backup in $BACKUP is damaged or incomplete:$bad." "Copy the folder from the card to the computer again (the card keeps it), then try again."
    [ "$(awk 'NF { n++ } END { print n + 0 }' "$BACKUP/MD5SUMS")" = 8 ] || fail 4 "the backup in $BACKUP does not have the 8 partitions of the indoor camera." "Is it the backup of an LSC Smart Indoor 1080p (3215672)?"
    model=$(awk -F= '$1 == "model" { print $2; exit }' "$BACKUP/INFO.txt" 2>/dev/null)
    [ -z "$model" ] || [ "$model" = indoor ] || fail 4 "$BACKUP is the backup of another camera model ($model)." "These cards are for the indoor camera (LSC 3215672) only."
  fi
  appmd5=$(md5_of "$APP")
  gen=$(printf '%s\n' "$KNOWN" | awk -v m="$appmd5" '$1 == m { print $2; exit }')
  [ -n "$gen" ] || fail 4 "the backup's firmware (APP) is not the original firmware of a supported camera." \
    "OpenLSC knows the LSC 3215672.3 (6.2802.78.158) and .2 (6.2802.61.133). Was the backup made on the original" \
    "firmware? A backup made after OpenLSC was installed cannot be used here."
  if [ "$KIND" = install ] && [ "$gen" = o ] && [ -z "$UNTESTED" ]; then
    fail 4 "this is the LSC 3225728 outdoor 2K: OpenLSC has not been tested on it yet." \
      "If you accept that risk, run the same command again with --i-understand-untested at the end."
  fi
  if [ "$KIND" != restore ] && [ "$gen" = 2 ] && [ -z "$UNTESTED" ]; then
    fail 4 "this is the LSC 3215672.2: OpenLSC has not been tested on it yet." \
      "If you accept that risk, run the same command again with --i-understand-untested at the end."
  fi
  if [ "$KIND" = restore ]; then
    [ "$NAMING" = card ] || fail 4 "this backup was not made by the backup card (mtdblock*.bin names)." \
      "The restore card needs the card's backup folder (MD5SUMS, the camera's MAC). Restore a UART backup over UART:" \
      "docs/manual/flash-and-restore.md."
    mac=$(awk -F= '$1 == "mac" { print $2; exit }' "$BACKUP/INFO.txt" 2>/dev/null)
    if [ -z "$mac" ]; then
      case $BNAME in indoor-[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]*) ;;
        *) fail 4 "cannot tell which camera $BACKUP belongs to (no INFO.txt with mac=, folder not named indoor-<mac>)." "Use the folder exactly as the card wrote it." ;;
      esac
    fi
  fi
  say "Backup folder checked: $BACKUP"
fi

# ---------------------------------------------------------------- the container engine
ENGINE=${CONTAINER:-}
if [ -z "$ENGINE" ]; then
  if command -v podman >/dev/null 2>&1; then ENGINE=podman
  elif command -v docker >/dev/null 2>&1; then ENGINE=docker
  else
    fail 3 "no container engine found (podman or docker)." \
      "Install Podman Desktop (https://podman-desktop.io) or Docker Desktop, start it once, then run this command again." \
      "Windows: run this command inside WSL2 (Ubuntu), with Podman or Docker Desktop's WSL integration turned on."
  fi
fi
command -v "$ENGINE" >/dev/null 2>&1 || fail 3 "$ENGINE is not installed." "Install it, or set CONTAINER=podman or CONTAINER=docker."
"$ENGINE" info >/dev/null 2>&1 || fail 3 "$ENGINE is installed but not running." \
  "Open Podman Desktop (or Docker Desktop) and start it (Podman: start the Podman machine), wait until it says running," \
  "then run this command again."
export CONTAINER="$ENGINE"
# docker on Linux runs as root: let the files it writes into the checkout belong to the user.
USEROPT=
if [ "$ENGINE" = docker ] && [ "$(uname -s)" = Linux ]; then USEROPT="--user $(id -u):$(id -g) -e HOME=/tmp"; fi

mkdir -p "$LOGS" || fail 5 "cannot create $LOGS."
# The container engine sees only some folders of the computer: on macOS the Podman or Docker machine may not read
# Documents, Desktop, Downloads or external disks (macOS privacy protection: "statfs ... operation not permitted").
# So the backup is copied into installer/out (inside this checkout, which the engine always sees), used from there
# read only, and the copy is removed when this command ends, whichever way it ends.
STAGE=
if [ -n "$BACKUP" ]; then
  STAGE=$OUT/.backup
  rm -rf "$STAGE"
  trap 'rm -rf "$STAGE" "$OUT/ota.pub"' EXIT
  trap 'exit 130' INT TERM HUP
  { (umask 077 && mkdir -p "$STAGE") && cp -R "$BACKUP" "$STAGE/$BNAME"; } ||
    fail 4 "cannot copy the backup folder into installer/out." "Check that the disk is not full, then try again."
fi
CARD=openlsc-$KIND-card.img.xz
# The key goes into the build through installer/out (the container sees the checkout), removed when this command ends.
OTAARG=
if [ -n "$OTA_KEY" ]; then
  { printf '%s\n' "$OTA_KEY" >"$OUT/ota.pub" && chmod 644 "$OUT/ota.pub"; } || fail 5 "cannot write installer/out/ota.pub."
  OTAARG="--ota-pub /src/installer/out/ota.pub"
fi
# A failed run must not leave an older card image that looks new.
rm -f "$OUT/$CARD" "$OUT/$CARD.sha256"
# step NAME LOG CMD...: run CMD with its output in installer/out/logs/LOG; on failure show the end of it.
step() {
  _name=$1; _log=$LOGS/$2; shift 2
  say "-> $_name (log: installer/out/logs/${_log##*/})"
  if ! "$@" > "$_log" 2>&1; then
    say "" >&2
    say "---- the last lines of installer/out/logs/${_log##*/} ----" >&2
    tail -n 20 "$_log" >&2
    fail 5 "$_name failed." "The log above (all of it in installer/out/logs/${_log##*/}) says why." \
      "Common causes: no internet connection (the first build downloads tools), not enough free disk space (keep 10 GB)," \
      "or the container engine stopped. Fix it and run the same command again."
  fi
}
# dev CMD: CMD (one bash string) in the build image, the checkout at /src, the copy of the backup read only at /bk/NAME.
# shellcheck disable=SC2329 # called through step
dev() {
  # shellcheck disable=SC2086 # USEROPT is a word list
  if [ -n "$BACKUP" ]; then "$ENGINE" run --rm $USEROPT -v "$REPO:/src:Z" -v "$STAGE/$BNAME:/bk/$BNAME:ro,z" -w /src "$IMAGE" bash -lc "$1"
  else "$ENGINE" run --rm $USEROPT -v "$REPO:/src:Z" -w /src "$IMAGE" bash -lc "$1"; fi
}
# shellcheck disable=SC2016 # the loop runs in the container
dev_tools() { "$ENGINE" run --rm "$IMAGE" sh -c 'for t in mformat mcopy xz unsquashfs python3 make git; do command -v $t >/dev/null || exit 1; done'; }
# outdated FILE SOURCE...: FILE is missing or older than one of the sources.
outdated() {
  _f=$1; shift
  [ -f "$_f" ] || return 0
  [ -n "$(find "$@" -type f -newer "$_f" ! -name ui_html.h 2>/dev/null | head -n 1)" ]
}

# ---------------------------------------------------------------- build
# The firmware is built inside the container (FW_DIR=/tmp/fw): the unpacked original firmware never lands on the
# computer's disk (a macOS disk would also change its symlink modes and fold names that differ only in case); only the
# finished image comes out, into installer/out/fw, and is removed once the card holds it.
if ! "$ENGINE" image inspect "$IMAGE" >/dev/null 2>&1 || ! dev_tools >/dev/null 2>&1; then
  step "Building the build image $IMAGE (first time only, about 1 GB to download)" dev-image.log \
    "$ENGINE" build -t "$IMAGE" -f "$REPO/tools/ci/dev.Containerfile" "$REPO/tools/ci"
fi
if outdated "$OUT/setupd" "$HERE/setupd" "$HERE/dev" "$REPO/firmware/core/http_srv.c" "$REPO/firmware/core/http_srv.h" "$REPO/firmware/common/time32_shim.c"; then
  step "Building and testing the setup page program (setupd)" setupd.log sh "$HERE/dev/container-build.sh"
  [ -f "$OUT/setupd" ] || fail 5 "the setupd build left no installer/out/setupd." "See installer/out/logs/setupd.log."
fi
if outdated "$OUT/hostapd" "$HERE/hostapd" "$REPO/firmware/common/time32_shim.c"; then
  step "Building the access point program (hostapd)" hostapd.log sh "$HERE/hostapd/build.sh"
  [ -f "$OUT/hostapd" ] || fail 5 "the hostapd build left no installer/out/hostapd." "See installer/out/logs/hostapd.log."
fi
BOOT='tools/build/bootstrap.sh && . tools/build/env.sh'
case $KIND in
  install | update)
    step "Building OpenLSC from your backup (the first time downloads the toolchain)" firmware.log \
      dev "$BOOT && make -C firmware/core clean >/dev/null && make -C firmware/core -j4 BOARD=${OPENLSC_BOARD:-av130} ak_rtsp flash_tool && rm -rf installer/out/fw && FW_DIR=/tmp/fw bash firmware/board/av130/build_firmware.sh --backup-dir '/bk/$BNAME' $UNTESTED $OTAARG && mkdir -p installer/out/fw && cp /tmp/fw/ak_rtsp_firmware_* /tmp/fw/build_report.txt installer/out/fw/"
    CARDARGS="--indoor-only --indoor-stock '/bk/$BNAME/${APP##*/}' --indoor-build /src/installer/out/fw"
    [ "$KIND" = install ] || CARDARGS="--update-only --indoor-stock '/bk/$BNAME/${APP##*/}' --indoor-build /src/installer/out/fw" ;;
  # restore: no firmware build and no flash_tool, the card only carries the backup's APP for the boot loader.
  restore) CARDARGS="--restore-only '/bk/$BNAME'" ;;
  backup) CARDARGS=--backup-only ;;
esac
step "Building the card image" card.log dev "python3 -I installer/build-card.py --image --out '/src/installer/out/$CARD' $CARDARGS"
[ -f "$OUT/$CARD" ] && [ -f "$OUT/$CARD.sha256" ] || fail 5 "the card build left no installer/out/$CARD." "See installer/out/logs/card.log."
# The firmware built from the backup holds the original firmware's files: only the card keeps it.
case $KIND in install | update) rm -rf "$OUT/fw" ;; esac
SSID=$(awk '/^setup network: / { print $3; exit }' "$LOGS/card.log")
PASS=$(awk '/^setup network: / { print $5; exit }' "$LOGS/card.log")
SUM=$(awk '{ print $1; exit }' "$OUT/$CARD.sha256")

say ""
say "Done. The card image is ready:"
say "  file:        installer/out/$CARD"
say "  SHA-256:     $SUM"
if [ "$KIND" != update ]; then
  say "  setup Wi-Fi: $SSID"
  say "  passphrase:  $PASS"
  say "(the Wi-Fi name and passphrase are also in SETUP.txt on the card)"
fi
case $KIND in
  restore)
    say "This card image holds your camera's original firmware and nothing personal (no settings, no Wi-Fi password)."
    say "It is the vendor's firmware: do not publish it."
    say "The card writes ANY indoor camera it is put in at power-on, without asking: use it only in the camera the"
    say "backup came from. It works once; run this command again for another try." ;;
  install) say "This card image holds a firmware built from your camera's own files: never share it." ;;
  update)
    say "This card image holds a firmware built from your camera's own files: never share it."
    say "It is for a camera that already runs OpenLSC (its settings stay). At power-on it writes ANY indoor camera it"
    say "is put in, without asking: use it only in the camera the backup came from. It works once; run this command"
    say "again for another try. Steps: SETUP.txt on the card." ;;
esac
case $KIND in
  install | update)
    if [ -n "$OTA_KEY" ]; then say "Network updates: accepted when signed with the key of $OTA_PUB."
    else say "Network updates: off (no --ota-pub). Update this camera with an update card (make-card.sh update)."; fi ;;
esac
say ""
say "Next: write this file to a microSD card with Raspberry Pi Imager or balenaEtcher."
exit 0
