/* setupd: the installer's web UI. Serves one page, validates the settings, hands them to the install script and
 * reports its progress. Optionally runs a DHCP server on the access point interface (solar: stock has no udhcpd).
 *
 *   setupd -d DIR [-p PORT] [-D IFACE,SERVER_IP,FIRST_IP,COUNT]
 *
 * DIR holds:  info           key=value facts gathered by the camera script (model, mac, mode, features, ...)
 *             scan           optional, "ssid<TAB>rssi" lines from a Wi-Fi scan before the AP came up
 *             install.sh     run as "sh install.sh DIR" once the form is accepted (absent: POST /api/install refused)
 *             backup.sh      run as "sh backup.sh DIR" for a flash backup without install (POST /api/backup)
 *             restore.sh     optional, run as "sh restore.sh DIR" to write the original firmware back (POST /api/restore,
 *                            refused without the file)
 * and receives answers, install.log. Nothing secret is ever logged by setupd. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dhcp.h"
#include "fields.h"
#include "form.h"
#include "http_srv.h"
#include "ui_html.h"

static const char *g_dir = ".";
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_pid;          /* install job, 0 = none started */
static int g_exit = -1;      /* exit status once finished */
static const char *g_job = ""; /* "install", "backup" or "restore" */

/* ---- small helpers ---- */

static char *read_small(const char *name, size_t max, size_t *len_out)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    off_t size = lseek(fd, 0, SEEK_END);
    off_t start = size > (off_t)max ? size - (off_t)max : 0;     /* the tail of a long file */
    lseek(fd, start, SEEK_SET);
    char *buf = malloc(max + 1);
    size_t len = 0;
    if (buf) {
        ssize_t r;
        while (len < max && (r = read(fd, buf + len, max - len)) > 0) len += (size_t)r;
        buf[len] = 0;
    }
    close(fd);
    if (len_out) *len_out = len;
    return buf;
}

typedef struct { char *p; size_t len, cap; } sbuf_t;

static void sb_add(sbuf_t *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = (b->len + n + 1) * 2;
        char *p = realloc(b->p, cap);
        if (!p) return;
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}
static void sb_str(sbuf_t *b, const char *s) { sb_add(b, s, strlen(s)); }

static void sb_json(sbuf_t *b, const char *s, size_t n)
{
    sb_add(b, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char esc[8];
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; sb_add(b, esc, 2); }
        else if (c == '\n') sb_add(b, "\\n", 2);
        else if (c < 0x20 || c >= 0x7f) { snprintf(esc, sizeof esc, "\\u%04x", c < 0x7f ? c : '?'); sb_add(b, esc, 6); }
        else sb_add(b, (const char *)&c, 1);
    }
    sb_add(b, "\"", 1);
}

/* Send b as the body; ownership moves into the response. */
static void send_json(http_resp_t *r, int status, sbuf_t *b)
{
    char *mem = http_resp_alloc(r, b->len + 1);
    http_resp_set(r, status, "application/json");
    if (mem) { memcpy(mem, b->p, b->len); http_resp_body_mem(r, mem, b->len); }
    http_resp_header(r, "Cache-Control", "no-store");
    free(b->p);
}

static void send_msg(http_resp_t *r, int status, const char *key, const char *msg)
{
    sbuf_t b = {0};
    sb_str(&b, "{\"");
    sb_str(&b, key);
    sb_str(&b, "\":");
    sb_json(&b, msg, strlen(msg));
    sb_str(&b, "}");
    send_json(r, status, &b);
}

static void reap(void)
{
    if (g_pid <= 0 || g_exit >= 0) return;
    int st;
    if (waitpid(g_pid, &st, WNOHANG) == g_pid) g_exit = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

/* ---- handlers ---- */

/* Fork "sh DIR/NAME DIR" with its output in install.log. Called with g_lock held; unlocks it and answers. */
static void start_job(http_resp_t *r, const char *name)
{
    char script[256], logp[256];
    snprintf(script, sizeof script, "%s/%s", g_dir, name);
    snprintf(logp, sizeof logp, "%s/install.log", g_dir);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(logp, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) { dup2(nul, 0); if (nul > 0) close(nul); }
        setsid();
        execl("/bin/sh", "sh", script, g_dir, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        pthread_mutex_unlock(&g_lock);
        send_msg(r, 500, "error", "cannot start the job");
        return;
    }
    g_pid = pid;
    g_job = !strcmp(name, "backup.sh") ? "backup" : !strcmp(name, "restore.sh") ? "restore" : "install";
    pthread_mutex_unlock(&g_lock);
    send_msg(r, 202, "ok", "started");
}


/* 1 when DIR/name exists: the camera script puts only the jobs this card does into DIR. */
static int have_script(const char *name)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    return access(path, R_OK) == 0;
}

static void h_page(const http_req_t *q, http_resp_t *r, void *u)
{
    (void)q; (void)u;
    http_resp_set(r, 200, "text/html; charset=utf-8");
    http_resp_body_mem(r, ui_html, ui_html_len);
}

/* info (key=value lines) as a JSON object of strings, plus the scan list. */
static void h_info(const http_req_t *q, http_resp_t *r, void *u)
{
    (void)q; (void)u;
    sbuf_t b = {0};
    sb_str(&b, "{");
    char *info = read_small("info", 4096, NULL);
    int first = 1;
    for (char *line = info ? strtok(info, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char *eq = strchr(line, '=');
        if (!eq || eq == line) continue;
        if (!first) sb_str(&b, ",");
        first = 0;
        sb_json(&b, line, (size_t)(eq - line));
        sb_str(&b, ":");
        sb_json(&b, eq + 1, strlen(eq + 1));
    }
    free(info);
    sb_str(&b, first ? "\"scan\":[" : ",\"scan\":[");
    char *scan = read_small("scan", 8192, NULL);
    first = 1;
    for (char *line = scan ? strtok(scan, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char *tab = strchr(line, '\t');
        size_t n = tab ? (size_t)(tab - line) : strlen(line);
        if (!n) continue;
        if (!first) sb_str(&b, ",");
        first = 0;
        sb_str(&b, "{\"ssid\":");
        sb_json(&b, line, n);
        sb_str(&b, ",\"rssi\":");
        sb_json(&b, tab ? tab + 1 : "", tab ? strlen(tab + 1) : 0);
        sb_str(&b, "}");
    }
    free(scan);
    pthread_mutex_lock(&g_lock);
    reap();
    sb_str(&b, g_pid ? "],\"started\":true" : "],\"started\":false");
    sb_str(&b, ",\"job\":\"");
    sb_str(&b, g_job);
    sb_str(&b, "\"}");
    pthread_mutex_unlock(&g_lock);
    send_json(r, 200, &b);
}


static void h_install(const http_req_t *q, http_resp_t *r, void *u)
{
    (void)u;
    if (!q->content_type || strncmp(q->content_type, "application/x-www-form-urlencoded", 33)) {
        send_msg(r, 415, "error", "form expected");
        return;
    }
    if (!have_script("install.sh")) {
        send_msg(r, 409, "error", "this card does not install anything");
        return;
    }
    pthread_mutex_lock(&g_lock);
    if (g_pid) {
        pthread_mutex_unlock(&g_lock);
        send_msg(r, 409, "error", "the installation has already started");
        return;
    }
    form_t fm;
    if (form_parse(&fm, q->body ? q->body : "", q->body_len)) {
        pthread_mutex_unlock(&g_lock);
        send_msg(r, 400, "error", "malformed form");
        return;
    }
    char *info = read_small("info", 4096, NULL);
    const char *features = "";
    for (char *line = info ? strtok(info, "\n") : NULL; line; line = strtok(NULL, "\n"))
        if (!strncmp(line, "features=", 9)) features = line + 9;
    const char *err = answers_write(g_dir, &fm, features);
    form_free(&fm);
    free(info);
    if (err) {
        pthread_mutex_unlock(&g_lock);
        send_msg(r, 400, "error", err);
        return;
    }
    start_job(r, "install.sh");
}

/* Flash backup only: no settings, no writes to the camera. Allowed in every mode; the page offers it when the
 * firmware is unknown and on the backup card. The body must carry confirm=1 like the install form. With u set it serves
 * POST /api/restore the same way, running u ("restore.sh") instead. */
static void h_backup(const http_req_t *q, http_resp_t *r, void *u)
{
    const char *script = u ? (const char *)u : "backup.sh";
    form_t fm;
    if (!have_script(script)) {
        send_msg(r, 409, "error", "this card cannot do that on this camera");
        return;
    }
    if (!q->content_type || strncmp(q->content_type, "application/x-www-form-urlencoded", 33) ||
        form_parse(&fm, q->body ? q->body : "", q->body_len)) {
        send_msg(r, 400, "error", "form expected");
        return;
    }
    const char *c = form_get(&fm, "confirm");
    int ok = c && !strcmp(c, "1");
    form_free(&fm);
    if (!ok) {
        send_msg(r, 400, "error", "confirm first");
        return;
    }
    pthread_mutex_lock(&g_lock);
    if (g_pid) {
        pthread_mutex_unlock(&g_lock);
        send_msg(r, 409, "error", "a job has already started");
        return;
    }
    start_job(r, script);
}

static void h_status(const http_req_t *q, http_resp_t *r, void *u)
{
    (void)q; (void)u;
    sbuf_t b = {0};
    pthread_mutex_lock(&g_lock);
    reap();
    char num[24];
    sb_str(&b, "{\"started\":");
    sb_str(&b, g_pid ? "true" : "false");
    sb_str(&b, ",\"job\":\"");
    sb_str(&b, g_job);
    sb_str(&b, "\",\"exit\":");
    if (g_exit >= 0) { snprintf(num, sizeof num, "%d", g_exit); sb_str(&b, num); } else sb_str(&b, "null");
    pthread_mutex_unlock(&g_lock);
    size_t len = 0;
    char *log = read_small("install.log", 6000, &len);
    sb_str(&b, ",\"log\":");
    sb_json(&b, log ? log : "", log ? len : 0);
    free(log);
    sb_str(&b, "}");
    send_json(r, 200, &b);
}

/* ---- main ---- */

static int parse_dhcp(const char *arg, char *iface, size_t cap, dhcp_pool_t *p)
{
    char tmp[128], *f[4];
    if (strlen(arg) >= sizeof tmp) return -1;
    strcpy(tmp, arg);
    int n = 0;
    for (char *s = strtok(tmp, ","); s && n < 4; s = strtok(NULL, ",")) f[n++] = s;
    if (n != 4 || strlen(f[0]) >= cap) return -1;
    strcpy(iface, f[0]);
    memset(p, 0, sizeof *p);
    if (inet_pton(AF_INET, f[1], &p->server) != 1 || inet_pton(AF_INET, f[2], &p->first) != 1) return -1;
    p->count = atoi(f[3]);
    if (p->count < 1 || p->count > DHCP_LEASES) return -1;
    return 0;
}

int main(int argc, char **argv)
{
    int port = 80, opt;
    char iface[32] = "";
    static dhcp_pool_t pool;
    while ((opt = getopt(argc, argv, "d:p:D:")) != -1) {
        switch (opt) {
        case 'd': g_dir = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 'D':
            if (parse_dhcp(optarg, iface, sizeof iface, &pool)) {
                fprintf(stderr, "setupd: -D IFACE,SERVER_IP,FIRST_IP,COUNT\n");
                return 2;
            }
            break;
        default:
            fprintf(stderr, "usage: setupd -d DIR [-p PORT] [-D IFACE,SERVER_IP,FIRST_IP,COUNT]\n");
            return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    http_srv_route("/", HTTP_M_GET, h_page, NULL);
    http_srv_route("/api/info", HTTP_M_GET, h_info, NULL);
    http_srv_route("/api/install", HTTP_M_POST, h_install, NULL);
    http_srv_route("/api/backup", HTTP_M_POST, h_backup, NULL);
    /* Back to the original firmware: same confirm rule as the backup; restore.sh is there only when the facts offer it. */
    http_srv_route("/api/restore", HTTP_M_POST, h_backup, (void *)"restore.sh");
    http_srv_route("/api/status", HTTP_M_GET, h_status, NULL);
    if (http_srv_start(port)) {
        fprintf(stderr, "setupd: cannot listen on port %d: %s\n", port, strerror(errno));
        return 1;
    }
    fprintf(stderr, "setupd: listening on port %d\n", http_srv_port());
    if (iface[0]) {
        if (dhcp_serve(iface, &pool)) fprintf(stderr, "setupd: dhcp on %s failed: %s\n", iface, strerror(errno));
    }
    for (;;) pause();
}
