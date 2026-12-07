# shellcheck shell=sh
# lib.sh: helpers shared by the installer scripts. Sourced, never run. BusyBox ash on both cameras: use awk, not
# grep/sed/head (the solar camera's busybox has none of them). Never log a password or key.
#
# Paths can be overridden by the host tests (dev/test_scripts.sh); on the camera they are unset.
# Every applet runs from /bin/busybox through symlinks in /tmp: on the indoor camera /usr is the APP partition that
# gets overwritten, so nothing may be loaded from /usr once the write starts.
bbpath() {
  [ -x "$BB" ] || return 0
  mkdir -p /tmp/inst-bb
  for _a in awk cat chmod cp dd kill ln ls md5sum mkdir mknod mount mv reboot rm sleep sync umount usleep ifconfig killall setsid wc; do
    [ -e /tmp/inst-bb/$_a ] || ln -s "$BB" /tmp/inst-bb/$_a 2>/dev/null
  done
  PATH=/tmp/inst-bb:$PATH; export PATH
}
BB=${INST_BB:-/bin/busybox}
MTD=${INST_MTD:-/proc/mtd}
DEV=${INST_DEV:-/dev}
DROP=${INST_DROP:-/proc/sys/vm/drop_caches}
CARDLOG=${CARDLOG:-}
[ -n "${INST_TEST:-}" ] || bbpath

up() { read -r _u _x < /proc/uptime; echo "$_u"; }
log() {
  echo "[$(up)] $*"
  if [ -n "$CARDLOG" ]; then echo "[$(up)] $*" >> "$CARDLOG"; sync; fi
}
step() { log "STEP $*"; }
die() { log "FAILED: $*"; exit 1; }
md5() { md5sum "$1" 2>/dev/null | awk '{print $1}'; }
# ans KEY: the value from the answers file setupd wrote (empty when not given).
ans() { awk -v k="$1" 'index($0, k "=") == 1 { print substr($0, length(k) + 2); exit }' "$DIR/answers"; }
# kv FILE KEY: the same for any key=value file (info, payload facts).
kv() { awk -v k="$2" 'index($0, k "=") == 1 { print substr($0, length(k) + 2); exit }' "$1" 2>/dev/null; }
pids() { for _p in /proc/[0-9]*; do _c=; read -r _c < "$_p"/comm 2>/dev/null; [ "$_c" = "$1" ] && echo "${_p#/proc/}"; done; }
kill9() { for _k in $(pids "$1"); do kill -9 "$_k" 2>/dev/null; done; }
# write_secret PATH: stdin to PATH with mode 0600, atomically.
write_secret() { umask 077; cat > "$1.new" && chmod 600 "$1.new" && mv "$1.new" "$1"; }

# flash_md5 N: md5 of partition mtdN read from the chip (raw char device, page cache dropped).
flash_md5() {
  sync; echo 3 > "$DROP" 2>/dev/null
  if [ -c "$DEV"/mtd"$1" ]; then md5 "$DEV"/mtd"$1"; else md5 "$DEV"/mtdblock"$1"; fi
}

# part NAME [SIZE_HEX]: the mtd number of the partition called NAME (and of that size), or nothing.
part() {
  awk -v n="\"$1\"" -v s="$2" '$4 == n && (s == "" || $2 == s) { sub("mtd", "", $1); sub(":", "", $1); print $1; exit }' "$MTD"
}

# backup_flash DEST: every partition of /proc/mtd into DEST/mtdN-NAME.bin, each read twice (block device into the
# file, then the raw chip) and compared, up to three tries. Writes DEST/MD5SUMS last, so a backup without it is incomplete.
backup_flash() {
  mkdir -p "$1" || die "cannot create $1"
  rm -f "$1/MD5SUMS" "$1/MD5SUMS.part"
  # shellcheck disable=SC2013 # partition numbers, one word per line
  for _n in $(awk '/^mtd[0-9]+:/ { sub("mtd", "", $1); sub(":", "", $1); print $1 }' "$MTD"); do
    _name=$(awk -v d="mtd$_n:" '$1 == d { gsub("\"", "", $4); print $4 }' "$MTD")
    _f="$1/mtd$_n-$_name.bin"
    # A partition the running system writes (CONFIG) can change between the reads: up to three tries.
    for _try in 1 2 3; do
      cat "$DEV"/mtdblock"$_n" > "$_f" || die "reading mtd$_n failed"
      sync
      _a=$(md5 "$_f"); _b=$(flash_md5 "$_n")
      [ -n "$_a" ] && [ "$_a" = "$_b" ] && break
      log "mtd$_n ($_name): the two reads differ ($_a / $_b), try $_try"
      _a=
    done
    [ -n "$_a" ] || die "mtd$_n ($_name): the reads never matched; flash not touched"
    echo "$_a  mtd$_n-$_name.bin" >> "$1/MD5SUMS.part"
    log "backup mtd$_n $_name ok ($_a)"
  done
  mv "$1/MD5SUMS.part" "$1/MD5SUMS" && sync
}

# backup_info DEST HEADLINE: DEST/INFO.txt with the facts (model, mac, firmware, ...), /proc/mtd and the kernel's view
# of the camera. restore-indoor.sh finds this camera's backup by the mac= line.
backup_info() {
  mkdir -p "$1" || die "cannot create $1"
  {
    echo "# $2"
    cat "$DIR"/info
    echo; echo "## /proc/mtd"; cat "$MTD"
    echo; echo "## /proc/version"; cat /proc/version 2>/dev/null
    echo; echo "## /proc/cpuinfo"; cat /proc/cpuinfo 2>/dev/null
    echo; echo "## /proc/cmdline"; cat /proc/cmdline 2>/dev/null
  } > "$1/INFO.txt" || die "cannot write INFO.txt"
  sync
}

# backup_dir CARD MODEL MAC: a fresh directory name under CARD/backup.
backup_dir() {
  _d="$1/backup/$2-$(echo "$3" | awk '{ gsub(":", ""); print tolower($0) }')"
  if [ -e "$_d" ]; then _i=2; while [ -e "$_d.$_i" ]; do _i=$((_i+1)); done; _d="$_d.$_i"; fi
  echo "$_d"
}

# backup_check DIR MAC FACTS: status 0 when DIR is a complete flash backup of the indoor camera with MAC whose APP is
# one of the stock APPs in FACTS (STOCK_<md5>=label); otherwise prints the reason (one line, no secret) and fails.
# Complete: MD5SUMS (written last by backup_flash) lists every partition of /proc/mtd and every listed file matches.
# This camera: mac= in INFO.txt (written by backup-only.sh and install-indoor.sh), else the folder name indoor-<mac>[.N].
backup_check() {
  [ -f "$1/MD5SUMS" ] || { echo "no MD5SUMS: the backup is incomplete"; return 1; }
  _want=$(echo "$2" | awk '{ gsub(":", ""); print tolower($0) }')
  [ -n "$_want" ] || { echo "the camera's MAC address is unknown"; return 1; }
  _bm=; _bmod=
  if [ -f "$1/INFO.txt" ]; then
    _bm=$(kv "$1/INFO.txt" mac | awk '{ gsub(":", ""); print tolower($0) }'); _bmod=$(kv "$1/INFO.txt" model)
  fi
  [ -z "$_bmod" ] || [ "$_bmod" = indoor ] || { echo "a backup of another camera model ($_bmod)"; return 1; }
  if [ -n "$_bm" ]; then
    [ "$_bm" = "$_want" ] || { echo "a backup of another camera"; return 1; }
  else
    case ${1##*/} in indoor-"$_want" | indoor-"$_want".[0-9]*) ;; *) echo "not a backup of this camera"; return 1 ;; esac
  fi
  [ "$(awk 'END { print NR }' "$1/MD5SUMS")" = "$(awk '/^mtd[0-9]+:/ { n++ } END { print n + 0 }' "$MTD")" ] ||
    { echo "MD5SUMS does not list every partition of this camera"; return 1; }
  _am=$(awk '$2 == "mtd7-APP.bin" { print $1 }' "$1/MD5SUMS"); _cm=$(awk '$2 == "mtd6-CONFIG.bin" { print $1 }' "$1/MD5SUMS")
  { [ -n "$_am" ] && [ -n "$_cm" ]; } || { echo "no APP (mtd7) or CONFIG (mtd6) in the backup"; return 1; }
  [ -n "$(kv "$3" STOCK_"$_am")" ] || { echo "its APP is not a known stock firmware"; return 1; }
  # shellcheck disable=SC2034 # _x: the rest of the line
  while read -r _m _f _x; do
    [ "$(md5 "$1/$_f")" = "$_m" ] || { echo "$_f is damaged or missing"; return 1; }
  done < "$1/MD5SUMS"
  [ $(($(wc -c < "$1/mtd6-CONFIG.bin"))) -eq $(($(wc -c < "$DEV/mtdblock6"))) ] || { echo "its CONFIG has another size than this camera's"; return 1; }
  [ $(($(wc -c < "$1/mtd7-APP.bin"))) -eq $(($(wc -c < "$DEV/mtdblock7"))) ] || { echo "its APP has another size than this camera's"; return 1; }
  return 0
}

# restore_pick CARD MAC FACTS: the first folder in CARD/backup/ (sorted, so the first backup of a camera, made on its
# original firmware, before indoor-<mac>.2 ...) that backup_check accepts; each refusal goes to the log (stderr).
restore_pick() {
  for _d in "$1"/backup/*/; do
    _d=${_d%/}
    [ -d "$_d" ] || continue
    if _why=$(backup_check "$_d" "$2" "$3"); then echo "$_d"; return 0; fi
    log "restore: ${_d##*/} not usable: $_why" >&2
  done
  return 1
}

# indoor_facts OUT CARD MAC: the facts setupd shows for the indoor camera, as key=value lines in OUT: model, mac, card
# (the card's kind from its payload facts: install, backup, restore), running (stock, ours, unknown), mode (what the
# card does: stock = install, ours = settings only, blocked = no install), firmware (label), problem, features,
# confdir, hostname, and restore / restore_firmware when the camera runs OpenLSC and the card holds a complete backup
# of it on stock firmware (restore-indoor.sh). INST_ROOT and INST_CFG point the tests at a fake root.
indoor_facts() {
  _o=$1; _F=$2/installer/payload/indoor/facts
  _card=$(kv "$_F" CARD); [ -n "$_card" ] || _card=install
  { echo "model=indoor"; echo "mac=$3"; echo "card=$_card"; } > "$_o"
  _run=unknown
  if [ "$(part APP 00500000)" != 7 ]; then
    echo "problem=Unexpected partition table: APP is not mtd7 of 5 MiB. Nothing will be written." >> "$_o"
    log "APP partition not found as mtd7 of 0x500000"
  else
    _cur=$(flash_md5 7); _img=$(kv "$_F" IMAGE_MD5)
    _sl=; [ -z "$_cur" ] || _sl=$(kv "$_F" STOCK_"$_cur")
    if [ -n "$_sl" ]; then
      _run=stock; _fw="stock ($_sl)"
    elif { [ -n "$_img" ] && [ "$_cur" = "$_img" ]; } || [ -x "${INST_ROOT:-}"/usr/sbin/openlsc_net.sh ] || [ -x "${INST_ROOT:-}"/usr/sbin/akam_net.sh ]; then
      _run=ours; _fw="OpenLSC"     # akam_net.sh: an Akam image (for Akam installs), settings only as for ours
    else
      _fw="unknown ($_cur)"
      [ "$_card" != install ] || echo "problem=This firmware is neither the known stock image nor ours, so it will not be replaced. You can copy the whole flash to this card for study." >> "$_o"
    fi
    log "APP md5 $_cur: $_run"
    echo "firmware=$_fw" >> "$_o"
  fi
  echo "running=$_run" >> "$_o"
  # The backup card offers the backup only, whatever runs.
  _mode=blocked
  [ "$_card" != install ] || [ "$_run" = unknown ] || _mode=$_run
  echo "mode=$_mode" >> "$_o"
  # Stock: everything the image on the card supports. Ours (settings only): what the running firmware can read.
  _feat=; [ "$_mode" = blocked ] || _feat=$(kv "$_F" features)
  if [ "$_mode" = ours ]; then _feat=$(indoor_features "${INST_ROOT:-}" "$_feat"); log "running firmware supports: $_feat"; fi
  echo "features=$_feat" >> "$_o"
  # Where the running firmware reads its settings: an Akam image (only the akam_ helpers, for Akam installs) reads
  # /etc/config/akam; OpenLSC, and the image a stock camera gets, /etc/config/openlsc.
  _cd=openlsc
  if [ "$_run" = ours ] && [ ! -e "${INST_ROOT:-}"/usr/sbin/openlsc_net.sh ] && [ -e "${INST_ROOT:-}"/usr/sbin/akam_net.sh ]; then _cd=akam; fi
  echo "confdir=$_cd" >> "$_o"
  _h=$(cat "${INST_CFG:-/etc/config}"/$_cd/hostname 2>/dev/null) || _h=$(cat "${INST_CFG:-/etc/config}"/akam/hostname 2>/dev/null) || _h=
  [ -z "$_h" ] || echo "hostname=$_h" >> "$_o"
  # Back to stock (install and restore cards): only from OpenLSC, only with a complete backup of this camera.
  if [ "$_run" = ours ] && [ "$_card" != backup ]; then
    if _rb=$(restore_pick "$2" "$3" "$_F"); then
      _am=$(awk '$2 == "mtd7-APP.bin" { print $1 }' "$_rb/MD5SUMS")
      echo "restore=${_rb##*/}" >> "$_o"; echo "restore_firmware=$(kv "$_F" STOCK_"$_am")" >> "$_o"
      log "restore offered from ${_rb##*/}"
    elif [ "$_card" = restore ]; then
      echo "problem=This card holds no complete backup of this camera (MAC $3) made on its original firmware, so nothing will be written. Make the restore card from this camera's own backup folder." >> "$_o"
    fi
  fi
  if [ "$_card" = restore ]; then
    case $_run in
      stock) echo "problem=This camera already runs its original firmware: there is nothing to restore." >> "$_o" ;;
      unknown) echo "problem=This camera runs a firmware this card does not know, so nothing will be written." >> "$_o" ;;
    esac
  fi
}

# --- what the running firmware supports (settings-only mode). Each feature is offered only when the camera's own
# firmware has the piece that reads that setting; the result is limited to the card's list for the model. ---
# has_str FILE STRING: FILE (text or binary) contains STRING.
has_str() { awk -v s="$2" 'index($0, s) { f = 1; exit } END { exit !f }' "$1" 2>/dev/null; }
# feat_and HAVE ALLOWED: the features of ALLOWED (comma list, its order) that are also in HAVE.
feat_and() { echo "$2" | awk -v have=",$1," -F, '{ for (i = 1; i <= NF; i++) if ($i != "" && index(have, "," $i ",")) { if (o != "") o = o ","; o = o $i } } END { print o }'; }
# indoor_features ROOT ALLOWED: OpenLSC keeps one helper per setting in /usr/sbin; ak_rtsp reads md; openlsc_npu = person.
# An Akam image has the same helpers named akam_* (for Akam installs).
indoor_features() {
  _f=wifi
  for _n in hostname mqtt ntp rtsp_auth; do
    { [ -f "$1/usr/sbin/openlsc_$_n.sh" ] || [ -f "$1/usr/sbin/akam_$_n.sh" ]; } && _f=$_f,${_n%_auth}
  done
  if has_str "$1/usr/bin/ak_rtsp" /etc/config/openlsc/md || has_str "$1/usr/bin/ak_rtsp" /etc/config/akam/md; then
    _f=$_f,md; { [ -f "$1/usr/bin/openlsc_npu" ] || [ -f "$1/usr/bin/akam_npu" ]; } && _f=$_f,person
  fi
  feat_and "$_f" "$2"
}
# solar_features MAIN_SH ALLOWED: our image's main.sh imports each card file it supports (step 6).
# shellcheck disable=SC2016 # the literal text $P/... as it appears in main.sh
solar_features() {
  _f=
  has_str "$1" '$P/wifi.env' && _f=$_f,wifi
  has_str "$1" '$P/mqtt.env' && _f=$_f,mqtt
  has_str "$1" '$P/ntp.conf' && _f=$_f,ntp
  has_str "$1" '$P/aic-mqtt.conf' && _f=$_f,aic_mqtt
  has_str "$1" '$P/power.conf' && _f=$_f,power
  feat_and "${_f#,}" "$2"
}
