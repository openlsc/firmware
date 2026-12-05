/* Credential store, see cred.h. No printing in this file: the password never
 * reaches a log, and neither does anything derived from it. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cred.h"

/* ------------------------------------------------------------------------
 * Clocks
 * ------------------------------------------------------------------------ */
static int64_t default_mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
int64_t (*cred_mono_us)(void) = default_mono_us;

/* ------------------------------------------------------------------------
 * State
 * ------------------------------------------------------------------------ */
typedef struct {
    ino_t ino;
    off_t size;
    time_t mtime;
    long mtime_ns;
    mode_t mode;
    uid_t uid;
} sig_t;

/* Failed logins of one peer address: lockout, see cred_peer_locked. */
typedef struct {
    uint32_t ip;                     /* network order; 0 = free */
    unsigned fails;
    int64_t last_us, until_us;
} peer_t;

/* One mutex around every public entry point (any thread may come here). Lock
 * order: cred, then rtsp_auth. Nothing below sleeps: the limiter delay is returned to the caller. */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&g_mu)
#define UNLOCK() pthread_mutex_unlock(&g_mu)

static struct {
    const char *path;
    rtsp_auth_db_t own;              /* limiter and htdigest db when none is bound */
    rtsp_auth_db_t *limiter;
    bool inited;
    bool loaded;
    int64_t next_check_us;
    cred_state_t state;
    const char *problem;
    sig_t sig;
    char user[CRED_USER_MAX + 1];
    char pass[CRED_PASS_MAX + 1];
    peer_t peers[CRED_PEERS];
} S;

static void wipe(void *p, size_t n)
{
    volatile uint8_t *v = p;
    while (n--) *v++ = 0;
}

static void init_l(const char *path, rtsp_auth_db_t *limiter)
{
    wipe(&S, sizeof(S));
    S.path = path ? path : CRED_PATH;
    rtsp_auth_db_init(&S.own, RTSP_AUTH_PATH);
    S.limiter = limiter ? limiter : &S.own;
    S.inited = true;
    S.state = CRED_ABSENT;
    S.problem = "";
}

void cred_init(const char *path, rtsp_auth_db_t *limiter)
{
    LOCK();
    init_l(path, limiter);
    UNLOCK();
}

/* ------------------------------------------------------------------------
 * File
 * ------------------------------------------------------------------------ */
static bool user_ok(const char *u, size_t n)
{
    if (n < 1 || n > CRED_USER_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        char ch = u[i];
        bool okc = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                   ch == '.' || ch == '_' || ch == '@' || ch == '+' || ch == '-';
        if (!okc) return false;
    }
    return true;
}

static bool pass_ok(const char *p, size_t n)
{
    if (n < 1 || n > CRED_PASS_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)p[i];
        if (ch < 0x20 || ch == 0x7f) return false;
    }
    return true;
}

int cred_parse(const char *text, size_t len, char *user, char *pass)
{
    bool have_u = false, have_p = false;
    char u[CRED_USER_MAX + 1], p[CRED_PASS_MAX + 1];
    int rc = -1;
    if (len > CRED_FILE_MAX) return -1;
    size_t i = 0;
    while (i < len) {
        size_t e = i;
        while (e < len && text[e] != '\n') e++;
        const char *line = text + i;
        size_t ll = e - i;
        i = e < len ? e + 1 : e;
        if (ll == 0 || line[0] == '#') continue;
        const char *eq = memchr(line, '=', ll);
        if (!eq) goto out;
        size_t kl = (size_t)(eq - line), vl = ll - kl - 1;
        const char *v = eq + 1;
        if (kl == 4 && memcmp(line, "user", 4) == 0) {
            if (have_u || !user_ok(v, vl)) goto out;
            memcpy(u, v, vl);
            u[vl] = '\0';
            have_u = true;
        } else if (kl == 4 && memcmp(line, "pass", 4) == 0) {
            if (have_p || !pass_ok(v, vl)) goto out;
            memcpy(p, v, vl);
            p[vl] = '\0';
            have_p = true;
        } else {
            goto out;
        }
    }
    if (have_u && have_p) {
        memcpy(user, u, strlen(u) + 1);
        memcpy(pass, p, strlen(p) + 1);
        rc = 0;
    }
out:
    wipe(p, have_p ? sizeof(p) : 0);
    return rc;
}

static void sig_of(const struct stat *st, sig_t *s)
{
    s->ino = st->st_ino;
    s->size = st->st_size;
    s->mtime = st->st_mtim.tv_sec;
    s->mtime_ns = st->st_mtim.tv_nsec;
    s->mode = st->st_mode;
    s->uid = st->st_uid;
}

static void set_state(cred_state_t st, const char *problem)
{
    S.state = st;
    S.problem = problem;
    if (st != CRED_OK) {
        wipe(S.user, sizeof(S.user));
        wipe(S.pass, sizeof(S.pass));
    }
}

static void load(void)
{
    int fd = open(S.path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) set_state(CRED_ABSENT, "");
        else set_state(CRED_INVALID, "cannot open the file");
        memset(&S.sig, 0, sizeof(S.sig));
        S.loaded = true;
        return;
    }
    struct stat st;
    char buf[CRED_FILE_MAX + 1];
    ssize_t n = 0;
    if (fstat(fd, &st) != 0) {
        close(fd);
        set_state(CRED_INVALID, "cannot stat the file");
        S.loaded = true;
        return;
    }
    sig_of(&st, &S.sig);
    S.loaded = true;
    if (!S_ISREG(st.st_mode)) set_state(CRED_INVALID, "not a regular file");
    else if (st.st_mode & 077) set_state(CRED_INVALID, "permissions too open (must be 0600)");
    else if (st.st_uid != 0 && st.st_uid != geteuid()) set_state(CRED_INVALID, "wrong owner");
    else if (st.st_size > CRED_FILE_MAX) set_state(CRED_INVALID, "file too large");
    else {
        ssize_t r;
        while (n < (ssize_t)sizeof(buf) && (r = read(fd, buf + n, sizeof(buf) - (size_t)n)) != 0) {
            if (r < 0) {
                if (errno == EINTR) continue;
                n = -1;
                break;
            }
            n += r;
        }
        char user[CRED_USER_MAX + 1], pass[CRED_PASS_MAX + 1];
        if (n < 0) set_state(CRED_INVALID, "cannot read the file");
        else if (cred_parse(buf, (size_t)n, user, pass) != 0) set_state(CRED_INVALID, "bad format");
        else {
            memcpy(S.user, user, sizeof(S.user));
            memcpy(S.pass, pass, sizeof(S.pass));
            set_state(CRED_OK, "");
        }
        wipe(pass, sizeof(pass));
    }
    wipe(buf, sizeof(buf));
    close(fd);
}

static cred_state_t refresh_l(bool force)
{
    if (!S.inited) init_l(NULL, NULL);
    int64_t now = cred_mono_us();
    if (S.loaded && !force && now < S.next_check_us) return S.state;
    S.next_check_us = now + CRED_RECHECK_US;
    struct stat st;
    if (S.loaded && !force) {
        if (lstat(S.path, &st) == 0) {
            sig_t s;
            sig_of(&st, &s);
            if (memcmp(&s, &S.sig, sizeof(s)) == 0) return S.state;
        } else if (S.state == CRED_ABSENT && (errno == ENOENT || errno == ENOTDIR)) {
            return S.state;
        }
    }
    load();
    return S.state;
}

cred_state_t cred_refresh(bool force)
{
    LOCK();
    cred_state_t st = refresh_l(force);
    UNLOCK();
    return st;
}

const char *cred_problem(void)
{
    LOCK();
    const char *p = S.problem ? S.problem : ""; /* always a string literal */
    UNLOCK();
    return p;
}

bool cred_get_user(char *out, size_t cap)
{
    bool ok = false;
    LOCK();
    if (refresh_l(false) == CRED_OK && cap > strlen(S.user)) {
        memcpy(out, S.user, strlen(S.user) + 1);
        ok = true;
    } else if (cap) {
        out[0] = '\0';
    }
    UNLOCK();
    return ok;
}

bool cred_have_plain(void)
{
    LOCK();
    bool ok = refresh_l(false) == CRED_OK;
    UNLOCK();
    return ok;
}

/* ------------------------------------------------------------------------
 * Shared failure limiter
 * ------------------------------------------------------------------------ */
static int finish(int ok, unsigned *delay_ms)
{
    if (ok) {
        rtsp_auth_note_success(S.limiter);
        if (delay_ms) *delay_ms = 0;
        return 1;
    }
    unsigned d = rtsp_auth_note_failure(S.limiter, cred_mono_us());
    if (delay_ms) *delay_ms = d;
    return 0;
}

void cred_note_failure(unsigned *delay_ms)
{
    LOCK();
    if (!S.inited) init_l(NULL, NULL);
    finish(0, delay_ms);
    UNLOCK();
}

/* ------------------------------------------------------------------------
 * HTTP Digest, through rtsp_auth.c
 * ------------------------------------------------------------------------ */
int cred_check_http_digest(const char *method, const char *hdr, size_t hdr_len,
                           rtsp_auth_digest_t *d, unsigned *delay_ms)
{
    LOCK();
    if (!S.inited) init_l(NULL, NULL);
    rtsp_auth_db_refresh(S.limiter);
    int r = finish(rtsp_auth_digest_verify(S.limiter, method, hdr, hdr_len, d) == 1, delay_ms);
    UNLOCK();
    return r;
}

rtsp_auth_mode_t cred_auth_mode(void)
{
    LOCK();
    if (!S.inited) init_l(NULL, NULL);
    rtsp_auth_mode_t m = rtsp_auth_db_refresh(S.limiter);
    UNLOCK();
    return m;
}

bool cred_auth_enabled(void) { return cred_auth_mode() != RTSP_AUTH_OFF; }

/* ------------------------------------------------------------------------
 * Per-peer lockout
 * ------------------------------------------------------------------------ */
static unsigned lock_ms(unsigned fails)
{
    if (fails < CRED_PEER_FREE_FAILS) return 0;
    unsigned sh = fails - CRED_PEER_FREE_FAILS;
    unsigned ms = 1000u << (sh > 4 ? 4 : sh);        /* 1, 2, 4, 8, 16 s */
    return ms;
}

static peer_t *peer_find(uint32_t ip, int64_t now, bool create)
{
    peer_t *free_e = NULL, *old = NULL;
    for (unsigned i = 0; i < CRED_PEERS; i++) {
        peer_t *p = &S.peers[i];
        if (p->ip && now - p->last_us > CRED_PEER_FORGET_US && now >= p->until_us) p->ip = 0;
        if (p->ip == ip && ip) return p;
        if (!p->ip) { if (!free_e) free_e = p; }
        else if (!old || p->last_us < old->last_us) old = p;
    }
    if (!create) return NULL;
    peer_t *p = free_e ? free_e : old;
    memset(p, 0, sizeof(*p));
    p->ip = ip;
    p->last_us = now;
    return p;
}

bool cred_peer_locked(uint32_t ip, unsigned *retry_ms)
{
    LOCK();
    if (!S.inited) init_l(NULL, NULL);
    int64_t now = cred_mono_us();
    peer_t *p = peer_find(ip, now, false);
    bool lk = p && now < p->until_us;
    if (retry_ms) *retry_ms = lk ? (unsigned)((p->until_us - now + 999) / 1000) : 0;
    UNLOCK();
    return lk;
}

void cred_peer_failed(uint32_t ip)
{
    LOCK();
    if (!S.inited) init_l(NULL, NULL);
    int64_t now = cred_mono_us();
    peer_t *p = peer_find(ip, now, true);
    if (p->fails < 1000) p->fails++;
    p->last_us = now;
    unsigned ms = lock_ms(p->fails);
    if (ms) p->until_us = now + (int64_t)ms * 1000;
    UNLOCK();
}

void cred_peer_ok(uint32_t ip)
{
    LOCK();
    if (!S.inited) init_l(NULL, NULL);
    peer_t *p = peer_find(ip, cred_mono_us(), false);
    if (p) p->ip = 0;
    UNLOCK();
}
