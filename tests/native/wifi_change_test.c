/* Host test of firmware/core/wifi_change.c: the command check, the configuration file (content, mode 0600), the
 * detached helper (WIFI_HELPER is a test script that records its arguments), the busy lock and the result reader.
 * Built and run by tests/wifi_change_test.sh. */
#include "wifi_change.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#define PSK "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
/* "My Net-2" */
#define SSIDHEX "4d79204e65742d32"

static int parse(const char *s)
{
    char r[WIFI_RUNID_MAX + 1], ss[33], p[65];
    const char *why;
    return wifi_change_parse(s, r, sizeof(r), ss, sizeof(ss), p, sizeof(p), &why);
}

static char *slurp(const char *path)
{
    static char buf[1024];
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

int main(void)
{
    char r[WIFI_RUNID_MAX + 1], ss[33], p[65], msg[300], out[200];
    const char *why = "x";

    CHECK(wifi_change_parse("run-1 " SSIDHEX " " PSK, r, sizeof(r), ss, sizeof(ss), p, sizeof(p), &why) == 0);
    CHECK(!strcmp(r, "run-1") && !strcmp(ss, "My Net-2") && !strcmp(p, PSK) && !why);
    CHECK(parse("  r1\t" SSIDHEX "  " PSK "  ") == 0);
    CHECK(parse("r1 " SSIDHEX) != 0);                                  /* missing psk */
    CHECK(parse("r1 " SSIDHEX " " PSK " extra") != 0);
    CHECK(parse("r;1 " SSIDHEX " " PSK) != 0);                         /* run id characters */
    CHECK(parse("012345678901234567890123456789012 " SSIDHEX " " PSK) != 0); /* 33-character run id */
    CHECK(parse("r1 4d7 " PSK) != 0);                                  /* odd hex */
    CHECK(parse("r1 4D79 " PSK) != 0);                                 /* upper-case hex */
    CHECK(parse("r1 4d22 " PSK) != 0);                                 /* a double quote in the SSID */
    CHECK(parse("r1 4d5c " PSK) != 0);                                 /* a backslash */
    CHECK(parse("r1 4d0a " PSK) != 0);                                 /* a newline */
    CHECK(parse("r1 " "41414141414141414141414141414141414141414141414141414141414141414141" " " PSK) != 0); /* 34 bytes */
    CHECK(parse("r1 " SSIDHEX " " PSK "0") != 0);
    CHECK(parse("r1 " SSIDHEX " 00112233445566778899aabbccddeeff00112233445566778899aabbccddeeFF") != 0);
    CHECK(wifi_change_parse("r1 4d22 " PSK, r, sizeof(r), ss, sizeof(ss), p, sizeof(p), &why) != 0 && !strcmp(why, "bad ssid"));

    /* other keys are not this module's */
    CHECK(wifi_change_set("net.other", "x", msg, sizeof(msg)) == -2);
    CHECK(wifi_change_get("net.other", out, sizeof(out)) == -1);

    /* no result yet */
    unlink(WIFI_RESULT_FILE);
    CHECK(wifi_change_get("net.wifi_change_result", out, sizeof(out)) == 0 && !strcmp(out, "net.wifi_change_result=none"));

    /* a bad command writes nothing */
    unlink(WIFI_NEW_FILE);
    CHECK(wifi_change_set("net.wifi_change", "r1 4d22 " PSK, msg, sizeof(msg)) == -1);
    CHECK(strstr(msg, "bad ssid") != NULL && access(WIFI_NEW_FILE, F_OK) != 0);

    /* a good one: conf written 0600, helper started with RUNID TIMEOUT, the key not in the reply */
    CHECK(wifi_change_set("net.wifi_change", "run-7 " SSIDHEX " " PSK, msg, sizeof(msg)) == 0);
    CHECK(!strncmp(msg, "OK net.wifi_change: run run-7", 29) && !strstr(msg, PSK));
    struct stat st;
    CHECK(stat(WIFI_NEW_FILE, &st) == 0 && (st.st_mode & 0777) == 0600);
    char *conf = slurp(WIFI_NEW_FILE);
    CHECK(conf && strstr(conf, "    ssid=\"My Net-2\"\n") && strstr(conf, "    psk=" PSK "\n") &&
          strstr(conf, "key_mgmt=WPA-PSK"));
    char *args = NULL;
    for (int i = 0; i < 100 && !(args = slurp(WIFI_ARGS_FILE)); i++) usleep(20000);
    CHECK(args && !strcmp(args, "run-7 120\n"));

    /* busy while the lock exists */
    mkdir(WIFI_LOCK_DIR, 0700);
    CHECK(wifi_change_set("net.wifi_change", "run-8 " SSIDHEX " " PSK, msg, sizeof(msg)) == -1 && strstr(msg, "already running"));
    rmdir(WIFI_LOCK_DIR);

    /* the result line, with control characters masked */
    FILE *f = fopen(WIFI_RESULT_FILE, "w");
    fputs("id=run-7 result=OK ssid=My Net-2 ip=10.0.0.5\x01\n", f);
    fclose(f);
    CHECK(wifi_change_get("net.wifi_change_result", out, sizeof(out)) == 0 &&
          !strcmp(out, "net.wifi_change_result=id=run-7 result=OK ssid=My Net-2 ip=10.0.0.5?"));

    puts(g_fail ? "wifi_change: FAILED" : "wifi_change: all checks passed");
    return g_fail;
}
