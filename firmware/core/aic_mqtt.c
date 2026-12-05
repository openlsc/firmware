#include "aic_mqtt.h"

#ifdef AK_BOARD_AV100
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "oslink.h"

void aic_mqtt_wipe(aic_mqtt_cfg_t *cfg)
{
    volatile unsigned char *p = (volatile unsigned char *)cfg;
    for (size_t n = sizeof *cfg; n; --n) *p++ = 0;
}

static int line(FILE *f, char *dst, size_t cap, int last)
{
    size_t n = 0;
    int c;
    while ((c = fgetc(f)) != EOF && c != '\n') {
        if (c == '\r') { c = fgetc(f); if (c != '\n') return -1; break; }
        if (c < 0x20 || c > 0x7e || n == cap - 1) return -1;
        dst[n++] = (char)c;
    }
    dst[n] = '\0';
    return n && (c == '\n' || last) && !ferror(f) ? 0 : -1;
}

int aic_mqtt_load(const char *path, aic_mqtt_cfg_t *cfg)
{
    aic_mqtt_wipe(cfg);
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat st;
    FILE *f = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 07777) == 0600)
        f = fdopen(fd, "r");
    if (!f) { close(fd); errno = EINVAL; return -1; }
    /* Avoid retaining a second, stdio-buffered copy of the credentials. */
    setvbuf(f, NULL, _IONBF, 0);
    char port[6];
    struct in_addr addr;
    int ok = !line(f, cfg->host, sizeof cfg->host, 0) &&
             inet_pton(AF_INET, cfg->host, &addr) == 1 &&
             !line(f, port, sizeof port, 0) &&
             !line(f, cfg->client_id, sizeof cfg->client_id, 0) &&
             !line(f, cfg->username, sizeof cfg->username, 0) &&
             !line(f, cfg->password, sizeof cfg->password, 1) &&
             fgetc(f) == EOF && !ferror(f);
    fclose(f);
    unsigned value = 0;
    if (ok) {
        for (const char *p = port; *p; ++p) {
            if (*p < '0' || *p > '9') { ok = 0; break; }
            value = value * 10 + (unsigned)(*p - '0');
        }
    }
    if (ok && value >= 1 && value <= 65535) {
        int n = snprintf(cfg->topic, sizeof cfg->topic, "%s/wake", cfg->username);
        if (n >= 0 && (size_t)n < sizeof cfg->topic) {
            cfg->port = (uint16_t)value;
            cfg->keepalive = 45;
            return 0;
        }
    }
    aic_mqtt_wipe(cfg);
    errno = EINVAL;
    return -1;
}

int aic_mqtt_start(const aic_mqtt_cfg_t *cfg)
{
    if (osl_aic_mqtt_connect(cfg->host, cfg->port, cfg->client_id, cfg->username,
                             cfg->password, cfg->keepalive) != 0) return -1;
    return osl_aic_mqtt_subscribe(cfg->topic) == 0 ? 0 : -2;
}
#endif
