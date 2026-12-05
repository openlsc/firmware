/* camera-relay, camera side, in C: the client that runs on the LSC 3225730 next to ak_rtsp.
 *
 * It speaks the protocol of tools/camera-relay (Go: client.go, clock.go, protocol.go), whose relay and consumer stay
 * as they are. The Go client is 5.2 MB, mostly runtime and crypto/tls; this one is a few hundred KB with a trimmed
 * mbedTLS (relay_mbedtls_config.h; not named mbedtls_config.h, which mbedTLS's own default would shadow), small enough for the flash image.
 *
 *   control connection   TLS 1.3, ALPN camera-relay/1, our certificate; "REGISTER" -> "OK"; "PING" every 15 s,
 *                        any line within 45 s or the session is over; the relay sends "DIAL <service> <id>"
 *   data connection      per DIAL: connect the local service (status = 127.0.0.1:8091, rtsp = 127.0.0.1:8554,
 *                        files = 127.0.0.1:8092, ak_rtsp's SD clip server, rec.h), dial
 *                        the relay again, "DATA <id>" -> "OK", then bytes both ways until both sides have closed
 *   unset clock          the camera has no RTC of its own. While the clock reads before 2020, the first connection
 *                        only asks "TIME": the relay is then authenticated by the SHA-256 of its public key
 *                        (-time-key-sha256), its certificate chain is verified at the time it reports, and that
 *                        time is used for the certificate checks of every later handshake.
 *
 * Usage: camera-relay [camera] -address HOST:PORT -ca CA.pem -cert CERT.pem -key KEY.pem
 *                     [-server-name NAME] [-time-key-sha256 HEX]
 * Logs to stdout. Runs until killed; reconnects with a backoff of 1 to 15 s. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#define SETUP_MS         5000    /* a request and its answer on an open connection */
#define CAMERA_SETUP_MS 12000    /* TCP connect and TLS handshake: the ARM926 needs seconds while it encodes video */
#define KEEPALIVE_MS    15000
#define CONTROL_MS      45000
#define RECORD_MS       30000    /* the rest of a TLS record, or room for a write, on a stream */
#define MAX_STREAMS         8
#define CLOCK_SET  1577836800LL  /* 2020-01-01 UTC, as in the Go client */
#define CLOCK_MAX  4102444800LL  /* 2100-01-01 UTC */
#define IO_FAILED  (-0x004C)     /* MBEDTLS_ERR_NET_RECV_FAILED's value; net_sockets.c is not built */

static const char *g_address, *g_name;   /* no built-in relay: -address is required; -server-name defaults to its host */
static char g_name_buf[256];
static const char *g_ca_path, *g_cert_path, *g_key_path;
static int g_status_port = 8091, g_rtsp_port = 8554, g_files_port = 8092;
static unsigned char g_pin[32];
static int g_have_pin;
static long long g_test_clock_offset;         /* -test-clock-offset: tests run with an "unset" clock */

static mbedtls_entropy_context  g_entropy;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_x509_crt   g_ca, g_cert;
static mbedtls_pk_context g_key;
static mbedtls_ssl_config g_conf, g_conf_time;
static const char *g_alpn[] = { "camera-relay/1", NULL };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static long long g_relay_offset;              /* relay time minus our clock, once learned (g_lock) */
static int g_have_relay_time;
static unsigned g_generation;                 /* the control session streams belong to (g_lock) */
static int g_streams;                         /* running stream threads (g_lock) */

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    flockfile(stdout);
    fputs("[relay] ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    funlockfile(stdout);
    va_end(ap);
}

static long long mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static long long wall(void) { return (long long)time(NULL) + g_test_clock_offset; }

/* The clock certificates are checked against: ours once it is set, else ours plus what the relay told us. */
static mbedtls_time_t cert_time(mbedtls_time_t *out)
{
    long long t = wall();
    if (t < CLOCK_SET) {
        pthread_mutex_lock(&g_lock);
        if (g_have_relay_time) t += g_relay_offset;
        pthread_mutex_unlock(&g_lock);
    }
    if (out) *out = (mbedtls_time_t)t;
    return (mbedtls_time_t)t;
}

static unsigned generation(void)
{
    pthread_mutex_lock(&g_lock);
    unsigned g = g_generation;
    pthread_mutex_unlock(&g_lock);
    return g;
}

/* ------------------------------------------------------------------------ one TLS connection */

typedef struct {
    int fd;
    mbedtls_ssl_context ssl;
    long long deadline;                       /* mono_ms() the current operation must end by; 0: none */
    unsigned gen;                             /* 0: not tied to a control session */
} conn_t;

static int cancelled(const conn_t *c) { return c->gen && c->gen != generation(); }

/* Blocks until the socket is ready, the deadline passes or the control session the connection belongs to ends. */
static int wait_fd(conn_t *c, short ev)
{
    for (;;) {
        int left = 1000;
        if (c->deadline) {
            long long l = c->deadline - mono_ms();
            if (l <= 0) return MBEDTLS_ERR_SSL_TIMEOUT;
            if (l < left) left = (int)l;
        }
        if (cancelled(c)) return IO_FAILED;
        struct pollfd p = { c->fd, ev, 0 };
        int r = poll(&p, 1, left);
        if (r > 0) return 0;
        if (r < 0 && errno != EINTR) return IO_FAILED;
    }
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    conn_t *c = ctx;
    for (;;) {
        int w = wait_fd(c, POLLIN);
        if (w) return w;
        ssize_t n = recv(c->fd, buf, len, 0);
        if (n >= 0) return (int)n;
        if (errno != EINTR && errno != EAGAIN) return IO_FAILED;
    }
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    conn_t *c = ctx;
    for (;;) {
        int w = wait_fd(c, POLLOUT);
        if (w) return w;
        ssize_t n = send(c->fd, buf, len, MSG_NOSIGNAL);
        if (n >= 0) return (int)n;
        if (errno != EINTR && errno != EAGAIN) return IO_FAILED;
    }
}

static void conn_close(conn_t *c)
{
    if (!c) return;
    mbedtls_ssl_free(&c->ssl);
    if (c->fd >= 0) close(c->fd);
    free(c);
}

/* Non-blocking TCP connect to "host:port" (IPv4 literal or name) within ms. The socket stays non-blocking. */
static int tcp_connect(const char *address, int ms)
{
    char host[128];
    const char *colon = strrchr(address, ':');
    if (!colon || colon == address || (size_t)(colon - address) >= sizeof(host)) return -1;
    memcpy(host, address, (size_t)(colon - address));
    host[colon - address] = 0;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, colon + 1, &hints, &res) != 0 || !res) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd >= 0) {
        int one = 1, idle = KEEPALIVE_MS / 1000, cnt = 3;
        (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
        (void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef TCP_KEEPIDLE
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &idle, sizeof(idle));
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#else
        (void)idle; (void)cnt;
#endif
        int ok = connect(fd, res->ai_addr, res->ai_addrlen) == 0;
        if (!ok && errno == EINPROGRESS) {
            struct pollfd p = { fd, POLLOUT, 0 };
            int err = 0;
            socklen_t el = sizeof(err);
            ok = poll(&p, 1, ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0;
        }
        if (!ok) { close(fd); fd = -1; }
    }
    freeaddrinfo(res);
    return fd;
}

/* TCP + TLS handshake with conf within CAMERA_SETUP_MS. NULL on any failure (one log line). */
static conn_t *tls_dial(const mbedtls_ssl_config *conf, unsigned gen, const char *what)
{
    long long t0 = mono_ms();
    conn_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->gen = gen;
    mbedtls_ssl_init(&c->ssl);
    c->fd = tcp_connect(g_address, CAMERA_SETUP_MS);
    if (c->fd < 0) { logf_("%s: no TCP connection to %s", what, g_address); conn_close(c); return NULL; }
    c->deadline = t0 + CAMERA_SETUP_MS;
    int r = mbedtls_ssl_setup(&c->ssl, conf);
    if (!r) r = mbedtls_ssl_set_hostname(&c->ssl, g_name);
    if (!r) {
        mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
        while ((r = mbedtls_ssl_handshake(&c->ssl)) == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {}
    }
    if (!r) {
        const char *alpn = mbedtls_ssl_get_alpn_protocol(&c->ssl);
        if (!alpn || strcmp(alpn, g_alpn[0]) != 0) r = MBEDTLS_ERR_SSL_NO_APPLICATION_PROTOCOL;
    }
    if (r) {
        uint32_t flags = mbedtls_ssl_get_verify_result(&c->ssl);
        logf_("%s: TLS handshake failed (-0x%04x, verify flags 0x%x)", what, (unsigned)-r, (unsigned)flags);
        conn_close(c);
        return NULL;
    }
    c->deadline = 0;
    /* the log lives in RAM on the camera and a server may ask for the status every few seconds: the control connection is
     * always logged, of the streams the first 20 and then every 100th */
    static unsigned streams;                  /* g_lock: ARMv5 has no atomic instructions */
    unsigned n = 0;
    if (gen) {
        pthread_mutex_lock(&g_lock);
        n = ++streams;
        pthread_mutex_unlock(&g_lock);
    }
    if (n <= 20 || n % 100 == 0) logf_("%s: TLS ready in %lld ms%s", what, mono_ms() - t0, n == 20 ? " (from now on every 100th stream is logged)" : "");
    return c;
}

static int tls_write_all(conn_t *c, const unsigned char *buf, size_t len, int ms)
{
    c->deadline = mono_ms() + ms;
    while (len) {
        int r = mbedtls_ssl_write(&c->ssl, buf, len);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r <= 0) { c->deadline = 0; return -1; }
        buf += r;
        len -= (size_t)r;
    }
    c->deadline = 0;
    return 0;
}

/* Application bytes: > 0, 0 at the peer's close, MBEDTLS_ERR_SSL_TIMEOUT when ms passed with nothing, < 0 else. */
static int tls_read(conn_t *c, unsigned char *buf, size_t cap, int ms)
{
    c->deadline = mono_ms() + ms;
    for (;;) {
        int r = mbedtls_ssl_read(&c->ssl, buf, cap);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;      /* not application data */
#endif
        c->deadline = 0;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
        return r;
    }
}

static int send_line(conn_t *c, const char *line)
{
    char b[96];
    int n = snprintf(b, sizeof(b), "%s\n", line);
    if (n <= 0 || n >= (int)sizeof(b)) return -1;
    return tls_write_all(c, (const unsigned char *)b, (size_t)n, SETUP_MS);
}

/* One protocol line without its newline, read a byte at a time so nothing after it is consumed. 1 a line, 0 nothing
 * arrived within ms (only when partial is still 0), -1 closed or invalid. *partial carries a line across calls. */
static int read_line(conn_t *c, char *line, size_t cap, size_t *partial, int ms)
{
    long long end = mono_ms() + ms;
    for (;;) {
        long long left = end - mono_ms();
        if (left <= 0) return *partial ? -1 : 0;
        unsigned char ch;
        int r = tls_read(c, &ch, 1, (int)left);
        if (r == MBEDTLS_ERR_SSL_TIMEOUT) return *partial ? -1 : 0;
        if (r != 1) return -1;
        if (ch == '\n') {
            if (!*partial) return -1;
            line[*partial] = 0;
            *partial = 0;
            return 1;
        }
        if (ch == '\r' || ch == 0 || *partial + 1 >= cap) return -1;
        line[(*partial)++] = (char)ch;
    }
}

static int expect_ok(conn_t *c)
{
    char line[64];
    size_t partial = 0;
    return read_line(c, line, sizeof(line), &partial, SETUP_MS) == 1 && !strcmp(line, "OK") ? 0 : -1;
}

/* ------------------------------------------------------------------------ the clock */

/* The Go client's relayTime(): with an unset clock, learn the time from the relay, authenticated by its key. */
static int learn_time(void)
{
    if (!g_have_pin) { logf_("the clock is unset and no -time-key-sha256 was given"); return -1; }
    conn_t *c = tls_dial(&g_conf_time, 0, "time");
    if (!c) return -1;
    int rc = -1;
    char line[64];
    size_t partial = 0;
    unsigned char spki[32];
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&c->ssl);
    /* nothing is trusted or sent before the key matches: the handshake itself ran without certificate checks */
    if (!peer || mbedtls_sha256(peer->pk_raw.p, peer->pk_raw.len, spki, 0) != 0 || memcmp(spki, g_pin, 32) != 0) {
        logf_("time: the relay's key does not match -time-key-sha256");
    } else if (send_line(c, "TIME") != 0 || read_line(c, line, sizeof(line), &partial, SETUP_MS) != 1 || strncmp(line, "TIME ", 5) != 0) {
        logf_("time: no answer to TIME");
    } else {
        char *end;
        long long t = strtoll(line + 5, &end, 10);
        if (*end || t < CLOCK_SET || t >= CLOCK_MAX) logf_("time: invalid relay time");
        else {
            pthread_mutex_lock(&g_lock);
            g_relay_offset = t - wall();
            g_have_relay_time = 1;
            pthread_mutex_unlock(&g_lock);
            uint32_t flags = 0;
            /* the full check the handshake skipped: chain to our CA, validity at the reported time, host name */
            int v = mbedtls_x509_crt_verify((mbedtls_x509_crt *)peer, &g_ca, NULL, g_name, &flags, NULL, NULL);
            if (v == 0 && flags == 0) { rc = 0; logf_("time: clock unset, relay time %lld accepted", t); }
            else {
                pthread_mutex_lock(&g_lock);
                g_have_relay_time = 0;
                pthread_mutex_unlock(&g_lock);
                logf_("time: the relay's certificate is not valid at its own time (flags 0x%x)", (unsigned)flags);
            }
        }
    }
    conn_close(c);
    return rc;
}

static conn_t *relay_dial(unsigned gen, const char *what)
{
    pthread_mutex_lock(&g_lock);
    int need = wall() < CLOCK_SET && !g_have_relay_time;
    pthread_mutex_unlock(&g_lock);
    if (need && learn_time() != 0) return NULL;
    return tls_dial(&g_conf, gen, what);
}

/* ------------------------------------------------------------------------ streams */

typedef struct { int port; unsigned gen; char id[33]; const char *service; } stream_t;

static int write_all_fd(int fd, const unsigned char *buf, size_t len, int ms, unsigned gen)
{
    long long end = mono_ms() + ms;
    while (len) {
        ssize_t n = send(fd, buf, len, MSG_NOSIGNAL);
        if (n > 0) { buf += n; len -= (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN) return -1;
        long long left = end - mono_ms();
        if (left <= 0 || gen != generation()) return -1;
        struct pollfd p = { fd, POLLOUT, 0 };
        (void)poll(&p, 1, left < 1000 ? (int)left : 1000);
    }
    return 0;
}

static void pump(conn_t *c, int local, unsigned gen)
{
    unsigned char *buf = malloc(16384);
    int tls_eof = 0, local_eof = 0;
    if (!buf) return;
    while (!(tls_eof && local_eof) && gen == generation()) {
        struct pollfd p[2] = { { local_eof ? -1 : local, POLLIN, 0 }, { tls_eof ? -1 : c->fd, POLLIN, 0 } };
        int pending = !tls_eof && mbedtls_ssl_get_bytes_avail(&c->ssl) > 0;
        if (poll(p, 2, pending ? 0 : 1000) < 0 && errno != EINTR) break;
        if (p[0].revents) {
            ssize_t n = recv(local, buf, 8192, 0);
            if (n > 0) {
                if (tls_write_all(c, buf, (size_t)n, RECORD_MS) != 0) break;
            } else if (n == 0) {
                local_eof = 1;                                    /* our half is done: tell the relay, keep reading */
                c->deadline = mono_ms() + SETUP_MS;
                (void)mbedtls_ssl_close_notify(&c->ssl);
                c->deadline = 0;
            } else if (errno != EINTR && errno != EAGAIN) break;
        }
        if (pending || p[1].revents) {
            int r = tls_read(c, buf, 16384, RECORD_MS);
            if (r > 0) {
                if (write_all_fd(local, buf, (size_t)r, RECORD_MS, gen) != 0) break;
            } else if (r == 0) {
                tls_eof = 1;
                (void)shutdown(local, SHUT_WR);
            } else break;
        }
    }
    free(buf);
}

static void *stream_thread(void *arg)
{
    stream_t *s = arg;
    char what[48];
    snprintf(what, sizeof(what), "stream %s", s->service);
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)s->port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int local = socket(AF_INET, SOCK_STREAM, 0);
    conn_t *c = NULL;
    if (local < 0 || connect(local, (struct sockaddr *)&to, sizeof(to)) != 0) {
        logf_("%s: nothing listens on 127.0.0.1:%d", what, s->port);
    } else {
        (void)fcntl(local, F_SETFD, FD_CLOEXEC);
        (void)fcntl(local, F_SETFL, fcntl(local, F_GETFL) | O_NONBLOCK);
        c = relay_dial(s->gen, what);
        char line[48];
        snprintf(line, sizeof(line), "DATA %s", s->id);
        if (c && (send_line(c, line) != 0 || expect_ok(c) != 0)) logf_("%s: the relay did not join it", what);
        else if (c) pump(c, local, s->gen);
    }
    conn_close(c);
    if (local >= 0) close(local);
    pthread_mutex_lock(&g_lock);
    g_streams--;
    pthread_mutex_unlock(&g_lock);
    free(s);
    return NULL;
}

static void start_stream(const char *service, const char *id, unsigned gen)
{
    int is_status = !strcmp(service, "status"), is_files = !strcmp(service, "files");
    int port = is_status ? g_status_port : is_files ? g_files_port : g_rtsp_port;
    pthread_mutex_lock(&g_lock);
    int room = g_streams < MAX_STREAMS;
    if (room) g_streams++;
    pthread_mutex_unlock(&g_lock);
    if (!room) { logf_("camera stream limit reached"); return; }
    stream_t *s = calloc(1, sizeof(*s));
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 96 * 1024);
    if (s) {
        s->port = port;
        s->gen = gen;
        memcpy(s->id, id, 32);                 /* control_session checked the length; calloc left the terminator */
        s->service = is_status ? "status" : is_files ? "files" : "rtsp";
    }
    if (!s || pthread_create(&t, &a, stream_thread, s) != 0) {
        logf_("stream %s: no thread", service);
        free(s);
        pthread_mutex_lock(&g_lock);
        g_streams--;
        pthread_mutex_unlock(&g_lock);
    }
    pthread_attr_destroy(&a);
}

/* ------------------------------------------------------------------------ the control session */

/* Returns why the session ended; *registered is set once the relay accepted it. */
static const char *control_session(int *registered)
{
    pthread_mutex_lock(&g_lock);
    unsigned gen = ++g_generation;            /* ends every stream of the session before */
    if (!gen) gen = ++g_generation;
    pthread_mutex_unlock(&g_lock);
    conn_t *c = relay_dial(0, "control");
    if (!c) return "no connection";
    const char *why = "closed by the relay";
    if (send_line(c, "REGISTER") != 0 || expect_ok(c) != 0) { conn_close(c); return "REGISTER refused"; }
    *registered = 1;
    logf_("relay control ready");
    long long last_rx = mono_ms(), last_ping = last_rx;
    char line[96];
    size_t partial = 0;
    for (;;) {
        long long now = mono_ms();
        if (now - last_rx > CONTROL_MS) { why = "no answer for 45 s"; break; }
        if (now - last_ping >= KEEPALIVE_MS) {
            if (send_line(c, "PING") != 0) { why = "PING not sent"; break; }
            last_ping = now;
        }
        long long wait = KEEPALIVE_MS - (now - last_ping);
        int r = read_line(c, line, sizeof(line), &partial, wait < 50 ? 50 : (int)wait);
        if (r == 0) continue;
        if (r < 0) break;
        last_rx = mono_ms();
        if (!strcmp(line, "PONG")) continue;
        char *service = line + 5, *id = strchr(service, ' ');
        if (strncmp(line, "DIAL ", 5) != 0 || !id || strlen(id + 1) != 32 || strchr(id + 1, ' ')) { why = "invalid relay request"; break; }
        *id++ = 0;
        if (strcmp(service, "status") != 0 && strcmp(service, "rtsp") != 0 && strcmp(service, "files") != 0) {
            /* a service of a newer relay: refuse that stream (the consumer times out), keep the session */
            logf_("unrecognized relay service, ignored");
            continue;
        }
        start_stream(service, id, gen);
    }
    conn_close(c);
    return why;
}

/* ------------------------------------------------------------------------ setup */

static int hex32(const char *s, unsigned char out[32])
{
    size_t n = strcspn(s, " \r\n");
    if (n != 64) return -1;
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1;
        out[i] = (unsigned char)v;
    }
    return 0;
}

static int rng(void *ctx, unsigned char *out, size_t len) { return mbedtls_ctr_drbg_random(ctx, out, len); }

static int tls_setup(void)
{
    int r;
    mbedtls_entropy_init(&g_entropy);
    mbedtls_ctr_drbg_init(&g_drbg);
    mbedtls_x509_crt_init(&g_ca);
    mbedtls_x509_crt_init(&g_cert);
    mbedtls_pk_init(&g_key);
    mbedtls_ssl_config_init(&g_conf);
    mbedtls_ssl_config_init(&g_conf_time);
    if (psa_crypto_init() != PSA_SUCCESS) { logf_("PSA crypto did not start"); return -1; }
    if ((r = mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy, (const unsigned char *)"camera-relay", 12)) != 0) {
        logf_("no entropy (-0x%04x)", (unsigned)-r);
        return -1;
    }
    if ((r = mbedtls_x509_crt_parse_file(&g_ca, g_ca_path)) != 0) { logf_("CA %s: -0x%04x", g_ca_path, (unsigned)-r); return -1; }
    if ((r = mbedtls_x509_crt_parse_file(&g_cert, g_cert_path)) != 0) { logf_("certificate %s: -0x%04x", g_cert_path, (unsigned)-r); return -1; }
    if ((r = mbedtls_pk_parse_keyfile(&g_key, g_key_path, NULL, rng, &g_drbg)) != 0) { logf_("key %s: -0x%04x", g_key_path, (unsigned)-r); return -1; }
    mbedtls_ssl_config *both[2] = { &g_conf, &g_conf_time };
    for (int i = 0; i < 2; i++) {
        mbedtls_ssl_config *c = both[i];
        if ((r = mbedtls_ssl_config_defaults(c, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) != 0 ||
            (r = mbedtls_ssl_conf_own_cert(c, &g_cert, &g_key)) != 0 ||
            (r = mbedtls_ssl_conf_alpn_protocols(c, g_alpn)) != 0) {
            logf_("TLS configuration: -0x%04x", (unsigned)-r);
            return -1;
        }
        mbedtls_ssl_conf_rng(c, rng, &g_drbg);
        mbedtls_ssl_conf_ca_chain(c, &g_ca, NULL);
        mbedtls_ssl_conf_min_tls_version(c, MBEDTLS_SSL_VERSION_TLS1_3);
        mbedtls_ssl_conf_max_tls_version(c, MBEDTLS_SSL_VERSION_TLS1_3);
    }
    mbedtls_ssl_conf_authmode(&g_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    /* the time-only connection: the handshake goes on whatever the certificate checks say (with an unset clock they
     * cannot pass), and learn_time() checks the relay's key itself before it sends or believes anything */
    mbedtls_ssl_conf_authmode(&g_conf_time, MBEDTLS_SSL_VERIFY_OPTIONAL);
    return 0;
}

static int usage(void)
{
    fprintf(stderr, "usage: camera-relay [camera] -address HOST:PORT -ca CA.pem -cert CERT.pem -key KEY.pem\n"
                    "                    [-server-name NAME] [-time-key-sha256 HEX]\n");
    return 2;
}

int main(int argc, char **argv)
{
    int i = 1;
    if (i < argc && !strcmp(argv[i], "camera")) i++;
    for (; i < argc; i++) {
        char *a = argv[i], *v = NULL, *eq;
        if (a[0] != '-') return usage();
        while (*a == '-') a++;
        if ((eq = strchr(a, '=')) != NULL) { *eq = 0; v = eq + 1; }
        else if (i + 1 < argc) v = argv[++i];
        else return usage();
        if (!strcmp(a, "address")) g_address = v;
        else if (!strcmp(a, "server-name")) g_name = v;
        else if (!strcmp(a, "ca")) g_ca_path = v;
        else if (!strcmp(a, "cert")) g_cert_path = v;
        else if (!strcmp(a, "key")) g_key_path = v;
        else if (!strcmp(a, "time-key-sha256")) { if (*v) { if (hex32(v, g_pin) != 0) { fprintf(stderr, "time key: expected a SHA-256 in hex\n"); return 2; } g_have_pin = 1; } }
        else if (!strcmp(a, "status-port")) g_status_port = atoi(v);          /* tests */
        else if (!strcmp(a, "rtsp-port")) g_rtsp_port = atoi(v);              /* tests */
        else if (!strcmp(a, "files-port")) g_files_port = atoi(v);            /* tests */
        else if (!strcmp(a, "test-clock-offset")) g_test_clock_offset = atoll(v); /* tests: an "unset" clock */
        else return usage();
    }
    if (!g_address || !g_ca_path || !g_cert_path || !g_key_path) return usage();
    if (!g_name) {
        const char *colon = strrchr(g_address, ':');
        size_t n = colon ? (size_t)(colon - g_address) : 0;
        if (n == 0 || n >= sizeof(g_name_buf)) return usage();
        memcpy(g_name_buf, g_address, n);
        g_name_buf[n] = 0;
        g_name = g_name_buf;
    }
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    mbedtls_platform_set_time(cert_time);
    if (tls_setup() != 0) return 1;
    int delay = 1000;
    for (;;) {
        long long started = mono_ms();
        int registered = 0;
        const char *why = control_session(&registered);
        long long lasted = mono_ms() - started;
        logf_("relay control closed: %s; retry in %d s", why, delay / 1000);
        usleep((useconds_t)delay * 1000);
        /* as the Go client: a session that held starts the backoff again, a quick failure doubles it up to 15 s */
        delay = registered && lasted > CONTROL_MS ? 1000 : delay * 2 > 15000 ? 15000 : delay * 2;
    }
}
