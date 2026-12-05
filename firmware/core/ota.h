#pragma once
/* Over-the-air update of a signed image (the board's openlsc-ota helper does the
 * work: on the AV100 the overlay of the APP2 image, on the AV130 firmware/board/av130/openlsc-ota). "URL SIZE SHA512" arrives either as an MQTT
 * publish to BASE/ota/set (not retained) or as "SET ota.start URL SIZE SHA512" on the control port (loopback only:
 * a management server reaches it through the camera relay). It starts OTA_HELPER URL SIZE SHA512, which downloads the image into RAM, checks
 * its signature trailer with openlsc-verify (firmware/verify; SHA512 is the hash of the signed part, as openlsc-verify
 * prints it), writes the partition, verifies it on the raw flash and reboots. While it runs the camera does not sleep
 * (power.c). ota.state is the helper's one-line report (idle, downloading, writing N/3, rebooting, error: ...).
 * "SET ota.allow_downgrade 1" (loopback only, RAM only, used by the next run) lets an image with a lower release
 * counter than the installed one through. */
#include <stddef.h>

#ifndef OTA_HELPER
#define OTA_HELPER      "/usr/bin/openlsc-ota"
#endif
#ifndef OTA_STATE_FILE
#define OTA_STATE_FILE  "/tmp/ota.state"
#endif
#ifndef OTA_MIN_BATTERY
#define OTA_MIN_BATTERY 30      /* percent: a power cut during the ~60 s write leaves APP2 unbootable */
#endif
#ifndef OTA_DOWNGRADE_FILE
#define OTA_DOWNGRADE_FILE "/tmp/ota.allow_downgrade"
#endif
#define OTA_URL_MAX     200
#define OTA_HASH_HEX    128     /* SHA-512, lowercase hex */

/* Checks "URL SIZE SHA512" (spaces or tabs between): URL http:// with no spaces or quotes, at most OTA_URL_MAX;
 * SIZE decimal 1..16 MiB; SHA512 128 lowercase hex digits. 0, or -1 with *why set to a short reason. */
int  ota_parse(const char *payload, size_t len, char *url, size_t ucap, long *size, char *hash, size_t hcap,
               const char **why);

/* BASE/ota/set and SET ota.start: validates, refuses while an update runs or when the battery is low or unknown (AV100), then starts the
 * helper. msg gets the one-line answer for the log. 0 when started, else -1. */
int  ota_command(const char *payload, size_t len, char *msg, size_t cap);

/* 1 while the helper runs (reaps it when it has ended). Cheap: called once a second by power.c. */
int  ota_busy(void);

/* ota.state: "key=value" line like the other *_ctl_get. 0, or -1 for another key. */
int  ota_ctl_get(const char *key, char *out, size_t cap);
/* SET ota.start / ota.allow_downgrade. The caller allows it from loopback only. 0 (OK answer), -1 (ERR answer)
 * or -2 for a key that is not ours (msg untouched). */
int  ota_ctl_set(const char *key, const char *value, char *msg, size_t cap);
void ota_ctl_list(void (*emit)(void *arg, const char *line), void *arg);
