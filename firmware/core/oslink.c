/* See oslink.h. */
#include "oslink.h"

#ifdef AK_BOARD_AV100
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <linux/netlink.h>

#define NETLINK_OSLINK 30
#define OSL_NL_PID     778   /* any unused netlink port id; events go to the busiest sender, i.e. our heartbeat */
#define OSL_MAX_DATA   1024

static int g_fd = -1;
static pthread_mutex_t g_tx_lock  = PTHREAD_MUTEX_INITIALIZER; /* one frame on the socket at a time */
static pthread_mutex_t g_req_lock = PTHREAD_MUTEX_INITIALIZER; /* one request/reply exchange at a time */
static pthread_mutex_t g_lock     = PTHREAD_MUTEX_INITIALIZER; /* the fields below */
static pthread_cond_t  g_cond     = PTHREAD_COND_INITIALIZER;

static int      g_want = -1, g_want_ack_of = -1, g_have;
static uint8_t  g_reply[OSL_MAX_DATA];
static int      g_reply_len;
static osl_net_t g_net;
static unsigned g_net_seq, g_net_seen_seq;
static unsigned g_wack_seq, g_wack_seen; /* ACKs of 0x60 (Wi-Fi connect), [0x60, i32 result] */
static int32_t g_wack_res;
static unsigned long g_tx, g_rx, g_hb, g_hbfail;

static void wipe(void *data, size_t len)
{
    volatile uint8_t *p = data;
    while (len--) *p++ = 0;
}

static int send_frame(uint8_t cmd, const void *data, size_t len)
{
    if (len > OSL_MAX_DATA) return -1;
    uint8_t buf[16 + 5 + OSL_MAX_DATA + 32];
    size_t total = 16 + 5 + len;
    if (total < 48) total = 48;
    memset(buf, 0, total);
    struct nlmsghdr *h = (struct nlmsghdr *)buf;
    h->nlmsg_len = (uint32_t)total;
    h->nlmsg_pid = OSL_NL_PID;
    uint8_t *f = buf + 16;
    f[0] = 0x68;
    f[1] = (uint8_t)((len + 5) & 0xff);
    f[2] = (uint8_t)((len + 5) >> 8);
    f[3] = cmd;
    if (len) memcpy(f + 5, data, len);
    struct sockaddr_nl k = { .nl_family = AF_NETLINK, .nl_pid = 0 };
    pthread_mutex_lock(&g_tx_lock);
    ssize_t r = sendto(g_fd, buf, total, 0, (struct sockaddr *)&k, sizeof(k));
    pthread_mutex_unlock(&g_tx_lock);
    wipe(buf, total);
    if (r < 0) return -1;
    pthread_mutex_lock(&g_lock);
    g_tx++;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static void *rx_loop(void *arg)
{
    (void)arg;
    static uint8_t rb[4096];
    for (;;) {
        ssize_t n = recv(g_fd, rb, sizeof(rb), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            usleep(100000);
            continue;
        }
        if (n <= 16 + 4) continue;
        const uint8_t *f = rb + 16;
        int m = (int)n - 16;
        if (f[0] != 0x68) continue;
        int cmd = f[3];
        if (cmd == 0x80) {
            int declared = f[1] | f[2] << 8;
            if (declared < 10 || declared > m) continue;
            m = declared;
        }
        pthread_mutex_lock(&g_lock);
        g_rx++;
        if (!g_have && ((g_want >= 0 && cmd == g_want) || (cmd == 0x80 && g_want_ack_of >= 0 && m >= 6 && f[5] == g_want_ack_of))) {
            g_reply_len = m - 5 < (int)sizeof(g_reply) ? m - 5 : (int)sizeof(g_reply);
            if (g_reply_len > 0) memcpy(g_reply, f + 5, (size_t)g_reply_len);
            g_have = 1;
            pthread_cond_broadcast(&g_cond);
        }
        if (cmd == 0x80 && m >= 10 && f[5] == 0x60) {
            g_wack_res = (int32_t)((uint32_t)f[6] | (uint32_t)f[7] << 8 | (uint32_t)f[8] << 16 | (uint32_t)f[9] << 24);
            g_wack_seq++;
        }
        if ((cmd == 0x51 || cmd == 0x54) && m >= 21) {
            memcpy(g_net.ip, f + 5, 4);
            memcpy(g_net.mask, f + 9, 4);
            memcpy(g_net.gw, f + 13, 4);
            memcpy(g_net.dns, f + 17, 4);
            g_net_seq++;
            pthread_cond_broadcast(&g_cond);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

static void *hb_loop(void *arg)
{
    (void)arg;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        int r = send_frame(0xb0, NULL, 0);
        pthread_mutex_lock(&g_lock);
        if (r == 0) g_hb++; else g_hbfail++;
        pthread_mutex_unlock(&g_lock);
        next.tv_sec += 1;
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR) {}
    }
    return NULL;
}

int osl_start(void)
{
    if (g_fd >= 0) return 0;
    int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_OSLINK);
    if (fd < 0) { perror("[oslink] socket"); return -1; }
    struct sockaddr_nl me = { .nl_family = AF_NETLINK, .nl_pid = OSL_NL_PID };
    if (bind(fd, (struct sockaddr *)&me, sizeof(me)) < 0) {
        perror("[oslink] bind (another OSLINK client on this port id?)");
        close(fd);
        return -1;
    }
    g_fd = fd;
    pthread_condattr_t ca;                 /* request timeouts must not move when the wall clock is set */
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cond, &ca);
    pthread_condattr_destroy(&ca);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, hb_loop, NULL) != 0 || pthread_create(&t, &a, rx_loop, NULL) != 0) {
        perror("[oslink] pthread_create");
        pthread_attr_destroy(&a);
        return -1;
    }
    pthread_attr_destroy(&a);
    printf("[oslink] link up, heartbeat every 1 s\n");
    return 0;
}

static void deadline_in(struct timespec *ts, int ms)
{
    clock_gettime(CLOCK_MONOTONIC, ts); /* g_cond waits on CLOCK_MONOTONIC (osl_start): timesync steps the wall clock */
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; }
}

int osl_request(uint8_t cmd, const void *data, size_t len, uint8_t reply_cmd, uint8_t *out, size_t cap, int timeout_ms)
{
    if (g_fd < 0) return -1;
    pthread_mutex_lock(&g_req_lock);
    pthread_mutex_lock(&g_lock);
    g_have = 0;
    g_want = reply_cmd == 0x80 ? -1 : reply_cmd;
    g_want_ack_of = reply_cmd == 0x80 ? cmd : -1;
    pthread_mutex_unlock(&g_lock);
    int ret = -1;
    if (send_frame(cmd, data, len) == 0) {
        struct timespec ts;
        deadline_in(&ts, timeout_ms);
        pthread_mutex_lock(&g_lock);
        while (!g_have && pthread_cond_timedwait(&g_cond, &g_lock, &ts) != ETIMEDOUT) {}
        if (g_have) {
            ret = g_reply_len;
            if (out && cap) memcpy(out, g_reply, (size_t)ret < cap ? (size_t)ret : cap);
        }
        g_want = g_want_ack_of = -1;
        pthread_mutex_unlock(&g_lock);
    }
    pthread_mutex_unlock(&g_req_lock);
    return ret;
}

int osl_send(uint8_t cmd, const void *data, size_t len)
{
    if (g_fd < 0) return -1;
    return send_frame(cmd, data, len);
}

int osl_wake_reason(void)
{
    uint8_t d[32];
    int n = osl_request(0x21, NULL, 0, 0x21, d, sizeof(d), 2000);
    if (n < 6) return -1;
    return d[4] | d[5] << 8;
}

int osl_get_time(uint32_t *epoch)
{
    uint8_t d[16];
    int n = osl_request(0x23, NULL, 0, 0x23, d, sizeof(d), 2000);
    if (n < 4) return -1;
    *epoch = d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
    return 0;
}

int osl_set_time(uint32_t epoch, uint32_t offset_s)
{
    uint8_t d[8], reply[5];
    for (int i = 0; i < 4; i++) { d[i] = (uint8_t)(epoch >> (8 * i)); d[4 + i] = (uint8_t)(offset_s >> (8 * i)); }
    int n = osl_request(0x33, d, sizeof(d), 0x80, reply, sizeof(reply), 2000);
    return n >= 1 && reply[0] == 0x33 ? 0 : -1;
}

int osl_get_data(osl_data_t *o)
{
    uint8_t d[64];
    int n = osl_request(0x22, NULL, 0, 0x22, d, sizeof(d), 2000);
    if (n < 19) return -1;
    o->state        = d[6];
    o->percent_x100 = d[7] | d[8] << 8;
    o->mv           = d[9] | d[10] << 8;
    o->ma           = d[11] | d[12] << 8;
    o->rssi         = (int8_t)d[18];
    return 0;
}

int osl_wifi_connect(const char *ssid, const char *pass)
{
    uint8_t req[129];
    memset(req, 0, sizeof(req));
    strncpy((char *)req, ssid, 63);
    strncpy((char *)req + 64, pass, 63);
    pthread_mutex_lock(&g_lock);
    g_net_seen_seq = g_net_seq;
    g_wack_seen = g_wack_seq;
    pthread_mutex_unlock(&g_lock);
    int r = send_frame(0x60, req, sizeof(req));
    memset(req, 0, sizeof(req));
    return r;
}

int osl_wait_net(osl_net_t *n, int timeout_ms)
{
    struct timespec ts;
    deadline_in(&ts, timeout_ms);
    pthread_mutex_lock(&g_lock);
    while (g_net_seq == g_net_seen_seq && pthread_cond_timedwait(&g_cond, &g_lock, &ts) != ETIMEDOUT) {}
    int ok = g_net_seq != g_net_seen_seq;
    if (ok) { *n = g_net; g_net_seen_seq = g_net_seq; }
    pthread_mutex_unlock(&g_lock);
    return ok ? 0 : -1;
}

static int mqtt_ack(uint8_t cmd, const void *data, size_t len, int timeout_ms)
{
    uint8_t reply[5];
    int n = osl_request(cmd, data, len, 0x80, reply, sizeof reply, timeout_ms);
    return n == 5 && reply[0] == cmd && !(reply[1] | reply[2] | reply[3] | reply[4]) ? 0 : -1;
}

int osl_aic_mqtt_connect(const char *host, uint16_t port, const char *client_id,
                         const char *username, const char *password, uint16_t keepalive)
{
    uint8_t req[326] = {0};
    const char *const fields[] = {host, client_id, username, password};
    const size_t starts[] = {0, 66, 194, 258}, widths[] = {64, 128, 64, 64};
    size_t lengths[4];
    for (size_t i = 0; i < 4; ++i) {
        lengths[i] = strnlen(fields[i], widths[i]);
        if (!lengths[i] || lengths[i] == widths[i]) return -1;
    }
    if (!port || !keepalive) return -1;
    for (size_t i = 0; i < 4; ++i) memcpy(req + starts[i], fields[i], lengths[i]);
    req[64] = port; req[65] = port >> 8;
    req[322] = keepalive; req[323] = keepalive >> 8;
    int rc = mqtt_ack(0x70, req, sizeof req, 20000);
    wipe(req, sizeof req);
    return rc;
}

int osl_aic_mqtt_subscribe(const char *topic)
{
    size_t len = strnlen(topic, 160);
    return len && len < 160 ? mqtt_ack(0x72, topic, len + 1, 2000) : -1;
}

int osl_aic_mqtt_disconnect(void)
{
    return mqtt_ack(0x71, NULL, 0, 2000);
}

int osl_mqtt_standby(void)
{
    return mqtt_ack(0x7f, NULL, 0, 2000);
}

int osl_wifi_connect_result(int *res)
{
    pthread_mutex_lock(&g_lock);
    int got = g_wack_seq != g_wack_seen;
    if (got) *res = g_wack_res;
    pthread_mutex_unlock(&g_lock);
    return got;
}

int osl_aic_reboot(void)
{
    if (g_fd < 0) return -1;
    return send_frame(0x10, NULL, 0);
}

int osl_deep_sleep(void)
{
    uint8_t req[66];
    memset(req, 0, sizeof(req));
    req[0] = 300 & 0xff;
    req[1] = 300 >> 8;
    memcpy(req + 2, "akam", 4);   /* the tag of the frame proven on the AIC (Akam-era bytes; main.sh sends the same) */
    return send_frame(0x18, req, sizeof(req));
}

void osl_stats(char *out, size_t cap)
{
    pthread_mutex_lock(&g_lock);
    snprintf(out, cap, "tx=%lu rx=%lu hb=%lu hbfail=%lu net=%u", g_tx, g_rx, g_hb, g_hbfail, g_net_seq);
    pthread_mutex_unlock(&g_lock);
}

#else
typedef int oslink_unused_on_this_board;
#endif
