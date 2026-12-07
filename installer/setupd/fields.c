#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fields.h"

enum { K_TEXT, K_HOST, K_NAME, K_ID, K_HOSTNAME, K_INT, K_BOOL, K_IPV4, K_NTP };

typedef struct {
    const char *name;
    int kind;
    long min, max;        /* length for strings, value for K_INT */
    const char *feature;
} field_t;

/* Lengths and character sets follow what the firmware accepts: mqtt_svc.h, cred.h, main.sh, aic_mqtt.c. */
static const field_t FIELDS[] = {
    {"wifi_ssid",     K_TEXT,     1, 32,   "wifi"},
    {"wifi_pass",     K_TEXT,     8, 63,   "wifi"},
    {"hostname",      K_HOSTNAME, 1, 32,   "hostname"},
    {"mqtt_host",     K_HOST,     1, 63,   "mqtt"},
    {"mqtt_port",     K_INT,      1, 65535, "mqtt"},
    {"mqtt_user",     K_NAME,     1, 32,   "mqtt"},
    {"mqtt_pass",     K_TEXT,     1, 128,  "mqtt"},
    {"ntp1",          K_NTP,      1, 63,   "ntp"},
    {"ntp2",          K_NTP,      1, 63,   "ntp"},
    {"ntp3",          K_NTP,      1, 63,   "ntp"},
    {"rtsp_user",     K_NAME,     1, 32,   "rtsp"},
    {"rtsp_pass",     K_TEXT,     8, 128,  "rtsp"},
    {"md_enabled",    K_BOOL,     0, 1,    "md"},
    {"person_detect", K_BOOL,     0, 1,    "person"},
    {"aic_host",      K_IPV4,     7, 15,   "aic_mqtt"},
    {"aic_port",      K_INT,      1, 65535, "aic_mqtt"},
    {"aic_client",    K_ID,       1, 32,   "aic_mqtt"},
    {"aic_user",      K_NAME,     1, 32,   "aic_mqtt"},
    {"aic_pass",      K_TEXT,     1, 64,   "aic_mqtt"},
    {"autosleep",     K_BOOL,     0, 1,    "power"},
    {"awake_s",       K_INT,      30, 3600, "power"},
    {"event_s",       K_INT,      10, 600, "power"},
    {"rec_enabled",   K_BOOL,     0, 1,    "rec"},
    {"confirm",       K_BOOL,     1, 1,    NULL},
};
#define NFIELDS (sizeof FIELDS / sizeof FIELDS[0])

int feature_on(const char *features, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = features; p && *p;) {
        const char *c = strchr(p, ',');
        size_t l = c ? (size_t)(c - p) : strlen(p);
        if (l == n && !strncmp(p, name, n)) return 1;
        p = c ? c + 1 : NULL;
    }
    return 0;
}

static int all_in(const char *s, const char *set)
{
    for (; *s; s++)
        if (!strchr(set, *s)) return 0;
    return 1;
}

#define ALNUM "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"

/* The camera's own rule (firmware/core/hostname.c hostname_valid): letters, digits and '-', not starting or ending
 * with '-', not only digits. A name the camera would refuse is refused here, not silently replaced on the camera. */
static int valid_hostname(const char *v)
{
    size_t l = strlen(v);
    if (l == 0 || !all_in(v, ALNUM "-") || v[0] == '-' || v[l - 1] == '-') return 0;
    return strspn(v, "0123456789") != l;
}

static int printable(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7e) return 0;
    return 1;
}

static int valid_int(const char *s, long min, long max)
{
    if (!*s || strlen(s) > 6 || !all_in(s, "0123456789")) return 0;
    long v = strtol(s, NULL, 10);
    return v >= min && v <= max;
}

static int valid_ipv4(const char *s)
{
    int parts = 0;
    const char *p = s;
    while (parts < 4) {
        const char *q = p;
        while (*q >= '0' && *q <= '9') q++;
        if (q == p || q - p > 3 || (q - p > 1 && *p == '0')) return 0;
        if (strtol(p, NULL, 10) > 255) return 0;
        parts++;
        if (parts < 4) { if (*q != '.') return 0; p = q + 1; } else if (*q) return 0;
    }
    return 1;
}

static int valid(const field_t *f, const char *v)
{
    size_t len = strlen(v);
    if (f->kind != K_INT && f->kind != K_BOOL && (len < (size_t)f->min || len > (size_t)f->max)) return 0;
    switch (f->kind) {
    case K_TEXT:     return printable(v);
    case K_HOST:     return all_in(v, ALNUM ".-");
    case K_NAME:     return all_in(v, ALNUM "._@+-") && strcmp(v, "-");
    case K_ID:       return all_in(v, ALNUM "_-");
    case K_HOSTNAME: return valid_hostname(v);
    case K_NTP:      return all_in(v, ALNUM ".:-");
    case K_INT:      return valid_int(v, f->min, f->max);
    case K_BOOL:     return (!strcmp(v, "0") || !strcmp(v, "1")) && valid_int(v, f->min, f->max);
    case K_IPV4:     return valid_ipv4(v);
    }
    return 0;
}

static const field_t *lookup(const char *name)
{
    for (size_t i = 0; i < NFIELDS; i++)
        if (!strcmp(FIELDS[i].name, name)) return &FIELDS[i];
    return NULL;
}

/* A value counts as given when the field is present and not empty. */
static const char *given(const form_t *fm, const char *name)
{
    const char *v = form_get(fm, name);
    return v && *v ? v : NULL;
}

static int write_file(const char *path, const char *data, size_t len)
{
    char tmp[256];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp", path) >= sizeof tmp) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { close(fd); unlink(tmp); return -1; }
        off += (size_t)w;
    }
    if (fsync(fd) || close(fd) || rename(tmp, path)) { unlink(tmp); return -1; }
    return 0;
}

const char *answers_write(const char *dir, const form_t *fm, const char *features)
{
    static char msg[96];
    for (int i = 0; i < fm->n; i++) {
        const field_t *f = lookup(fm->f[i].name);
        if (!f) return "unknown field";
        if (!*fm->f[i].value) continue;
        if (f->feature && !feature_on(features, f->feature)) {
            snprintf(msg, sizeof msg, "%s: not supported by this camera", f->name);
            return msg;
        }
        if (!valid(f, fm->f[i].value)) {
            snprintf(msg, sizeof msg, "%s: invalid value", f->name);
            return msg;
        }
    }
    if (!given(fm, "confirm")) return "confirm: tick the box to go ahead";
    if (feature_on(features, "wifi") && !given(fm, "wifi_ssid")) return "wifi_ssid: required";
    /* The stream login is mandatory: a camera installed from this card never serves an open stream. */
    if (feature_on(features, "rtsp") && !(given(fm, "rtsp_user") && given(fm, "rtsp_pass")))
        return "rtsp_pass: a stream user and password are required";
    /* Groups that only make sense complete. */
    static const char *const groups[][6] = {
        {"mqtt_host", "mqtt_user", NULL},
        {"rtsp_user", "rtsp_pass", NULL},
        {"aic_host", "aic_port", "aic_client", "aic_user", "aic_pass", NULL},
    };
    for (size_t g = 0; g < sizeof groups / sizeof groups[0]; g++) {
        int have = 0, n = 0;
        for (int k = 0; groups[g][k]; k++, n++) have += given(fm, groups[g][k]) != NULL;
        if (have && have != n) {
            snprintf(msg, sizeof msg, "%s: fill in the whole group or leave it empty", groups[g][0]);
            return msg;
        }
    }
    if ((given(fm, "mqtt_port") || given(fm, "mqtt_pass")) && !given(fm, "mqtt_host")) return "mqtt_host: required";

    /* Everything checked: write. */
    char path[320];
    size_t cap = 8192, len = 0;
    char *out = malloc(cap);
    if (!out) return "no memory";
    for (size_t i = 0; i < NFIELDS; i++) {
        const char *v = given(fm, FIELDS[i].name);
        if (!v) continue;
        int w = snprintf(out + len, cap - len, "%s=%s\n", FIELDS[i].name, v);
        if (w < 0 || (size_t)w >= cap - len) { free(out); return "answers too long"; }
        len += (size_t)w;
    }
    snprintf(path, sizeof path, "%s/answers", dir);
    int rc = write_file(path, out, len);
    free(out);
    return rc ? "cannot write answers" : NULL;
}
