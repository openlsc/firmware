#!/bin/sh
# Card-hook guard: checks that a patched APP tree still has the SD card rescue route.
#
#   check_card_hook.sh APP_TREE      exit 0 when the hook is intact, 1 (with the reason) when it is not
#
# The route: with /mnt/OPENLSC_MAINTENANCE on the card, sbin/service.sh copies the card's _ht_ap_mode.conf and
# /mnt/hostapd to /tmp, and wifi_driver.sh then starts the access point the card installer serves its page on.
# It is how a camera running our firmware gets reinstalled (installer "Reinstall firmware") without a remote shell, so
# build_firmware.sh refuses an image without it. Wanted in sbin/service.sh, each on a live (not commented,
# not OPENLSC-DISABLED) line guarded by /mnt/OPENLSC_MAINTENANCE:
#   - a read of the card's AP config: /mnt/_ht_ap_mode.conf, or /mnt/$AP_MODE_FILE / /mnt/${AP_MODE_FILE}
#     with AP_MODE_FILE=_ht_ap_mode.conf set in the script
#   - a use of /mnt/hostapd
set -eu
APP=${1:?usage: check_card_hook.sh APP_TREE}
SVC=$APP/sbin/service.sh
[ -f "$SVC" ] || { echo "card hook: $SVC missing"; exit 1; }
sh -n "$SVC" 2>/dev/null || { echo "card hook: $SVC is not valid shell"; exit 1; }
awk '
    { line = $0; sub(/^[ \t]+/, "", line) }
    line ~ /^#/ || line ~ /^:[ \t]*#/ { next }
    /^[ \t]*AP_MODE_FILE=["]?_ht_ap_mode\.conf["]?[ \t]*$/ { var = 1 }
    index(line, "/mnt/OPENLSC_MAINTENANCE") == 0 { next }
    index(line, "/mnt/_ht_ap_mode.conf") { conf = 1 }
    index(line, "/mnt/${AP_MODE_FILE}") || index(line, "/mnt/$AP_MODE_FILE") { confvar = 1 }
    index(line, "/mnt/hostapd") { hap = 1 }
    END {
        if (!(conf || (confvar && var))) { print "card hook: no OPENLSC_MAINTENANCE-guarded read of /mnt/_ht_ap_mode.conf in sbin/service.sh"; bad = 1 }
        if (!hap) { print "card hook: no OPENLSC_MAINTENANCE-guarded use of /mnt/hostapd in sbin/service.sh"; bad = 1 }
        exit bad
    }' "$SVC"
