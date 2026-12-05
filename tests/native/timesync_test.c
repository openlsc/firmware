/* Host test of firmware/core/timesync.c: the SNTP packet checks, a query against a local UDP server (good, forged,
 * silent), the server file, and the boot/network sequences with a fake AIC clock and a fake system clock. */
#include "timesync.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#define T2026 1796256000LL            /* 2026-12-03 00:00:00 UTC */
#define NTP_DELTA 2208988800LL

static void reply_for(uint8_t out[48], const uint8_t req[48], int64_t unix_s)
{
    memset(out, 0, 48);
    out[0] = 0x24;                    /* version 4, mode 4 */
    out[1] = 2;                       /* stratum */
    memcpy(out + 24, req + 40, 8);    /* originate = the client's transmit */
    uint32_t s = (uint32_t)(unix_s + NTP_DELTA);
    out[40] = s >> 24; out[41] = s >> 16; out[42] = s >> 8; out[43] = s;
    out[44] = 0x80;                   /* .5 s */
}

static void test_parse(void)
{
    uint8_t nonce[8] = { 0x81, 2, 3, 4, 5, 6, 7, 8 }, req[48], r[48];
    int64_t sec = 0;
    long usec = 0;
    sntp_request(req, nonce);
    CHECK(req[0] == 0x23 && !memcmp(req + 40, nonce, 8));
    reply_for(r, req, T2026);
    CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == 0 && sec == T2026 && usec == 500000);
    CHECK(sntp_parse(r, 47, nonce, &sec, &usec) == -1);                      /* short */
    r[24] ^= 1; CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1); r[24] ^= 1; /* not our request */
    r[0] = 0x23; CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1); r[0] = 0x24; /* a client packet */
    r[0] = 0xe4; CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1); r[0] = 0x24; /* LI 3: unsynchronised */
    r[1] = 0;  CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1);           /* kiss-of-death */
    r[1] = 16; CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1); r[1] = 2;
    reply_for(r, req, 1000000000LL);  CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1);   /* 2001: not believable */
    reply_for(r, req, 4200000000LL);  CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1);   /* 2103 */
    reply_for(r, req, 2147483648LL + 100);                                   /* 2038: NTP era 1 */
    CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == 0 && sec == 2147483648LL + 100);
    memset(r + 40, 0, 8); CHECK(sntp_parse(r, 48, nonce, &sec, &usec) == -1);
}

/* A UDP server on 127.0.0.1: mode 0 answers correctly, 1 answers with a wrong originate first and then correctly,
 * 2 never answers, 3 answers unsynchronised. */
static int g_srv_fd, g_srv_mode;
static int64_t g_srv_time = T2026;
static void *server(void *arg)
{
    (void)arg;
    for (;;) {
        uint8_t req[128], r[48];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(g_srv_fd, req, sizeof(req), 0, (struct sockaddr *)&from, &fl);
        if (n < 48) continue;
        if (g_srv_mode == 2) continue;
        reply_for(r, req, g_srv_time);
        if (g_srv_mode == 3) r[0] = 0xe4;
        if (g_srv_mode == 1) {
            uint8_t bad[48];
            memcpy(bad, r, 48);
            bad[30] ^= 0x55;
            bad[43] ^= 0x7f;          /* a different time, with a wrong originate */
            sendto(g_srv_fd, bad, 48, 0, (struct sockaddr *)&from, fl);
        }
        sendto(g_srv_fd, r, 48, 0, (struct sockaddr *)&from, fl);
    }
    return NULL;
}

static int start_server(void)
{
    g_srv_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t l = sizeof(a);
    if (g_srv_fd < 0 || bind(g_srv_fd, (struct sockaddr *)&a, sizeof(a)) != 0 || getsockname(g_srv_fd, (struct sockaddr *)&a, &l) != 0) return -1;
    pthread_t t;
    if (pthread_create(&t, NULL, server, NULL) != 0) return -1;
    pthread_detach(t);
    return ntohs(a.sin_port);
}

/* fake clocks */
static int64_t g_sys = 100;           /* 1970 */
static uint32_t g_aic;
static int g_aic_dead, g_aic_sets, g_sys_sets, g_aic_gets;
static int f_aic_get(uint32_t *e) { g_aic_gets++; if (g_aic_dead) return -1; *e = g_aic; return 0; }
static int f_aic_set(uint32_t e, uint32_t off) { g_aic_sets++; if (g_aic_dead || off != 0) return -1; g_aic = e; return 0; }
static int f_set(int64_t s, long us) { (void)us; g_sys_sets++; g_sys = s; return 0; }
static int64_t f_now(void) { return g_sys; }

static void test_query(int port)
{
    int64_t sec = 0;
    long usec = 0;
    g_srv_mode = 0;
    CHECK(sntp_query("127.0.0.1", port, 1000, &sec, &usec) == 0 && sec == T2026);
    g_srv_mode = 1;                   /* the forged datagram is skipped, the real one taken */
    CHECK(sntp_query("127.0.0.1", port, 1000, &sec, &usec) == 0 && sec == T2026);
    g_srv_mode = 3;
    CHECK(sntp_query("127.0.0.1", port, 300, &sec, &usec) == -1);
    g_srv_mode = 2;
    CHECK(sntp_query("127.0.0.1", port, 300, &sec, &usec) == -1);
    CHECK(sntp_query("no such host.invalid", port, 300, &sec, &usec) == -1);
}

static void test_servers(const char *path)
{
    char n[TIMESYNC_SERVERS][TIMESYNC_NAME_MAX];
    FILE *f = fopen(path, "w");
    fputs("# comment\nserver=192.0.2.1\nserver=bad name\nserver=-x\nserver=pool.ntp.org\r\nserver=a.b\nserver=fourth.example\n", f);
    fclose(f);
    CHECK(timesync_servers(path, n) == 3);
    CHECK(!strcmp(n[0], "192.0.2.1") && !strcmp(n[1], "pool.ntp.org") && !strcmp(n[2], "a.b"));
    CHECK(timesync_servers("/nonexistent/ntp", n) == 0);
    /* written through the control port: all names or nothing; "off" and "" remove the file */
    CHECK(timesync_write_servers(path, "ntp.example.org") == 1 && timesync_servers(path, n) == 1 && !strcmp(n[0], "ntp.example.org"));
    CHECK(timesync_write_servers(path, "a.example,10.0.0.1,c.example") == 3 && timesync_servers(path, n) == 3 && !strcmp(n[1], "10.0.0.1"));
    CHECK(timesync_write_servers(path, "ok.example,bad name") == -1);
    CHECK(timesync_write_servers(path, "a,b,c,d") == -1);
    CHECK(timesync_write_servers(path, "x;reboot") == -1 && timesync_write_servers(path, "a,,b") == -1);
    CHECK(timesync_servers(path, n) == 3 && !strcmp(n[0], "a.example"));       /* a rejected list changes nothing */
    CHECK(timesync_write_servers(path, "off") == 0 && timesync_servers(path, n) == 0);
    CHECK(timesync_write_servers(path, "") == 0);
    f = fopen(path, "w");
    fputs("server=192.0.2.1\n", f);
    fclose(f);
}

static void test_flow(int port, const char *path)
{
    timesync_ops.aic_get = f_aic_get;
    timesync_ops.aic_set = f_aic_set;
    timesync_ops.set_clock = f_set;
    timesync_ops.now = f_now;
    timesync_ops.ntp_port = port;
    timesync_ops.ntp_timeout_ms = 300;

    /* power loss: the AIC has no time, the system clock stays, the source is "none" */
    g_aic = 12;
    timesync_boot();
    CHECK(g_sys == 100 && g_sys_sets == 0 && !strcmp(timesync_source(), "none"));
    /* the AIC does not answer */
    g_aic_dead = 1;
    timesync_boot();
    CHECK(g_sys_sets == 0 && !strcmp(timesync_source(), "none"));
    g_aic_dead = 0;

    /* NTP off without a server file: no query, nothing set */
    remove(path);
    g_srv_mode = 0;
    timesync_network();
    CHECK(g_sys_sets == 0 && g_aic_sets == 0);

    /* NTP: the first server is silent... only one here; it answers, the clock is set and written to the AIC */
    FILE *f = fopen(path, "w");
    fputs("server=127.0.0.1\n", f);
    fclose(f);
    timesync_network();
    CHECK(g_sys == T2026 && g_sys_sets == 1 && g_aic == (uint32_t)T2026 && g_aic_sets == 1 && !strcmp(timesync_source(), "ntp"));

    /* next wake: the AIC has the time, the system clock starts in 1970 again */
    g_sys = 5; g_sys_sets = 0; g_aic_sets = 0;
    g_aic = (uint32_t)T2026 + 900;
    timesync_boot();
    CHECK(g_sys == T2026 + 900 && g_sys_sets == 1 && !strcmp(timesync_source(), "aic"));
    /* NTP agrees within 2 s: the system clock is set from NTP, the AIC is left alone */
    g_srv_time = T2026 + 901;
    timesync_network();
    CHECK(g_sys == T2026 + 901 && g_aic_sets == 0 && !strcmp(timesync_source(), "ntp"));
    /* the AIC drifted by a minute: corrected */
    g_aic = (uint32_t)T2026 + 961;
    timesync_network();
    CHECK(g_aic_sets == 1 && g_aic == (uint32_t)T2026 + 901);

    /* a dead NTP server changes nothing */
    g_srv_mode = 2; g_sys_sets = 0; g_aic_sets = 0;
    timesync_network();
    CHECK(g_sys_sets == 0 && g_aic_sets == 0);
    /* boot with an AIC clock that already matches: nothing to set */
    g_sys = T2026 + 901; g_aic = (uint32_t)T2026 + 902;
    timesync_boot();
    CHECK(g_sys_sets == 0 && !strcmp(timesync_source(), "aic"));
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    int port = start_server();
    if (port <= 0) { printf("FAIL: no local UDP server\n"); return 1; }
    test_parse();
    test_query(port);
    test_servers(argv[1]);
    test_flow(port, argv[1]);
    printf(g_fail ? "timesync_test FAILED\n" : "timesync_test: all passed\n");
    return g_fail;
}
