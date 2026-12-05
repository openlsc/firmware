/* Host test of firmware/core/ota.c: the command check, the helper process (OTA_HELPER is a test script that records
 * its arguments, writes a state and sleeps), busy/reap, refusals in ota.state and the state reader. Built twice by
 * tests/ota_test.sh: plain, and with AK_BOARD_AV100 (battery checks through a stub control_get_value). */
#include "ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#ifdef AK_BOARD_AV100
static const char *g_batt = "80";
int control_get_value(const char *key, char *out, size_t cap)
{
    if (!g_batt || strcmp(key, "power.battery") != 0) return -1;
    snprintf(out, cap, "%s", g_batt);
    return 0;
}
#endif

#define H "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
static const char GOOD[] = "http://192.0.2.20:8765/app2.bin 4374528 " H;

static int parse(const char *s)
{
    char url[OTA_URL_MAX + 1], md5[OTA_HASH_HEX + 1];
    long size;
    const char *why;
    return ota_parse(s, strlen(s), url, sizeof(url), &size, md5, sizeof(md5), &why);
}

static void state(char *out, size_t cap)
{
    if (ota_ctl_get("ota.state", out, cap) != 0) snprintf(out, cap, "?");
}

static void put_state(const char *s)
{
    FILE *f = fopen(OTA_STATE_FILE, "w");
    if (f) { fputs(s, f); fclose(f); }
}

static int wait_idle(int ms)
{
    for (int i = 0; i < ms / 50; i++) { if (!ota_busy()) return 1; usleep(50000); }
    return 0;
}

int main(void)
{
    char url[OTA_URL_MAX + 1], md5[OTA_HASH_HEX + 1], st[64], msg[400], big[600];
    long size = 0;
    const char *why = "x";

    /* parse */
    CHECK(ota_parse(GOOD, strlen(GOOD), url, sizeof(url), &size, md5, sizeof(md5), &why) == 0);
    CHECK(!strcmp(url, "http://192.0.2.20:8765/app2.bin") && size == 4374528 && !strcmp(md5, H) && !why);
    CHECK(parse("  http://h/a 1\t" H "  ") == 0);
    CHECK(parse("http://h/a 4374528") != 0);
    CHECK(parse("http://h/a 4374528 " H " extra") != 0);
    CHECK(parse("https://h/a 4374528 " H) != 0);
    CHECK(parse("file:///etc/passwd 4374528 " H) != 0);
    CHECK(parse("http://h/a\"b 4374528 " H) != 0);
    CHECK(parse("http://h/a`id` 4374528 " H) != 0);
    CHECK(parse("http://h/a 0 " H) != 0);
    CHECK(parse("http://h/a 16777217 " H) != 0);
    CHECK(parse("http://h/a 12x " H) != 0);
    CHECK(parse("http://h/a 4374528 0123456789ABCDEF" H) != 0);                       /* uppercase, and too long */
    CHECK(parse("http://h/a 4374528 0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef") != 0);   /* uppercase */
    CHECK(parse("http://h/a 4374528 0123456789abcdef0123456789abcdef") != 0);          /* an MD5: no longer accepted */
    CHECK(parse("http://h/a 4374528 " H "0") != 0);                                     /* 129 digits */
    memset(big, 'a', sizeof(big));
    memcpy(big, "http://", 7);
    snprintf(big + OTA_URL_MAX + 1, sizeof(big) - OTA_URL_MAX - 1, " 1 " H);
    CHECK(parse(big) != 0);

    /* state reader: idle without a file, cut to the Home Assistant limit, no control characters */
    unlink(OTA_STATE_FILE);
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=idle"));
    put_state("downloading\n");
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=downloading"));
    put_state("0123456789012345678901234567890\n");
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=01234567890123456789012"));
    put_state("a\tb\n");
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=a?b"));
    CHECK(ota_ctl_get("ota.other", st, sizeof(st)) == -1);

    /* a bad command is refused and says so in ota.state */
    CHECK(ota_command("http://h/a 1", 12, msg, sizeof(msg)) == -1 && strstr(msg, "ERR ota:"));
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=refused: bad command"));

#ifdef AK_BOARD_AV100
    g_batt = "29";
    CHECK(ota_command(GOOD, strlen(GOOD), msg, sizeof(msg)) == -1);
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=refused: battery low"));
    g_batt = NULL;
    CHECK(ota_command(GOOD, strlen(GOOD), msg, sizeof(msg)) == -1);
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=refused: no battery"));
    g_batt = "30";
#endif

    /* no helper in the image */
    CHECK(rename(OTA_HELPER, OTA_HELPER ".off") == 0);
    CHECK(ota_command(GOOD, strlen(GOOD), msg, sizeof(msg)) == -1);
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=refused: no helper"));
    CHECK(rename(OTA_HELPER ".off", OTA_HELPER) == 0);

    /* started: the helper gets URL SIZE MD5, the camera is busy until it ends, a second command is refused */
    CHECK(!ota_busy());
    CHECK(ota_command(GOOD, strlen(GOOD), msg, sizeof(msg)) == 0 && strstr(msg, "OK ota: started"));
    CHECK(ota_busy());
    usleep(300000);
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=downloading"));      /* the helper's own report, not "starting" over it */
    CHECK(ota_command(GOOD, strlen(GOOD), msg, sizeof(msg)) == -1 && strstr(msg, "already running"));
    state(st, sizeof(st));
    CHECK(!strcmp(st, "ota.state=downloading"));      /* a refusal while busy leaves the running state alone */
    CHECK(wait_idle(5000));
    FILE *a = fopen(OTA_ARGS_FILE, "r");
    char args[400] = "";
    CHECK(a && fgets(args, sizeof(args), a));
    if (a) fclose(a);
    args[strcspn(args, "\n")] = '\0';
    CHECK(!strcmp(args, "http://192.0.2.20:8765/app2.bin 4374528 " H));

    /* control port setters (the caller allows them from loopback only) */
    CHECK(ota_ctl_set("ota.other", "1", msg, sizeof(msg)) == -2);
    unlink(OTA_DOWNGRADE_FILE);
    CHECK(ota_ctl_set("ota.allow_downgrade", "2", msg, sizeof(msg)) == -1 && strstr(msg, "ERR"));
    CHECK(access(OTA_DOWNGRADE_FILE, F_OK) != 0);
    CHECK(ota_ctl_set("ota.allow_downgrade", "1", msg, sizeof(msg)) == 0 && access(OTA_DOWNGRADE_FILE, F_OK) == 0);
    CHECK(ota_ctl_set("ota.allow_downgrade", "0", msg, sizeof(msg)) == 0 && access(OTA_DOWNGRADE_FILE, F_OK) != 0);
    CHECK(ota_ctl_set("ota.start", "http://h/a 1", msg, sizeof(msg)) == -1 && strstr(msg, "ERR ota:"));
    unlink(OTA_ARGS_FILE);
    CHECK(ota_ctl_set("ota.start", GOOD, msg, sizeof(msg)) == 0 && strstr(msg, "OK ota: started"));
    CHECK(wait_idle(5000));
    a = fopen(OTA_ARGS_FILE, "r");
    args[0] = '\0';
    CHECK(a && fgets(args, sizeof(args), a));
    if (a) fclose(a);
    args[strcspn(args, "\n")] = '\0';
    CHECK(!strcmp(args, "http://192.0.2.20:8765/app2.bin 4374528 " H));

    if (g_fail) { printf("ota_test: FAILED\n"); return 1; }
    printf("ota_test: all passed\n");
    return 0;
}
