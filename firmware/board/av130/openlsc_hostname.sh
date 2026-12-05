#!/bin/sh
# openlsc_hostname.sh -- configurable network hostname (installed as /usr/sbin/openlsc_hostname.sh, 755).
#
# Usage: openlsc_hostname.sh set NAME | show | status | reset | apply | migrate
#   set NAME  validate, lowercase, store atomically in /etc/config/openlsc/hostname (0644),
#             sync, then "hostname NAME" at once. DHCP (udhcpc) is NOT restarted: the
#             router sees the new name at the next boot / DHCP DISCOVER.
#   show      print the effective name (stored name, else the default) and nothing else.
#   status    key=value lines: effective, configured, default, kernel.
#   reset     remove the stored name (back to the default), then "hostname DEFAULT".
#   apply     boot-time: "hostname <effective>". Always exits 0 unless the usage is wrong.
#   migrate   for Akam installs: copy /etc/config/akam to /etc/config/openlsc once (see migrate() below). show and
#             apply run it first, so the first OpenLSC boot migrates before anything reads the settings. Exits 0.
#
# Default: openlsc-XXXX, XXXX = last 4 hex digits of the wlan0 MAC (lowercase), "openlsc"
# when the MAC is unreadable. Rules: RFC 1123 single label, 1..32 characters of
# A-Za-z0-9-, no leading/trailing "-", not all digits, stored in lowercase.
# A stored name that fails the rules is ignored (default used).
#
# POSIX sh + sed only (BusyBox 1.30.1: no tr, no mktemp). Test hooks: OPENLSC_ROOT
# (prefix), OPENLSC_HOSTNAME_FILE, OPENLSC_MAC_FILE, OPENLSC_HOSTNAME_CMD, OPENLSC_LOGGER.
# The 8091 control API (SET sys.hostname, V1.1) must reuse this script and file.

OPENLSC_ROOT=${OPENLSC_ROOT:-}
CONF_DIR=$OPENLSC_ROOT/etc/config/openlsc
HFILE=${OPENLSC_HOSTNAME_FILE:-$CONF_DIR/hostname}
MACFILE=${OPENLSC_MAC_FILE:-$OPENLSC_ROOT/sys/class/net/wlan0/address}
HCMD=${OPENLSC_HOSTNAME_CMD:-hostname}
OLD_DIR=$OPENLSC_ROOT/etc/config/akam            # the settings of an Akam install (for Akam installs)
MLOG=$OPENLSC_ROOT/tmp/openlsc_migrate.log
LOGGER=${OPENLSC_LOGGER:-logger}

lower() { printf '%s\n' "$1" | sed 'y/ABCDEFGHIJKLMNOPQRSTUVWXYZ/abcdefghijklmnopqrstuvwxyz/'; }

# valid NAME: status 0 when it follows the rules above
valid() {
    case $1 in
        '' | -* | *- | *[!A-Za-z0-9-]*) return 1 ;;
    esac
    case $1 in
        *[!0-9]*) ;;
        *) return 1 ;; # digits only
    esac
    [ "${#1}" -le 32 ]
}

default_name() {
    mac=
    [ -r "$MACFILE" ] && IFS= read -r mac < "$MACFILE"
    hex=$(printf '%s\n' "$mac" | sed 's/[^0-9A-Fa-f]//g')
    if [ "${#hex}" -ge 12 ]; then
        suffix=$(printf '%s\n' "$hex" | sed 's/.*\(....\)$/\1/')
        lower "openlsc-$suffix"
    else
        echo openlsc
    fi
}

configured_name() {
    c=
    [ -r "$HFILE" ] && IFS= read -r c < "$HFILE"
    c=${c%"$(printf '\r')"}
    if valid "$c"; then lower "$c"; fi
}

effective_name() {
    e=$(configured_name)
    [ -n "$e" ] || e=$(default_name)
    echo "$e"
}

set_kernel() { "$HCMD" "$1" 2>/dev/null; }

mlog() {
    echo "openlsc_hostname: $*" >&2
    echo "$*" >> "$MLOG" 2>/dev/null
    command -v "$LOGGER" >/dev/null 2>&1 && "$LOGGER" -t openlsc_migrate "$*" 2>/dev/null
    return 0
}

# pin DIR: in a fresh copy of an Akam install's settings, keep what the camera showed the network: the hostname
# (the Akam default akam-XXXX when none was set), the MQTT base topic (Akam's default akam/<hostname>) and the
# Home Assistant node prefix akam, so the broker topics and the Home Assistant entities stay the same.
pin() {
    _sv=$HFILE; HFILE=$1/hostname; _oh=$(configured_name); HFILE=$_sv
    if [ -z "$_oh" ]; then
        _oh=$(default_name | sed 's/^openlsc/akam/')                # Akam's default name (for Akam installs)
        printf '%s\n' "$_oh" > "$1/hostname" && chmod 644 "$1/hostname" || return 1
    fi
    [ -f "$1/mqtt" ] || return 0
    _add=
    grep -q '^base_topic=' "$1/mqtt" || _add="base_topic=akam/$_oh"
    grep -q '^node_prefix=' "$1/mqtt" || _add="$_add${_add:+
}node_prefix=akam"
    [ -n "$_add" ] || return 0
    # awk ends the last line even when the file did not; the file keeps mode 0600
    { awk '{ print }' "$1/mqtt" && printf '%s\n' "$_add"; } > "$1/mqtt.new" && chmod 600 "$1/mqtt.new" &&
        mv -f "$1/mqtt.new" "$1/mqtt"
}

# migrate: for Akam installs. When /etc/config/akam exists and /etc/config/openlsc does not, copy it (into
# openlsc.new, pinned, then renamed: a power cut leaves no half directory) and keep the old one, so an Akam image
# flashed back still finds its settings. Done once: the new directory then exists. A copy that fails does not stop
# the boot: it is logged and /etc/config/openlsc becomes a symlink to akam, so the camera runs with its settings as
# they were (not pinned), and the copy is tried again at the next boot.
migrate() {
    [ -d "$OLD_DIR" ] || return 0
    [ -L "$CONF_DIR" ] || [ ! -e "$CONF_DIR" ] || return 0
    # show and apply may run at once at boot (ethernet.sh and the wrapper): one copies, the other waits for it
    _lk=$OPENLSC_ROOT/tmp/openlsc_migrate.lock _i=0
    mkdir -p "$OPENLSC_ROOT/tmp" 2>/dev/null
    while ! mkdir "$_lk" 2>/dev/null; do
        _i=$((_i + 1)); [ $_i -le 20 ] || { mlog "migrate: lock $_lk held for 10 s, going on"; return 0; }
        sleep 1 2>/dev/null || return 0
    done
    if [ -d "$OLD_DIR" ] && { [ -L "$CONF_DIR" ] || [ ! -e "$CONF_DIR" ]; }; then
        _t=$CONF_DIR.new
        rm -rf "$_t"
        if cp -a "$OLD_DIR" "$_t" && pin "$_t" && { [ ! -L "$CONF_DIR" ] || rm -f "$CONF_DIR"; } && mv "$_t" "$CONF_DIR"; then
            sync
            mlog "migrate: copied $OLD_DIR to $CONF_DIR (the old directory is kept; hostname, MQTT topics and RTSP realm kept)"
        else
            rm -rf "$_t"
            [ -e "$CONF_DIR" ] || ln -s akam "$CONF_DIR" 2>/dev/null
            sync
            mlog "migrate: could not copy $OLD_DIR to $CONF_DIR: using the old directory in place, tried again at the next boot"
        fi
    fi
    rmdir "$_lk" 2>/dev/null
    return 0
}

case ${1:-} in
    set)
        [ $# -eq 2 ] || { echo "usage: openlsc_hostname.sh set NAME" >&2; exit 2; }
        if ! valid "$2"; then
            echo "openlsc_hostname: invalid hostname '$2' (RFC 1123 label: 1-32 chars A-Z a-z 0-9 -, not starting/ending with -, not only digits)" >&2
            exit 2
        fi
        n=$(lower "$2")
        umask 022
        mkdir -p "$(dirname "$HFILE")" || exit 1
        tmp=$HFILE.new.$$
        if ! { printf '%s\n' "$n" > "$tmp" && chmod 644 "$tmp" && mv -f "$tmp" "$HFILE"; }; then
            rm -f "$tmp"
            echo "openlsc_hostname: cannot write $HFILE" >&2
            exit 1
        fi
        sync
        set_kernel "$n"
        echo "$n"
        ;;
    show)
        migrate
        effective_name
        ;;
    status)
        printf 'effective=%s\n' "$(effective_name)"
        printf 'configured=%s\n' "$(configured_name)"
        printf 'default=%s\n' "$(default_name)"
        printf 'kernel=%s\n' "$("$HCMD" 2>/dev/null)"
        ;;
    reset)
        rm -f "$HFILE" || exit 1
        sync
        d=$(default_name)
        set_kernel "$d"
        echo "$d"
        ;;
    apply)
        migrate
        set_kernel "$(effective_name)"
        exit 0
        ;;
    migrate)
        migrate
        ;;
    *)
        echo "usage: openlsc_hostname.sh set NAME | show | status | reset | apply | migrate" >&2
        exit 2
        ;;
esac
