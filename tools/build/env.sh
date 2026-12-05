# shellcheck shell=bash
# Source this file (". tools/build/env.sh") to get the pinned Zig toolchain.
# Exports whatever is installed: ZIG, OPENLSC_TARGET, OPENLSC_MCPU, OPENLSC_CC (needs Zig) and
# OPENLSC_BUSYBOX (needs the pinned BusyBox, absent = silently unset). Missing Zig is reported
# on stderr and makes the file's status 1, AFTER everything that exists has been exported.
# Does not download anything; run tools/build/bootstrap.sh first.

_openlsc_env_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
_openlsc_root="$(cd "$_openlsc_env_dir/../.." && pwd)"
# shellcheck source=tools/build/deps.lock
. "$_openlsc_env_dir/deps.lock"
# shellcheck source=tools/lib/host.sh
. "$_openlsc_root/tools/lib/host.sh"

_openlsc_rc=0
ZIG="$_openlsc_root/tools/.toolchain/zig-$ZIG_VERSION-$(host_arch)-linux/zig"
if [ -x "$ZIG" ]; then
    export ZIG
    export OPENLSC_TARGET=arm-linux-musleabi
    export OPENLSC_MCPU=arm926ej_s
    export OPENLSC_CC="$ZIG cc -target $OPENLSC_TARGET -mcpu=$OPENLSC_MCPU"
    # Make "zig" resolvable too: the ak_rtsp Makefile default CC is "zig cc ...".
    PATH="$(dirname "$ZIG"):$PATH"
    export PATH
else
    echo "env.sh: pinned Zig not found at $ZIG; run tools/build/bootstrap.sh first" >&2
    unset ZIG OPENLSC_TARGET OPENLSC_MCPU OPENLSC_CC
    _openlsc_rc=1
fi
# Pinned static x86_64 BusyBox for host-side ash tests (see bootstrap.sh). Only
# exported if present; never put on PATH or installed system-wide.
if [ -x "$_openlsc_root/tools/.toolchain/busybox-$BUSYBOX_VERSION-x86_64/busybox" ]; then
    export OPENLSC_BUSYBOX="$_openlsc_root/tools/.toolchain/busybox-$BUSYBOX_VERSION-x86_64/busybox"
else
    unset OPENLSC_BUSYBOX
fi
unset _openlsc_env_dir _openlsc_root
# The status of a sourced file is that of its last command.
if [ "$_openlsc_rc" = 0 ]; then
    unset _openlsc_rc
    true
else
    unset _openlsc_rc
    false
fi
