# shellcheck shell=sh
# flash_guard.sh — sourced (". flash_guard.sh") by every script that writes the APP
# partition (mtd7). POSIX sh / BusyBox ash. Defines openlsc_flash_guard SCRIPT [TOOL].
#
# Refuses (returns 1) when the running system depends on the APP partition:
#   - the shell is inside a remote SSH session (SSH_CONNECTION / SSH_CLIENT set), or
#   - /usr is a squashfs mounted from mtdblock7 AND the script or flash tool lives
#     under /usr (it would be erased while executing).
# Override: OPENLSC_FLASH_I_KNOW=1 (prints a loud warning; meant for STOCK firmware
# over Telnet, where nothing runs from the APP partition being written). The
# Akam name AKAM_FLASH_I_KNOW=1 is a deprecated alias for Akam installs (warning).
#
# Test hook: OPENLSC_PROC_MOUNTS (default /proc/mounts).

# Deprecated alias (former name of the override), accepted for one release only.
if [ "${AKAM_FLASH_I_KNOW:-}" = "1" ] && [ "${OPENLSC_FLASH_I_KNOW:-}" != "1" ]; then
    echo "WARNING: AKAM_FLASH_I_KNOW is deprecated, use OPENLSC_FLASH_I_KNOW=1 (the old name is removed in the next release)." >&2
    OPENLSC_FLASH_I_KNOW=1
fi

_cfg_doc="docs/manual/flash-and-restore.md"

_cfg_under_usr() {
    case "$1" in
        /usr | /usr/*) return 0 ;;
    esac
    return 1
}

# Absolute, physical path (symlinks resolved, up to 16 hops, using only
# shell builtins plus readlink when present) so /mnt/x -> /usr/... cannot slip
# through. No dirname/basename: the bare UART init=/bin/sh rootfs has neither
# (nor readlink, nor cut, wc, md5sum...): they live in the APP partition.
_cfg_abspath() {
    _f=$1
    _h=0
    while [ -L "$_f" ] && [ "$_h" -lt 16 ]; do
        _h=$((_h + 1))
        _t=$(readlink "$_f" 2>/dev/null) || break
        case "$_t" in
            /*) _f=$_t ;;
            */*) _f=${_f%/*}/$_t ;;
            *) case "$_f" in */*) _f=${_f%/*}/$_t ;; *) _f=$_t ;; esac ;;
        esac
    done
    case "$_f" in
        */*) _dir=${_f%/*}; [ -n "$_dir" ] || _dir=/ ;;
        *) _dir=. ;;
    esac
    _d=$(cd "$_dir" 2>/dev/null && pwd -P) || _d=$(pwd -P)
    printf '%s/%s\n' "$_d" "${_f##*/}"
}

_cfg_usr_is_app() {
    while read -r _dev _mp _type _rest; do
        if [ "$_mp" = "/usr" ] && [ "$_type" = "squashfs" ]; then
            case "$_dev" in
                *mtdblock7*) return 0 ;;
            esac
        fi
    done <"${OPENLSC_PROC_MOUNTS:-/proc/mounts}"
    return 1
}

openlsc_flash_guard() {
    _script=$(_cfg_abspath "$1")
    _tool=${2:-}
    _why=""

    if [ -n "${SSH_CONNECTION:-}" ] || [ -n "${SSH_CLIENT:-}" ]; then
        _why="running inside an SSH session (SSH_CONNECTION/SSH_CLIENT set)"
    elif _cfg_usr_is_app; then
        if _cfg_under_usr "$_script"; then
            _why="/usr is the APP squashfs (mtdblock7) and $_script lives under /usr"
        elif [ -n "$_tool" ] && _cfg_under_usr "$_tool"; then
            _why="/usr is the APP squashfs (mtdblock7) and $_tool lives under /usr"
        fi
    fi

    [ -z "$_why" ] && return 0

    if [ "${OPENLSC_FLASH_I_KNOW:-}" = "1" ]; then
        echo "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!" >&2
        echo "WARNING: $_why" >&2
        echo "WARNING: OPENLSC_FLASH_I_KNOW=1 set, flashing anyway. The session or" >&2
        echo "WARNING: the board may die mid-write; a partial APP needs the restore card or UART." >&2
        echo "!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!" >&2
        return 0
    fi

    echo "ERROR: refusing to write the APP partition: $_why." >&2
    echo "The running system executes from that partition. Use the UART init=/bin/sh" >&2
    echo "shell with the scripts and flash_tool on the SD card. See $_cfg_doc." >&2
    echo "(Stock firmware over Telnet only: re-run with OPENLSC_FLASH_I_KNOW=1.)" >&2
    return 1
}
