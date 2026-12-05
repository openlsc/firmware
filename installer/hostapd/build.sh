#!/bin/sh
# build.sh: static hostapd for the indoor cameras (AK3918AV130, atbm6x3x over nl80211). The stock wpa_supplicant on
# LSC 3215672.2 is built without AP support and stock has no hostapd, so the card brings its own.
# Runs in a container (alpine 3.21, zig from apk): sh installer/hostapd/build.sh -> installer/out/hostapd
# CONTAINER: podman (default) or docker. Links firmware/common/time32_shim.c.
# Minimal build: nl80211 + libnl-tiny, WPA2-PSK with internal crypto, no EAP/RADIUS/WPS.
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(cd "$HERE/.." && pwd)
mkdir -p "$HERE/out"
# shellcheck disable=SC2016 # the single-quoted script runs in the container, with its own variables
exec "${CONTAINER:-podman}" run --rm -v "$HERE:/w" -v "$REPO/firmware/common:/common:ro" -w /tmp docker.io/library/alpine:3.21 sh -euc '
apk add -q zig make git curl file >/dev/null
HOSTAPD=hostapd-2.11
curl -fsSLO https://w1.fi/releases/$HOSTAPD.tar.gz
echo "2b3facb632fd4f65e32f4bf82a76b4b72c501f995a4f62e330219fe7aed1747a  $HOSTAPD.tar.gz" | sha256sum -c -
tar xzf $HOSTAPD.tar.gz
git clone -q https://github.com/openwrt/libnl-tiny.git
git -C libnl-tiny checkout -q 40493a655d8caa2ccf5206dde1e733abe2920432
CC="zig cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft"
CF="-Os -ffunction-sections -fdata-sections -D_GNU_SOURCE"
cd libnl-tiny
for f in *.c; do $CC $CF -Iinclude -c $f -o $f.o; done
zig ar rcs libnl-tiny.a *.o
cd ..
$CC $CF -c /common/time32_shim.c -o shim.o
cd $HOSTAPD/hostapd
cat > .config <<EOF
CONFIG_DRIVER_NL80211=y
CONFIG_LIBNL_TINY=y
CONFIG_TLS=internal
CONFIG_INTERNAL_LIBTOMMATH=y
CONFIG_NO_RADIUS=y
CONFIG_NO_ACCOUNTING=y
CONFIG_NO_VLAN=y
CONFIG_NO_DUMP_STATE=y
CONFIG_IEEE80211N=y
CONFIG_CTRL_IFACE=y
CFLAGS += -I/tmp/libnl-tiny/include
LIBS += -L/tmp/libnl-tiny /tmp/shim.o
EOF
CFLAGS="$CF" LDFLAGS="-static -s -Wl,--gc-sections" make -s -j4 CC="$CC" hostapd
cp hostapd /w/out/hostapd
file /w/out/hostapd; ls -l /w/out/hostapd; sha256sum /w/out/hostapd
'
