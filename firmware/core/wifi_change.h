#pragma once
/* Wi-Fi change without a shell (indoor LSC 3215672). A management client sends, through the camera relay (so from loopback):
 *     SET net.wifi_change RUNID SSIDHEX PSKHEX
 * RUNID: 1..32 of [A-Za-z0-9._-], chosen by the client to find its result again. SSIDHEX: the SSID as lowercase hex
 * (1..32 bytes; printable ASCII without " or \, as the quoted ssid= of wpa_supplicant.conf needs). PSKHEX: the
 * WPA2 key, 64 lowercase hex digits (PBKDF2-SHA1(password, ssid, 4096, 32) computed by the client: the password itself
 * never reaches the camera). The value is never logged.
 * The module writes WIFI_NEW_FILE (mode 0600) and starts WIFI_HELPER RUNID WIFI_TIMEOUT in its own session
 * (/usr/sbin/openlsc_wifi_apply.sh): it switches, and goes back to the previous network when the new one does not
 * come up. GET net.wifi_change_result reads WIFI_RESULT_FILE ("id=RUNID result=OK|REVERTED|... ssid=S ip=A"),
 * which survives the reconnect, so the client reads it after the relay is back. */
#include <stddef.h>

#ifndef WIFI_HELPER
#define WIFI_HELPER       "/usr/sbin/openlsc_wifi_apply.sh"
#endif
#ifndef WIFI_NEW_FILE
#define WIFI_NEW_FILE     "/tmp/openlsc_wifi_new.conf"
#endif
#ifndef WIFI_RESULT_FILE
#define WIFI_RESULT_FILE  "/etc/config/openlsc/wifi_change_result"
#endif
#ifndef WIFI_LOCK_DIR
#define WIFI_LOCK_DIR     "/tmp/openlsc_wifi_change.lock"
#endif
#define WIFI_TIMEOUT      "120"   /* per network: the link, then the relay client's restart and TLS handshake */
#define WIFI_RUNID_MAX    32

/* Checks "RUNID SSIDHEX PSKHEX" (single spaces or tabs). Fills runid (cap >= WIFI_RUNID_MAX+1), ssid (decoded,
 * cap >= 33) and psk (cap >= 65). 0, or -1 with *why set to a short reason. */
int wifi_change_parse(const char *value, char *runid, size_t rcap, char *ssid, size_t scap, char *psk, size_t pcap,
                      const char **why);

/* SET net.wifi_change: loopback only (the caller checks). 0 with "OK ..." in msg, or -1 with "ERR ...".
 * Returns -2 for a key that is not this module's. */
int wifi_change_set(const char *key, const char *value, char *msg, size_t cap);

/* GET net.wifi_change_result: "net.wifi_change_result=<line>" or "net.wifi_change_result=none". -1: other key. */
int wifi_change_get(const char *key, char *out, size_t cap);
