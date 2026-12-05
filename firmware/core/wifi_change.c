/* Wi-Fi change through the control port (SET net.wifi_change). See wifi_change.h. */
#include "wifi_change.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int wifi_change_parse(const char *value, char *runid, size_t rcap, char *ssid, size_t scap, char *psk, size_t pcap,
                      const char **why)
{
    const char *f[3];
    size_t fl[3], n = 0;
    const char *p = value;
    *why = "want RUNID SSIDHEX PSKHEX";
    while (n < 3) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        f[n] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        fl[n] = (size_t)(p - f[n]);
        n++;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (n != 3 || *p) return -1;
    if (fl[0] < 1 || fl[0] > WIFI_RUNID_MAX || rcap < fl[0] + 1) { *why = "bad run id"; return -1; }
    for (size_t k = 0; k < fl[0]; k++) {
        char c = f[0][k];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-')) { *why = "bad run id"; return -1; }
    }
    if (fl[1] < 2 || fl[1] > 64 || fl[1] % 2 || scap < fl[1] / 2 + 1) { *why = "bad ssid"; return -1; }
    for (size_t k = 0; k < fl[1]; k += 2) {
        int hi = hexval(f[1][k]), lo = hexval(f[1][k + 1]);
        if (hi < 0 || lo < 0) { *why = "bad ssid"; return -1; }
        int c = hi * 16 + lo;
        if (c < 0x20 || c > 0x7e || c == '"' || c == '\\') { *why = "bad ssid"; return -1; }
        ssid[k / 2] = (char)c;
    }
    ssid[fl[1] / 2] = '\0';
    if (fl[2] != 64 || pcap < 65) { *why = "bad psk"; return -1; }
    for (size_t k = 0; k < 64; k++)
        if (hexval(f[2][k]) < 0) { *why = "bad psk"; return -1; }
    memcpy(runid, f[0], fl[0]);
    runid[fl[0]] = '\0';
    memcpy(psk, f[2], 64);
    psk[64] = '\0';
    *why = NULL;
    return 0;
}

/* the new configuration, mode 0600 from the start (it holds the key) */
static int write_conf(const char *ssid, const char *psk)
{
    char tmp[sizeof(WIFI_NEW_FILE) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", WIFI_NEW_FILE);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return -1;
    char buf[320];
    int n = snprintf(buf, sizeof(buf),
                     "ctrl_interface=/var/run/wpa_supplicant\nupdate_config=1\nnetwork={\n    ssid=\"%s\"\n"
                     "    psk=%s\n    key_mgmt=WPA-PSK\n    scan_ssid=1\n}\n", ssid, psk);
    int ok = n > 0 && (size_t)n < sizeof(buf) && write(fd, buf, (size_t)n) == n && fsync(fd) == 0;
    memset(buf, 0, sizeof(buf));
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(tmp, WIFI_NEW_FILE) != 0) { unlink(tmp); return -1; }
    return 0;
}

int wifi_change_set(const char *key, const char *value, char *msg, size_t cap)
{
    if (strcmp(key, "net.wifi_change") != 0) return -2;
    char runid[WIFI_RUNID_MAX + 1], ssid[33], psk[65];
    const char *why;
    if (wifi_change_parse(value, runid, sizeof(runid), ssid, sizeof(ssid), psk, sizeof(psk), &why) != 0) {
        snprintf(msg, cap, "ERR net.wifi_change: %s", why);
        return -1;
    }
    if (access(WIFI_HELPER, X_OK) != 0) {
        memset(psk, 0, sizeof(psk));
        snprintf(msg, cap, "ERR net.wifi_change: no %s in this image", WIFI_HELPER);
        return -1;
    }
    struct stat st;
    if (stat(WIFI_LOCK_DIR, &st) == 0) {
        memset(psk, 0, sizeof(psk));
        snprintf(msg, cap, "ERR net.wifi_change: a change is already running");
        return -1;
    }
    int wr = write_conf(ssid, psk);
    memset(psk, 0, sizeof(psk));
    if (wr != 0) {
        snprintf(msg, cap, "ERR net.wifi_change: cannot write %s: %s", WIFI_NEW_FILE, strerror(errno));
        return -1;
    }
    /* Double fork: the helper is reparented to init and runs in its own session (it outlives ak_rtsp and the
     * relay connection that sent the command); the intermediate child is reaped here at once. */
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            setsid();
            for (int fd = 0; fd < 256; fd++) close(fd);
            open("/dev/null", O_RDWR);
            if (dup(0) < 0 || dup(0) < 0) _exit(126);
            char *const argv[] = { (char *)"openlsc_wifi_apply.sh", runid, (char *)WIFI_TIMEOUT, NULL };
            char *const envp[] = { (char *)"PATH=/bin:/sbin:/usr/bin:/usr/sbin", NULL };
            execve(WIFI_HELPER, argv, envp);
            _exit(127);
        }
        _exit(0);
    }
    if (pid < 0) {
        unlink(WIFI_NEW_FILE);
        snprintf(msg, cap, "ERR net.wifi_change: fork: %s", strerror(errno));
        return -1;
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    snprintf(msg, cap, "OK net.wifi_change: run %s switching to \"%s\"; the connection may drop, read "
                       "net.wifi_change_result afterwards", runid, ssid);
    return 0;
}

int wifi_change_get(const char *key, char *out, size_t cap)
{
    if (strcmp(key, "net.wifi_change_result") != 0) return -1;
    char line[160] = "";
    FILE *f = fopen(WIFI_RESULT_FILE, "r");
    if (f) {
        if (!fgets(line, sizeof(line), f)) line[0] = '\0';
        fclose(f);
    }
    line[strcspn(line, "\r\n")] = '\0';
    for (char *p = line; *p; p++)
        if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e) *p = '?';
    snprintf(out, cap, "net.wifi_change_result=%s", line[0] ? line : "none");
    return 0;
}
