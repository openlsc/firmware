#include "timesync.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define NTP_UNIX_DELTA 2208988800LL   /* 1900-01-01 to 1970-01-01 */

static int real_set_clock(int64_t sec, long usec)
{
    struct timeval tv = { (time_t)sec, usec };
    return settimeofday(&tv, NULL);
}
static int64_t real_now(void) { return (int64_t)time(NULL); }

timesync_ops_t timesync_ops = { NULL, NULL, real_set_clock, real_now, 123, 2000 };
static const char *g_source = "none";

const char *timesync_source(void) { return g_source; }

void sntp_request(uint8_t pkt[48], const uint8_t nonce[8])
{
    memset(pkt, 0, 48);
    pkt[0] = 0x23;                    /* LI 0, version 4, mode 3 (client) */
    memcpy(pkt + 40, nonce, 8);       /* transmit timestamp: the server echoes it as the originate timestamp */
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int sntp_parse(const uint8_t *pkt, size_t len, const uint8_t nonce[8], int64_t *sec, long *usec)
{
    if (len < 48) return -1;
    int li = pkt[0] >> 6, vn = (pkt[0] >> 3) & 7, mode = pkt[0] & 7;
    if (mode != 4 || vn < 3 || vn > 4) return -1;
    if (li == 3 || pkt[1] == 0 || pkt[1] > 15) return -1;       /* unsynchronised, or a kiss-of-death */
    if (memcmp(pkt + 24, nonce, 8) != 0) return -1;             /* not the answer to our request */
    uint32_t s = be32(pkt + 40), f = be32(pkt + 44);
    if (!s && !f) return -1;
    /* NTP seconds wrap in 2036: values below 2^31 belong to the next era */
    int64_t unix_s = (int64_t)s - NTP_UNIX_DELTA + (s < 0x80000000u ? 4294967296LL : 0);
    if (unix_s < TIMESYNC_MIN_EPOCH || unix_s >= TIMESYNC_MAX_EPOCH) return -1;
    *sec = unix_s;
    *usec = (long)(((uint64_t)f * 1000000u) >> 32);
    return 0;
}

static int64_t mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void nonce8(uint8_t n[8])
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    ssize_t got = fd >= 0 ? read(fd, n, 8) : -1;
    if (fd >= 0) close(fd);
    if (got != 8) {                                             /* no urandom: still not a constant */
        int64_t t = mono_us() ^ ((int64_t)getpid() << 32);
        memcpy(n, &t, 8);
    }
    n[0] |= 0x80;                                               /* never the all-zero timestamp */
}

int sntp_query(const char *server, int port, int timeout_ms, int64_t *sec, long *usec)
{
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, server, &to.sin_addr) != 1) {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(server, NULL, &hints, &res) != 0 || !res) return -1;
        to.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    int rc = -1;
    uint8_t nonce[8], pkt[48], in[128];
    nonce8(nonce);
    sntp_request(pkt, nonce);
    int64_t t0 = mono_us();
    /* connect(): the kernel then drops datagrams from any other address or port */
    if (connect(fd, (struct sockaddr *)&to, sizeof(to)) == 0 && send(fd, pkt, sizeof(pkt), 0) == (ssize_t)sizeof(pkt)) {
        for (;;) {
            int left = timeout_ms - (int)((mono_us() - t0) / 1000);
            if (left <= 0) break;
            struct pollfd p = { fd, POLLIN, 0 };
            if (poll(&p, 1, left) <= 0) break;
            ssize_t n = recv(fd, in, sizeof(in), 0);
            if (n < 0) break;                                   /* ICMP unreachable and the like */
            int64_t rtt = mono_us() - t0;
            if (sntp_parse(in, (size_t)n, nonce, sec, usec) != 0) continue;   /* a stray or forged datagram: keep waiting */
            int64_t us = *usec + rtt / 2;
            *sec += us / 1000000;
            *usec = (long)(us % 1000000);
            rc = 0;
            break;
        }
    }
    close(fd);
    return rc;
}

int timesync_servers(const char *path, char names[TIMESYNC_SERVERS][TIMESYNC_NAME_MAX])
{
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    char line[160];
    int n = 0;
    while (n < TIMESYNC_SERVERS && fgets(line, sizeof(line), f)) {
        if (strncmp(line, "server=", 7) != 0) continue;
        char *v = line + 7;
        size_t l = strcspn(v, "\r\n");
        v[l] = 0;
        if (!l || l >= TIMESYNC_NAME_MAX || v[0] == '-' || v[0] == '.') continue;
        int ok = 1;
        for (size_t i = 0; i < l; i++) {
            char c = v[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) ok = 0;
        }
        if (ok) memcpy(names[n++], v, l + 1);
    }
    fclose(f);
    return n;
}

int timesync_write_servers(const char *path, const char *list)
{
    if (!*list || !strcmp(list, "off")) return unlink(path) == 0 || access(path, F_OK) != 0 ? 0 : -1;
    char tmp[160], check[TIMESYNC_SERVERS][TIMESYNC_NAME_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "we");
    if (!f) return -1;
    int want = 0;
    for (const char *p = list; *p; ) {
        size_t l = strcspn(p, ",");
        fprintf(f, "server=%.*s\n", (int)l, p);
        want++;
        p += l;
        if (*p == ',') p++;
    }
    int ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    /* the reader is the judge: every name must come back, so an invalid one rejects the whole list */
    if (!ok || want > TIMESYNC_SERVERS || timesync_servers(tmp, check) != want || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return want;
}

static void stamp(int64_t sec, char *out, size_t cap)
{
    time_t t = (time_t)sec;
    struct tm tm;
    if (!gmtime_r(&t, &tm) || !strftime(out, cap, "%Y-%m-%d %H:%M:%S UTC", &tm)) snprintf(out, cap, "%lld", (long long)sec);
}

static int believable(int64_t sec) { return sec >= TIMESYNC_MIN_EPOCH && sec < TIMESYNC_MAX_EPOCH; }

void timesync_boot(void)
{
    uint32_t e = 0;
    char when[40];
    if (!timesync_ops.aic_get) return;
    if (timesync_ops.aic_get(&e) != 0) { printf("[time] the AIC did not answer GET_TIME\n"); return; }
    if (!believable(e)) { printf("[time] the AIC clock is not set (%u)\n", (unsigned)e); return; }
    stamp(e, when, sizeof(when));
    int64_t d = (int64_t)e - timesync_ops.now();
    if (d >= -2 && d <= 2) { g_source = "aic"; printf("[time] AIC clock %s: the system clock agrees\n", when); return; }
    if (timesync_ops.set_clock(e, 0) != 0) { printf("[time] AIC clock %s: setting the system clock failed\n", when); return; }
    g_source = "aic";
    printf("[time] AIC clock %s: system clock set\n", when);
}

void timesync_network(void)
{
    char names[TIMESYNC_SERVERS][TIMESYNC_NAME_MAX];
    int n = timesync_servers(TIMESYNC_NTP_FILE, names);
    if (n == 0) { printf("[time] no NTP server in %s: NTP is off\n", TIMESYNC_NTP_FILE); return; }
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < n; i++) {
            int64_t sec;
            long usec;
            char when[40];
            if (sntp_query(names[i], timesync_ops.ntp_port, timesync_ops.ntp_timeout_ms, &sec, &usec) != 0) continue;
            int64_t step = sec - timesync_ops.now();
            stamp(sec, when, sizeof(when));
            if (timesync_ops.set_clock(sec, usec) != 0) { printf("[time] NTP %s: %s, but setting the system clock failed\n", names[i], when); return; }
            g_source = "ntp";
            printf("[time] NTP %s: %s, system clock stepped by %lld s\n", names[i], when, (long long)step);
            if (timesync_ops.aic_get && timesync_ops.aic_set) {
                uint32_t e = 0;
                int have = timesync_ops.aic_get(&e) == 0;
                int64_t d = (int64_t)e - sec;
                if (have && d >= -2 && d <= 2) printf("[time] the AIC clock agrees\n");
                else {
                    char was[48];
                    if (have && believable(e)) snprintf(was, sizeof(was), "off by %lld s", (long long)d);
                    else snprintf(was, sizeof(was), "not set");
                    printf("[time] AIC clock %s: SET_TIME %s\n", was,
                           timesync_ops.aic_set((uint32_t)sec, 0) == 0 ? "acknowledged" : "NOT acknowledged");
                }
            }
            return;
        }
    }
    printf("[time] no answer from %d NTP server%s\n", n, n == 1 ? "" : "s");
}
