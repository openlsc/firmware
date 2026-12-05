#include "ptz_logic.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int parse_int(const char *s, char **end, int *out)
{
    if (!((*s >= '0' && *s <= '9') || *s == '-' || *s == '+')) return -1;
    errno = 0;
    long v = strtol(s, end, 10);
    if (errno || *end == s || v < -1000000 || v > 1000000) return -1;
    *out = (int)v;
    return 0;
}

int ptz_parse_pair(const char *s, int lo, int hi, int *a, int *b)
{
    if (!s) return -1;
    char *end;
    int x, y;
    if (parse_int(s, &end, &x) != 0 || *end != ',') return -1;
    s = end + 1;
    while (*s == ' ') s++;
    if (parse_int(s, &end, &y) != 0 || *end != '\0') return -1;
    if (x < lo || x > hi || y < lo || y > hi) return -1;
    *a = x;
    *b = y;
    return 0;
}

int ptz_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

void ptz_view_to_motor(int dx, int dy, int flip, int mirror, int *dpan, int *dtilt)
{
    /* Pan +: the view turns right. A mirrored picture swaps left and right. */
    *dpan = mirror ? -dx : dx;
    /* Tilt +: forward/down. A flipped picture swaps up and down. */
    *dtilt = flip ? -dy : dy;
}

int ptz_state_parse(const char *text, int *pan, int *tilt)
{
    int have_pan = 0, have_tilt = 0, p = 0, t = 0;
    const char *line = text;
    while (line && *line) {
        const char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        char buf[32];
        if (len < sizeof(buf)) {
            memcpy(buf, line, len);
            buf[len] = 0;
            if (len && buf[len - 1] == '\r') buf[len - 1] = 0;
            char *end;
            if (!strncmp(buf, "pan=", 4) && parse_int(buf + 4, &end, &p) == 0 && *end == 0) have_pan = 1;
            if (!strncmp(buf, "tilt=", 5) && parse_int(buf + 5, &end, &t) == 0 && *end == 0) have_tilt = 1;
        }
        line = nl ? nl + 1 : NULL;
    }
    if (!have_pan || !have_tilt) return -1;
    if (p < PTZ_PAN_MIN || p > PTZ_PAN_MAX || t < PTZ_TILT_MIN || t > PTZ_TILT_MAX) return -1;
    *pan = p;
    *tilt = t;
    return 0;
}

int ptz_state_format(int pan, int tilt, char *out, int cap)
{
    int n = snprintf(out, (size_t)cap, "pan=%d\ntilt=%d\n", pan, tilt);
    return n > 0 && n < cap ? n : -1;
}
