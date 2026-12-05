/* Over-the-air APP2 update: command check and helper process. See ota.h. */
#include "ota.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "control.h"

#define MQTT_STATE_MAX 24   /* = MQTT_HA_VAL_MAX, with the NUL */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_pid = -1;

/* A refusal goes to the state file too (Home Assistant and ota-push.py read ota.state). At most 23 characters. */
static void refuse_state(const char *s)
{
    FILE *f = fopen(OTA_STATE_FILE, "w");
    if (f) { fprintf(f, "refused: %s\n", s); fclose(f); }
}

static int is_hex_lower(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

int ota_parse(const char *payload, size_t len, char *url, size_t ucap, long *size, char *hash, size_t hcap,
              const char **why)
{
    const char *f[3];
    size_t fl[3];
    size_t i = 0, n = 0;
    *why = "want URL SIZE SHA512";
    while (n < 3) {
        while (i < len && (payload[i] == ' ' || payload[i] == '\t')) i++;
        if (i == len) break;
        f[n] = payload + i;
        while (i < len && payload[i] != ' ' && payload[i] != '\t') i++;
        fl[n] = (size_t)(payload + i - f[n]);
        n++;
    }
    while (i < len && (payload[i] == ' ' || payload[i] == '\t')) i++;
    if (n != 3 || i != len) return -1;
    if (fl[0] < 8 || fl[0] > OTA_URL_MAX || fl[0] >= ucap || strncmp(f[0], "http://", 7) != 0) { *why = "bad url"; return -1; }
    for (size_t k = 0; k < fl[0]; k++) {
        unsigned char c = (unsigned char)f[0][k];
        if (c <= 0x20 || c >= 0x7f || c == '"' || c == '\'' || c == '\\' || c == '`') { *why = "bad url"; return -1; }
    }
    long s = 0;
    if (fl[1] == 0 || fl[1] > 8) { *why = "bad size"; return -1; }
    for (size_t k = 0; k < fl[1]; k++) {
        if (f[1][k] < '0' || f[1][k] > '9') { *why = "bad size"; return -1; }
        s = s * 10 + (f[1][k] - '0');
    }
    if (s < 1 || s > 16L * 1024 * 1024) { *why = "bad size"; return -1; }
    if (fl[2] != OTA_HASH_HEX || hcap < OTA_HASH_HEX + 1) { *why = "bad hash"; return -1; }
    for (size_t k = 0; k < OTA_HASH_HEX; k++)
        if (!is_hex_lower(f[2][k])) { *why = "bad hash"; return -1; }
    memcpy(url, f[0], fl[0]);
    url[fl[0]] = '\0';
    memcpy(hash, f[2], OTA_HASH_HEX);
    hash[OTA_HASH_HEX] = '\0';
    *size = s;
    *why = NULL;
    return 0;
}

/* Under g_lock. Reaps the helper once it has ended; with SIGCHLD ignored the kernel has already done that. */
static int busy_locked(void)
{
    if (g_pid <= 0) return 0;
    int st;
    pid_t r = waitpid(g_pid, &st, WNOHANG);
    if (r == 0) return 1;
    if (r < 0 && errno == ECHILD && kill(g_pid, 0) == 0) return 1;
    g_pid = -1;
    return 0;
}

int ota_busy(void)
{
    pthread_mutex_lock(&g_lock);
    int b = busy_locked();
    pthread_mutex_unlock(&g_lock);
    return b;
}

int ota_command(const char *payload, size_t len, char *msg, size_t cap)
{
    char url[OTA_URL_MAX + 1], hash[OTA_HASH_HEX + 1], sz[16];
    long size;
    const char *why;
    if (ota_parse(payload, len, url, sizeof(url), &size, hash, sizeof(hash), &why) != 0) {
        snprintf(msg, cap, "ERR ota: %s", why);
        refuse_state("bad command");
        return -1;
    }
#ifdef AK_BOARD_AV100
    char b[16];
    if (control_get_value("power.battery", b, sizeof(b)) != 0) {
        snprintf(msg, cap, "ERR ota: battery unknown");
        refuse_state("no battery");      /* at most 23 characters with "refused: " */
        return -1;
    }
    if (atoi(b) < OTA_MIN_BATTERY) {
        snprintf(msg, cap, "ERR ota: battery %s %% is below %d %%", b, OTA_MIN_BATTERY);
        refuse_state("battery low");
        return -1;
    }
#endif
    if (access(OTA_HELPER, X_OK) != 0) {
        snprintf(msg, cap, "ERR ota: no %s in this image", OTA_HELPER);
        refuse_state("no helper");
        return -1;
    }
    snprintf(sz, sizeof(sz), "%ld", size);
    pthread_mutex_lock(&g_lock);
    if (busy_locked()) {
        pthread_mutex_unlock(&g_lock);
        snprintf(msg, cap, "ERR ota: an update is already running");
        return -1;
    }
    /* Before the fork (the helper overwrites it): an earlier run's result must not show as this one's. */
    FILE *sf = fopen(OTA_STATE_FILE, "w");
    if (sf) { fputs("starting\n", sf); fclose(sf); }
    pid_t pid = fork();
    if (pid == 0) {
        /* Child: only async-signal-safe calls until the exec. stdout/stderr stay (ak.log); nothing else is inherited. */
        for (int fd = 3; fd < 256; fd++) close(fd);
        char *const argv[] = { (char *)"openlsc-ota", url, sz, hash, NULL };
        char *const envp[] = { (char *)"PATH=/bin:/sbin:/usr/bin:/usr/sbin", NULL };
        execve(OTA_HELPER, argv, envp);
        _exit(127);
    }
    if (pid < 0) {
        pthread_mutex_unlock(&g_lock);
        snprintf(msg, cap, "ERR ota: fork: %s", strerror(errno));
        refuse_state("fork failed");
        return -1;
    }
    g_pid = pid;
    pthread_mutex_unlock(&g_lock);
    snprintf(msg, cap, "OK ota: started (pid %d) for %s size %ld sha512 %.16s...", (int)pid, url, size, hash);
    return 0;
}

int ota_ctl_get(const char *key, char *out, size_t cap)
{
    if (strcmp(key, "ota.state") != 0) return -1;
    char line[MQTT_STATE_MAX] = "";   /* a longer line is cut: Home Assistant's state limit */
    FILE *f = fopen(OTA_STATE_FILE, "r");
    if (f) {
        if (!fgets(line, sizeof(line), f)) line[0] = '\0';
        fclose(f);
    }
    line[strcspn(line, "\r\n")] = '\0';
    for (char *p = line; *p; p++)
        if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e) *p = '?';
    if (!line[0]) snprintf(line, sizeof(line), "%s", ota_busy() ? "starting" : "idle");
    snprintf(out, cap, "ota.state=%s", line);
    return 0;
}

int ota_ctl_set(const char *key, const char *value, char *msg, size_t cap)
{
    if (!strcmp(key, "ota.start")) {
        char m[320];
        int rc = ota_command(value, strlen(value), m, sizeof(m));
        snprintf(msg, cap, "%s", m);
        return rc;
    }
    if (!strcmp(key, "ota.allow_downgrade")) {
        if (!strcmp(value, "1")) {
            FILE *f = fopen(OTA_DOWNGRADE_FILE, "w");
            if (!f) { snprintf(msg, cap, "ERR ota.allow_downgrade: %s", strerror(errno)); return -1; }
            fputs("1\n", f);
            fclose(f);
            snprintf(msg, cap, "OK ota.allow_downgrade=1 (next update only, RAM only)");
            return 0;
        }
        if (!strcmp(value, "0")) {
            unlink(OTA_DOWNGRADE_FILE);
            snprintf(msg, cap, "OK ota.allow_downgrade=0");
            return 0;
        }
        snprintf(msg, cap, "ERR ota.allow_downgrade must be 0 or 1");
        return -1;
    }
    return -2;
}

void ota_ctl_list(void (*emit)(void *arg, const char *line), void *arg)
{
    char l[128];
    if (ota_ctl_get("ota.state", l, sizeof(l)) == 0) emit(arg, l);
}
