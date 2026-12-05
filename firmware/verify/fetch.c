/* openlsc-verify --fetch URL OUT MAX: the OTA download on cameras whose BusyBox has no wget (the indoor camera's stock
 * BusyBox has none). Plain HTTP/1.0 GET, no TLS: the image it fetches is checked by its signature afterwards, so the
 * transport adds nothing to its integrity. Follows up to 3 redirects to other http:// URLs and refuses one to https
 * (serve the update URL without the HTTP-to-HTTPS redirect). The body goes to OUT (created 0600, truncated); more
 * than MAX bytes, a body shorter than its Content-Length or a status other than 200 is a failure, and OUT is then
 * removed. Exit 0 ok, 1 failure (one line on stderr), 2 usage. 30 s without data or 600 s in all ends it. */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "fetch.h"

#define MAX_REDIRECTS 3
#define HEAD_MAX 8192
#define URL_MAX 512

static int fail(const char *why, const char *detail)
{
    fprintf(stderr, "fetch: %s%s%s\n", why, detail ? ": " : "", detail ? detail : "");
    return 1;
}

/* split http://HOST[:PORT]/PATH; 0 ok, -1 not an http URL we take */
static int split_url(const char *url, char *host, size_t hl, char *port, size_t pl, char *path, size_t ptl)
{
    if (strncmp(url, "http://", 7) != 0) return -1;
    const char *h = url + 7, *slash = strchr(h, '/');
    size_t n = slash ? (size_t)(slash - h) : strlen(h);
    if (!n || n >= hl) return -1;
    memcpy(host, h, n);
    host[n] = 0;
    if (strchr(host, '@') || host[0] == '[') return -1; /* no user info, no IPv6 literals */
    char *colon = strchr(host, ':');
    snprintf(port, pl, "80");
    if (colon) {
        *colon = 0;
        if (!colon[1] || strlen(colon + 1) >= pl || strspn(colon + 1, "0123456789") != strlen(colon + 1)) return -1;
        snprintf(port, pl, "%s", colon + 1);
    }
    if (!*host) return -1;
    const char *p = slash ? slash : "/";
    if (strlen(p) >= ptl) return -1;
    for (const char *c = p; *c; c++)
        if ((unsigned char)*c <= ' ' || *c == 0x7f) return -1;
    snprintf(path, ptl, "%s", p);
    return 0;
}

static int dial(const char *host, const char *port)
{
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv = {30, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int send_all(int fd, const char *b, size_t n)
{
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        b += w;
        n -= (size_t)w;
    }
    return 0;
}

/* header VALUE of NAME in the header block (lines end in \r\n), copied into out; 0 found */
static int header(const char *head, const char *name, char *out, size_t ol)
{
    size_t nl = strlen(name);
    for (const char *l = strstr(head, "\r\n"); l && l[2]; l = strstr(l + 2, "\r\n")) {
        const char *s = l + 2;
        if (!strncasecmp(s, name, nl) && s[nl] == ':') {
            s += nl + 1;
            while (*s == ' ' || *s == '\t') s++;
            const char *e = strstr(s, "\r\n");
            size_t n = e ? (size_t)(e - s) : strlen(s);
            while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
            if (n >= ol) return -1;
            memcpy(out, s, n);
            out[n] = 0;
            return 0;
        }
    }
    return -1;
}

int fetch_main(const char *url_in, const char *out, const char *max_s)
{
    char *e;
    errno = 0;
    unsigned long long max = strtoull(max_s, &e, 10);
    if (errno || *e || !*max_s || !max) return 2;
    signal(SIGPIPE, SIG_IGN);
    alarm(600);
    char url[URL_MAX];
    if (strlen(url_in) >= sizeof url) return fail("url too long", NULL);
    snprintf(url, sizeof url, "%s", url_in);
    for (int hop = 0;; hop++) {
        char host[256], port[8], path[URL_MAX];
        if (!strncmp(url, "https://", 8)) return fail(hop ? "redirected to https, which this downloader cannot fetch" : "https is not supported", url);
        if (split_url(url, host, sizeof host, port, sizeof port, path, sizeof path)) return fail("not an http:// URL", url);
        int fd = dial(host, port);
        if (fd < 0) return fail("cannot connect", host);
        char req[URL_MAX + 384];
        int rl = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s%s%s\r\nUser-Agent: openlsc-fetch\r\nConnection: close\r\n\r\n",
                          path, host, strcmp(port, "80") ? ":" : "", strcmp(port, "80") ? port : "");
        if (rl < 0 || (size_t)rl >= sizeof req || send_all(fd, req, (size_t)rl)) { close(fd); return fail("cannot send the request", NULL); }
        char head[HEAD_MAX + 1];
        size_t hn = 0;
        char *end = NULL;
        while (!end) {
            if (hn == HEAD_MAX) { close(fd); return fail("response header too long", NULL); }
            ssize_t r = read(fd, head + hn, HEAD_MAX - hn);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { close(fd); return fail("no response", r < 0 ? strerror(errno) : "connection closed"); }
            hn += (size_t)r;
            head[hn] = 0;
            end = strstr(head, "\r\n\r\n");
        }
        size_t body0 = (size_t)(end + 4 - head);
        end[2] = 0; /* the header block keeps its last \r\n, so header() sees every line */
        int status = 0;
        if (sscanf(head, "HTTP/%*d.%*d %d", &status) != 1) { close(fd); return fail("not an HTTP response", NULL); }
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            close(fd);
            char loc[URL_MAX];
            if (header(head, "Location", loc, sizeof loc)) return fail("redirect without a usable Location", NULL);
            if (hop + 1 > MAX_REDIRECTS) return fail("too many redirects", NULL);
            if (loc[0] == '/') { /* a path on the same server */
                char next[URL_MAX];
                int n = snprintf(next, sizeof next, "http://%s%s%s%s", host, strcmp(port, "80") ? ":" : "", strcmp(port, "80") ? port : "", loc);
                if (n < 0 || (size_t)n >= sizeof next) return fail("redirect too long", NULL);
                snprintf(url, sizeof url, "%s", next);
            } else snprintf(url, sizeof url, "%s", loc);
            continue;
        }
        if (status != 200) { close(fd); char s[16]; snprintf(s, sizeof s, "%d", status); return fail("HTTP status", s); }
        long long clen = -1;
        char cl[32];
        if (!header(head, "Content-Length", cl, sizeof cl)) {
            errno = 0;
            clen = strtoll(cl, &e, 10);
            if (errno || *e || clen < 0) { close(fd); return fail("bad Content-Length", cl); }
            if ((unsigned long long)clen > max) { close(fd); return fail("image larger than expected", cl); }
        }
        int of = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (of < 0) { close(fd); return fail("cannot create", out); }
        unsigned long long got = 0;
        int rc = 0;
        const char *why = NULL;
        if (hn > body0) {
            got = hn - body0;
            if (got > max) { rc = 1; why = "image larger than expected"; }
            else if (send_all(of, head + body0, (size_t)got)) { rc = 1; why = "write failed"; }
        }
        static char buf[16384];
        while (!rc) {
            ssize_t r = read(fd, buf, sizeof buf);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) { rc = 1; why = "read failed (timeout?)"; break; }
            if (r == 0) break;
            got += (unsigned long long)r;
            if (got > max) { rc = 1; why = "image larger than expected"; break; }
            if (send_all(of, buf, (size_t)r)) { rc = 1; why = "write failed"; break; }
        }
        close(fd);
        if (close(of) && !rc) { rc = 1; why = "write failed"; }
        if (!rc && clen >= 0 && got != (unsigned long long)clen) { rc = 1; why = "connection closed before the end of the image"; }
        if (rc) { unlink(out); return fail(why, NULL); }
        return 0;
    }
}
