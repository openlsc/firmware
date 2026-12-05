#include "rec.h"

#ifdef AK_BOARD_AV100
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ak_rtsp.h"
#include "cfg_file.h"
#include "g711.h"
#include "md.h"
#include "rec_logic.h"
#include "rtp_clock.h"
#include "timesync.h"

#define REC_CONF     "/etc/config/openlsc/rec"
#define CARD         "/tmp/sdcard"
#define Q_BYTES      (1536 * 1024)
#define MAX_ENTRIES  8192
#define FILE_PORT    8092
#define TICK_MS      100
#define FSYNC_MS     5000
#define SPACE_MS     10000
#define SERVE_HOLD_MS 30000
#define SUSPEND_MS   30000

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cond = PTHREAD_COND_INITIALIZER;   /* data queued, close requested */
static pthread_cond_t  g_done = PTHREAD_COND_INITIALIZER;   /* a clip was closed */

/* settings */
static int g_enabled = 1, g_reserve_mb = 0, g_post_s = 5, g_max_s = 60;

/* producer side (under g_lock) */
static rq_t g_q;
static volatile int g_on;        /* a clip is open: producers queue */
static int g_start_req;          /* the next rec_video() picks the lead-in start */
static int g_following;          /* video comes from the lead-in ring, by sequence number */
static uint32_t g_cursor;
static unsigned g_dropped_total;

/* writer side */
static int g_started;
static const char *g_state = "off";
static rec_entry_t *g_e;
static int g_n;
static unsigned g_rotated;
static uint64_t g_free, g_total;
static int g_close_req;
static int64_t g_suspend_until, g_serve_until;
static rec_sm_t g_sm;
static uint32_t g_boot_id;
static unsigned g_seq;

/* card health (writer thread; read under g_lock) */
static const char *g_card = "missing";   /* missing|unmounted|readonly|error|repairing|ok */
static unsigned g_card_errors;
static char g_fsck[48] = "none";         /* result of the last repair: none|ok|fixed|failed:N|no_tool|... */
static char g_dev[32], g_fstype[16];     /* what was mounted at the card's mount point */
static int g_repair_req, g_format_req, g_auto_repaired;
static volatile int g_maint;             /* repair/format running: the clip server answers 503 */
static int64_t g_progress_ms;            /* last time the writer finished a pass (a hung card shows as no progress) */

/* the open clip (writer thread only, except g_cur_name which is read under g_lock) */
static int g_fd = -1;
static char g_cur_name[REC_NAME_LEN + 1];
static rec_hdr_t g_hdr;
static int g_have_pts;
static int64_t g_last_fsync;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The card's directory: openlsc/, or akam/ on a card prepared for an Akam install (kept while it has no openlsc/; the
 * same rule as main.sh's P). Re-checked on every use, so a card swapped at run time is followed; the two answers are
 * string constants, safe to use from any thread. */
static const char *card_dir(void)
{
    struct stat st;
    if (stat(CARD "/openlsc", &st) == 0) return CARD "/openlsc";
    if (stat(CARD "/akam", &st) == 0 && S_ISDIR(st.st_mode)) return CARD "/akam";   /* for Akam installs */
    return CARD "/openlsc";
}

static void path_of(const char *name, int uploaded, char *out, size_t cap)
{
    snprintf(out, cap, "%s/rec/%s%s.akc", card_dir(), name, uploaded ? "-u" : "");
}

/* ---- settings ---- */

static void load(void)
{
    FILE *f = fopen(REC_CONF, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        int v = atoi(eq + 1);
        if (!strcmp(line, "enabled")) g_enabled = v != 0;
        else if (!strcmp(line, "reserve_mb") && v >= 0 && v <= 1000000) g_reserve_mb = v;
        else if (!strcmp(line, "post_s") && v >= 1 && v <= 60) g_post_s = v;
        else if (!strcmp(line, "max_s") && v >= 10 && v <= 600) g_max_s = v;
    }
    fclose(f);
}

static int save(void)
{
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "enabled=%d\nreserve_mb=%d\npost_s=%d\nmax_s=%d\n", g_enabled, g_reserve_mb,
                     g_post_s, g_max_s);
    return cfg_write_atomic(REC_CONF, buf, (size_t)n);
}

/* ---- the card ---- */

static void set_card(const char *st)
{
    pthread_mutex_lock(&g_lock);
    if (strcmp(g_card, st)) printf("[rec] card: %s\n", st);
    g_card = st;
    pthread_mutex_unlock(&g_lock);
}

/* Is a card device there at all (mmcblk0 or a partition of it)? */
static int card_device(char *dev, size_t cap)
{
    if (access("/dev/mmcblk0p1", F_OK) == 0) { snprintf(dev, cap, "/dev/mmcblk0p1"); return 1; }
    if (access("/dev/mmcblk0", F_OK) == 0) { snprintf(dev, cap, "/dev/mmcblk0"); return 1; }
    return 0;
}

/* The card's state from /proc/mounts: "ok" (mounted read-write), "readonly" (the kernel remounts FAT read-only after
 * an error), "unmounted" (a device but no file system mounted: unformatted or too damaged) or "missing". */
static const char *card_probe(void)
{
    FILE *f = fopen("/proc/mounts", "r");
    char line[256], dev[32];
    const char *st = NULL;
    while (f && !st && fgets(line, sizeof(line), f)) {
        char d[32], mp[64], fs[16], opts[128];
        if (sscanf(line, "%31s %63s %15s %127s", d, mp, fs, opts) != 4 || strcmp(mp, CARD)) continue;
        snprintf(g_dev, sizeof(g_dev), "%s", d);
        snprintf(g_fstype, sizeof(g_fstype), "%s", fs);
        st = (!strncmp(opts, "ro,", 3) || !strcmp(opts, "ro")) ? "readonly" : "ok";
    }
    if (f) fclose(f);
    if (st) return st;
    return card_device(dev, sizeof(dev)) ? "unmounted" : "missing";
}

/* Write test: a file created, written, synced and removed. */
static int card_writable(void)
{
    const char *dir = card_dir();
    char p[64];
    snprintf(p, sizeof(p), "%s/.rec-probe", dir);
    mkdir(dir, 0755);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return 0;
    int ok = write(fd, "probe\n", 6) == 6 && fsync(fd) == 0;
    close(fd);
    return unlink(p) == 0 && ok;
}

static int run(const char *cmd)
{
    int rc = system(cmd);
    return rc < 0 ? -1 : WIFEXITED(rc) ? WEXITSTATUS(rc) : 128;
}

static const char *fsck_tool(const char *fstype)
{
    static const char *const fat[] = { "/sbin/fsck.fat", "/sbin/fsck.vfat", "/usr/sbin/fsck.fat", NULL };
    static const char *const exf[] = { "/sbin/fsck.exfat", "/usr/sbin/fsck.exfat", NULL };
    const char *const *l = !strcmp(fstype, "exfat") ? exf : fat;
    for (; *l; l++)
        if (access(*l, X_OK) == 0) return *l;
    return NULL;
}

/* Unmounts the card, checks and repairs it, mounts it again. Runs in the writer thread with no clip open. The video
 * path never waits for this. */
static void card_repair(void)
{
    char dev[32], fs[16], cmd[160];
    if (g_dev[0]) snprintf(dev, sizeof(dev), "%s", g_dev);
    else if (!card_device(dev, sizeof(dev))) { snprintf(g_fsck, sizeof(g_fsck), "no card"); return; }
    snprintf(fs, sizeof(fs), "%s", g_fstype[0] ? g_fstype : "vfat");
    const char *tool = fsck_tool(fs);
    if (!tool) { snprintf(g_fsck, sizeof(g_fsck), "no_tool"); printf("[rec] no fsck for %s on this image\n", fs); return; }
    g_maint = 1;
    set_card("repairing");
    sync();
    if (run("umount " CARD " 2>/dev/null") != 0) run("umount -l " CARD " 2>/dev/null");
    if (!strcmp(fs, "exfat")) snprintf(cmd, sizeof(cmd), "%s -y %s >/dev/null 2>&1", tool, dev);
    else snprintf(cmd, sizeof(cmd), "%s -a -w %s >/dev/null 2>&1", tool, dev);
    printf("[rec] repairing the card: %s\n", cmd);
    int64_t t0 = now_ms();
    int rc = run(cmd);
    /* fsck exit codes: 0 clean, 1 errors corrected (fsck.fat), others: not repaired */
    if (rc == 0) snprintf(g_fsck, sizeof(g_fsck), "ok");
    else if (rc == 1) snprintf(g_fsck, sizeof(g_fsck), "fixed");
    else snprintf(g_fsck, sizeof(g_fsck), "failed:%d", rc);
    snprintf(cmd, sizeof(cmd), "mount -t auto %s " CARD " 2>/dev/null", dev);
    run(cmd);
    printf("[rec] card check took %lld s: %s\n", (long long)((now_ms() - t0) / 1000), g_fsck);
    g_maint = 0;
}

/* Last resort, only on request (rec.format): a new FAT32 file system. Every clip on the card is lost. */
static void card_format(void)
{
    char dev[32], cmd[160];
    if (g_dev[0]) snprintf(dev, sizeof(dev), "%s", g_dev);
    else if (!card_device(dev, sizeof(dev))) { snprintf(g_fsck, sizeof(g_fsck), "no card"); return; }
    g_maint = 1;
    set_card("repairing");
    if (run("umount " CARD " 2>/dev/null") != 0) run("umount -l " CARD " 2>/dev/null");
    snprintf(cmd, sizeof(cmd), "mkfs.vfat %s >/dev/null 2>&1", dev);
    printf("[rec] formatting the card: %s\n", cmd);
    int rc = run(cmd);
    snprintf(g_fsck, sizeof(g_fsck), rc == 0 ? "formatted" : "format_failed:%d", rc);
    snprintf(cmd, sizeof(cmd), "mount -t auto %s " CARD " 2>/dev/null", dev);
    run(cmd);
    pthread_mutex_lock(&g_lock);
    g_n = 0;
    pthread_mutex_unlock(&g_lock);
    g_maint = 0;
}

/* A write on the card failed: count it, and repair once per run when nothing else is going on. */
static void card_failed(void)
{
    pthread_mutex_lock(&g_lock);
    g_card_errors++;
    if (!g_auto_repaired) { g_repair_req = 1; g_auto_repaired = 1; }
    pthread_mutex_unlock(&g_lock);
    set_card("error");
}

static void refresh_space(void)
{
    struct statvfs s;
    if (statvfs(CARD, &s) == 0) {
        g_free = (uint64_t)s.f_bavail * s.f_frsize;
        g_total = (uint64_t)s.f_blocks * s.f_frsize;
    }
}

static int pending_count_locked(void)
{
    int n = 0;
    for (int i = 0; i < g_n; i++)
        if (!g_e[i].uploaded && strcmp(g_e[i].name, g_cur_name)) n++;
    return n;
}

static int find_entry(const char *name)
{
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_e[i].name, name)) return i;
    return -1;
}

static void add_entry_locked(const char *name, int uploaded, uint64_t bytes)
{
    if (g_n >= MAX_ENTRIES) return;
    snprintf(g_e[g_n].name, sizeof(g_e[g_n].name), "%s", name);
    g_e[g_n].uploaded = (uint8_t)uploaded;
    g_e[g_n].bytes = bytes;
    g_n++;
}

static void scan(void)
{
    char rdir[48];
    snprintf(rdir, sizeof(rdir), "%s/rec", card_dir());
    mkdir(card_dir(), 0755);
    mkdir(rdir, 0755);
    DIR *d = opendir(rdir);
    if (!d) return;
    struct dirent *de;
    int n = 0;
    pthread_mutex_lock(&g_lock);
    g_n = 0;
    pthread_mutex_unlock(&g_lock);
    while ((de = readdir(d))) {
        if (strlen(de->d_name) != 8) continue;
        char dpath[64];
        snprintf(dpath, sizeof(dpath), "%s/%s", rdir, de->d_name);
        DIR *dd = opendir(dpath);
        if (!dd) continue;
        struct dirent *fe;
        int files = 0;
        while ((fe = readdir(dd))) {
            if (fe->d_name[0] == '.') continue;
            files++;
            char rel[64], base[REC_NAME_LEN + 1];
            int up;
            snprintf(rel, sizeof(rel), "%s/%s", de->d_name, fe->d_name);
            if (rec_name_parse(rel, 0, base, &up) != 0) continue;
            char full[96];
            struct stat st;
            snprintf(full, sizeof(full), "%s/%s", rdir, rel);
            if (stat(full, &st) != 0) continue;
            if (st.st_size <= REC_HDR_LEN) { unlink(full); files--; continue; } /* opened, nothing written */
            pthread_mutex_lock(&g_lock);
            add_entry_locked(base, up, (uint64_t)st.st_size);
            pthread_mutex_unlock(&g_lock);
            n++;
        }
        closedir(dd);
        if (!files) rmdir(dpath);
    }
    closedir(d);
    printf("[rec] card: %d clips, %d not uploaded\n", n, rec_pending());
}

/* Deletes the next clip in rotation order. 0, or -1 when there is nothing left to delete. */
static int rotate_one(void)
{
    pthread_mutex_lock(&g_lock);
    int i = rec_pick_victim(g_e, g_n, g_fd >= 0 ? g_cur_name : NULL);
    if (i < 0) { pthread_mutex_unlock(&g_lock); return -1; }
    rec_entry_t v = g_e[i];
    g_e[i] = g_e[--g_n];
    g_rotated++;
    pthread_mutex_unlock(&g_lock);
    char p[96];
    path_of(v.name, v.uploaded, p, sizeof(p));
    if (unlink(p) != 0 && errno != ENOENT) printf("[rec] could not delete %s: %s\n", p, strerror(errno));
    else printf("[rec] card full: deleted %s clip %s\n", v.uploaded ? "uploaded" : "NOT uploaded", v.name);
    char day[64];
    snprintf(day, sizeof(day), "%s/rec/%.8s", card_dir(), v.name);
    rmdir(day); /* only when empty */
    return 0;
}

/* Makes room. 0 when the reserve is free, -1 when even deleting every other clip did not free it. */
static int ensure_space(void)
{
    refresh_space();
    uint64_t want = rec_reserve_bytes(g_total, g_reserve_mb);
    if (want > g_total / 2) want = g_total / 2; /* a reserve larger than half the card would delete everything */
    while (g_free < want) {
        if (rotate_one() != 0) return -1;
        refresh_space();
    }
    return 0;
}

/* ---- the open clip ---- */

static void q_reset_locked(void)
{
    g_q.head = g_q.used = 0;
    g_q.need_key = 1; /* a clip starts on a keyframe */
    g_q.dropped = 0;
}

static int clip_open(void)
{
    if (ensure_space() != 0) { g_state = "full"; return -1; }
    struct timeval tv;
    gettimeofday(&tv, NULL);
    int64_t wall_ms = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    char name[REC_NAME_LEN + 1], path[96], day[64];
    int fd = -1;
    for (int tries = 0; tries < 5 && fd < 0; tries++) {
        if (rec_name_make(tv.tv_sec, ++g_seq, name) != 0) return -1;
        snprintf(day, sizeof(day), "%s/rec/%.8s", card_dir(), name);
        mkdir(day, 0755);
        path_of(name, 0, path, sizeof(path));
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) { printf("[rec] cannot create a clip: %s\n", strerror(errno)); g_state = "error"; card_failed(); return -1; }
    memset(&g_hdr, 0, sizeof(g_hdr));
    g_hdr.wall_ms = wall_ms;
    g_hdr.mono_us = rtp_mono_us();
    g_hdr.flags = strcmp(timesync_source(), "none") ? REC_F_CLOCK : 0;
    g_hdr.boot_id = g_boot_id;
    g_hdr.width = ENC_WIDTH;
    g_hdr.height = ENC_HEIGHT;
    uint8_t hb[REC_HDR_LEN];
    rec_hdr_encode(&g_hdr, hb);
    if (write(fd, hb, sizeof(hb)) != (ssize_t)sizeof(hb)) {
        printf("[rec] cannot write %s: %s\n", path, strerror(errno));
        close(fd);
        unlink(path);
        g_state = "error";
        card_failed();
        return -1;
    }
    g_fd = fd;
    g_have_pts = 0;
    g_last_fsync = now_ms();
    pthread_mutex_lock(&g_lock);
    snprintf(g_cur_name, sizeof(g_cur_name), "%s", name);
    add_entry_locked(name, 0, REC_HDR_LEN);
    q_reset_locked();
    g_start_req = 1;
    g_on = 1;
    pthread_mutex_unlock(&g_lock);
    g_state = "recording";
    printf("[rec] clip %s started%s\n", name, g_hdr.flags & REC_F_CLOCK ? "" : " (clock not set)");
    return 0;
}

/* Writes what is queued. -1 on a write error (the clip is then closed by the caller). */
static int write_queued(void)
{
    for (;;) {
        const uint8_t *p1, *p2;
        size_t l1, l2, total;
        pthread_mutex_lock(&g_lock);
        total = rq_peek(&g_q, &p1, &l1, &p2, &l2);
        pthread_mutex_unlock(&g_lock);
        if (!total) return 0;
        /* the record header may itself wrap: read the type and pts from a copy */
        uint8_t rh[REC_RHDR_LEN];
        size_t a = l1 < REC_RHDR_LEN ? l1 : REC_RHDR_LEN;
        memcpy(rh, p1, a);
        memcpy(rh + a, p2, REC_RHDR_LEN - a);
        int type, key;
        uint32_t dlen;
        int64_t pts;
        if (rec_rhdr_decode(rh, sizeof(rh), &type, &key, &dlen, &pts) == 0 && type == REC_T_VIDEO) {
            if (!g_have_pts || pts < g_hdr.first_pts) g_hdr.first_pts = pts;
            if (!g_have_pts || pts > g_hdr.last_pts) g_hdr.last_pts = pts;
            g_have_pts = 1;
            g_hdr.frames++;
        }
        struct iovec iov[2] = { { (void *)p1, l1 }, { (void *)p2, l2 } };
        ssize_t w = writev(g_fd, iov, l2 ? 2 : 1);
        pthread_mutex_lock(&g_lock);
        rq_consume(&g_q, total);
        pthread_mutex_unlock(&g_lock);
        if (w != (ssize_t)total) {
            printf("[rec] write failed on %s: %s\n", g_cur_name, w < 0 ? strerror(errno) : "short write");
            return -1;
        }
    }
}

static void clip_close(int failed)
{
    if (g_fd < 0) return;
    pthread_mutex_lock(&g_lock);
    g_on = 0;
    pthread_mutex_unlock(&g_lock);
    if (!failed) write_queued();
    pthread_mutex_lock(&g_lock);
    unsigned dropped = g_q.dropped;
    g_dropped_total += dropped;
    q_reset_locked();
    pthread_mutex_unlock(&g_lock);
    g_hdr.dropped = dropped;
    g_hdr.flags |= REC_F_CLOSED;
    uint8_t hb[REC_HDR_LEN];
    rec_hdr_encode(&g_hdr, hb);
    if (pwrite(g_fd, hb, sizeof(hb), 0) != (ssize_t)sizeof(hb)) printf("[rec] header not updated: %s\n", strerror(errno));
    fsync(g_fd);
    struct stat st;
    uint64_t size = fstat(g_fd, &st) == 0 ? (uint64_t)st.st_size : 0;
    close(g_fd);
    g_fd = -1;
    char name[REC_NAME_LEN + 1];
    pthread_mutex_lock(&g_lock);
    snprintf(name, sizeof(name), "%s", g_cur_name);
    int i = find_entry(name);
    if (size <= REC_HDR_LEN && i >= 0) {
        g_e[i] = g_e[--g_n]; /* nothing in it (no keyframe arrived): not worth keeping */
    } else if (i >= 0) {
        g_e[i].bytes = size;
    }
    g_cur_name[0] = 0;
    pthread_cond_broadcast(&g_done);
    pthread_mutex_unlock(&g_lock);
    if (size <= REC_HDR_LEN) {
        char p[96];
        path_of(name, 0, p, sizeof(p));
        unlink(p);
        printf("[rec] clip %s empty, removed\n", name);
    } else {
        printf("[rec] clip %s closed: %u frames, %.1f s, %llu KB%s%s\n", name, g_hdr.frames,
               g_have_pts ? (g_hdr.last_pts - g_hdr.first_pts) / 1e6 : 0.0, (unsigned long long)(size >> 10),
               g_hdr.flags & REC_F_PERSON ? ", person" : "", dropped ? ", frames dropped" : "");
    }
    g_state = failed ? "error" : "idle";
}

static int md_key_is(const char *key, const char *want)
{
    char l[48];
    return md_ctl_get(key, l, sizeof(l)) == 0 && !strcmp(l, want);
}

static void *writer_thread(void *arg)
{
    (void)arg;
    int64_t next_space = 0, next_card = 0;
    int card = 0;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        if (!g_close_req && g_q.used == 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += TICK_MS * 1000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&g_cond, &g_lock, &ts);
        }
        int close_req = g_close_req;
        g_close_req = 0;
        int enabled = g_enabled;
        int64_t post_ms = g_post_s * 1000LL, max_ms = g_max_s * 1000LL;
        pthread_mutex_unlock(&g_lock);

        int64_t t = now_ms();
        pthread_mutex_lock(&g_lock);
        g_progress_ms = t;
        int repair = g_repair_req, format = g_format_req;
        g_repair_req = g_format_req = 0;
        pthread_mutex_unlock(&g_lock);
        if (repair || format) {
            if (g_fd >= 0) clip_close(0);
            g_sm.open = 0;
            if (format) card_format();
            else card_repair();
            card = 0;
            next_card = 0;
            t = now_ms();
        }
        if (g_fd < 0 && t >= next_card) {
            int was = card;
            const char *st = card_probe();
            card = !strcmp(st, "ok");
            if (card && !was) {
                if (card_writable()) { scan(); refresh_space(); set_card("ok"); }
                else { card = 0; card_failed(); }
            } else if (!card) {
                pthread_mutex_lock(&g_lock);
                int keep_err = !strcmp(g_card, "error") && strcmp(st, "missing");
                if (strcmp(st, "missing") && strcmp(st, "unmounted") == 0 && !g_auto_repaired) {
                    g_repair_req = 1; /* a card that does not mount: try a repair once per run */
                    g_auto_repaired = 1;
                }
                if (!strcmp(st, "readonly") && !g_auto_repaired) { g_repair_req = 1; g_auto_repaired = 1; }
                pthread_mutex_unlock(&g_lock);
                if (!keep_err) set_card(st);
            }
            next_card = t + (card ? 10000 : 5000);
        }
        int active = md_key_is("md.state", "md.state=1");
        if (close_req || !enabled || !card || t < g_suspend_until) {
            if (g_fd >= 0) clip_close(0);
            g_sm.open = 0;
            g_state = !enabled ? "off" : !card ? "no_card" : "idle";
            continue;
        }
        switch (rec_sm_step(&g_sm, t, active, post_ms, max_ms)) {
        case REC_SM_OPEN:
            if (clip_open() != 0) g_sm.open = 0;
            next_space = t + SPACE_MS;
            break;
        case REC_SM_SPLIT:
            clip_close(0);
            if (clip_open() != 0) g_sm.open = 0;
            break;
        case REC_SM_CLOSE:
            clip_close(0);
            break;
        }
        if (g_fd < 0) continue;
        if (md_key_is("md.person", "md.person=1")) g_hdr.flags |= REC_F_PERSON;
        if (write_queued() != 0) { clip_close(1); g_sm.open = 0; g_suspend_until = t + 10000; card = 0; card_failed(); continue; }
        if (t - g_last_fsync >= FSYNC_MS) { fsync(g_fd); g_last_fsync = t; }
        if (t >= next_space) {
            next_space = t + SPACE_MS;
            if (ensure_space() != 0) { clip_close(0); g_sm.open = 0; g_state = "full"; g_suspend_until = t + 60000; }
        }
    }
    return NULL;
}

/* ---- producers ---- */

void rec_video(pr_t *pr, const uint8_t *data, size_t len, int64_t pts_us, int key, int in_ring)
{
    if (!g_on || !len) return;
    int queued = 0;
    pthread_mutex_lock(&g_lock);
    if (!g_on) { pthread_mutex_unlock(&g_lock); return; }
    if (g_start_req) {
        g_start_req = 0;
        g_following = pr != NULL;
        if (pr) g_cursor = pr_oldest_key(pr);
    }
    if (!g_following && pr && in_ring) {
        /* the ring appeared during the clip: follow it from this frame on */
        g_following = 1;
        g_cursor = pr->next_seq - 1;
        g_q.need_key = 1;
    }
    if (g_following && pr && (int32_t)(pr->next_seq - g_cursor) < 0) {
        g_cursor = pr_oldest_key(pr); /* the ring was set up again */
        g_q.need_key = 1;
    }
    if (g_following && pr) {
        for (;;) {
            int gap;
            const pr_frame_t *f = pr_find(pr, g_cursor, &gap);
            if (gap) g_q.need_key = 1;
            if (!f) {
                if (gap) g_cursor = pr->next_seq;
                break;
            }
            if (REC_RHDR_LEN + (size_t)f->len > g_q.cap - g_q.used) break; /* the writer catches up first */
            rq_push(&g_q, REC_T_VIDEO, f->key, f->capture_us, pr_data(pr, f), f->len);
            g_cursor = f->seq + 1;
            queued = 1;
        }
        if (!in_ring) {
            if (g_cursor == pr->next_seq) queued |= rq_push(&g_q, REC_T_VIDEO, key, pts_us, data, (uint32_t)len);
            else { g_q.need_key = 1; g_q.dropped++; }
        }
    } else if (data) {
        queued = rq_push(&g_q, REC_T_VIDEO, key, pts_us, data, (uint32_t)len);
    }
    if (queued) pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

void rec_audio(const int16_t *samples, size_t n, int64_t t_end_us)
{
    if (!g_on || !n) return;
    uint8_t mu[2048];
    if (n > sizeof(mu)) n = sizeof(mu);
    g711_ulaw_encode_buf(samples, mu, n);
    int64_t pts = t_end_us - (int64_t)n * 1000000 / 8000;
    pthread_mutex_lock(&g_lock);
    if (g_on && !g_start_req) rq_push(&g_q, REC_T_AUDIO, 0, pts, mu, (uint32_t)n);
    pthread_mutex_unlock(&g_lock);
}

/* ---- power ---- */

int rec_busy(void)
{
    pthread_mutex_lock(&g_lock);
    int64_t t = now_ms();
    /* A writer stuck in a card call for 15 s keeps nobody awake: the battery matters more than the clip. */
    int stuck = g_started && t - g_progress_ms > 15000;
    int b = (!stuck && (g_on || g_q.used > 0 || g_sm.open || g_maint)) || t < g_serve_until;
    pthread_mutex_unlock(&g_lock);
    return b;
}

int rec_pending(void)
{
    pthread_mutex_lock(&g_lock);
    int n = pending_count_locked();
    pthread_mutex_unlock(&g_lock);
    return n;
}

void rec_close_sync(int timeout_ms)
{
    if (!g_started) return;
    pthread_mutex_lock(&g_lock);
    g_suspend_until = now_ms() + SUSPEND_MS;
    if (g_cur_name[0]) {
        g_close_req = 1;
        pthread_cond_signal(&g_cond);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += timeout_ms / 1000;
        ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        while (g_cur_name[0])
            if (pthread_cond_timedwait(&g_done, &g_lock, &ts) == ETIMEDOUT) break;
        if (g_cur_name[0]) printf("[rec] clip %s not closed in time before the sleep\n", g_cur_name);
    }
    pthread_mutex_unlock(&g_lock);
}

/* ---- file server ---- */

static void serve_touch(void)
{
    pthread_mutex_lock(&g_lock);
    g_serve_until = now_ms() + SERVE_HOLD_MS;
    pthread_mutex_unlock(&g_lock);
}

static int send_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n) {
        ssize_t w = send(fd, p, n, 0);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void reply(int fd, int status, const char *text)
{
    char buf[160];
    size_t len = strlen(text);
    int n = snprintf(buf, sizeof(buf), "HTTP/1.0 %d %s\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n\r\n",
                     status, status == 200 ? "OK" : status == 404 ? "Not Found" : status == 405 ? "Method Not Allowed" :
                     status == 400 ? "Bad Request" : status == 503 ? "Busy" : "Error", len);
    if (send_all(fd, buf, (size_t)n) == 0) send_all(fd, text, len);
}

static int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Value of "key" in a query string, percent-decoded. 0, or -1 when absent or invalid. */
static int query_get(const char *q, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    while (q && *q) {
        if (!strncmp(q, key, kl) && q[kl] == '=') {
            const char *v = q + kl + 1;
            size_t o = 0;
            while (*v && *v != '&') {
                int c = (unsigned char)*v;
                if (c == '%') {
                    int h = hexval(v[1]), l = h >= 0 ? hexval(v[2]) : -1;
                    if (l < 0) return -1;
                    c = h * 16 + l;
                    v += 2;
                } else if (c == '+') c = ' ';
                if (o + 1 >= cap) return -1;
                out[o++] = (char)c;
                v++;
            }
            out[o] = 0;
            return 0;
        }
        q = strchr(q, '&');
        if (q) q++;
    }
    return -1;
}

static void serve_list(int fd, int pending_only)
{
    pthread_mutex_lock(&g_lock);
    int n = g_n;
    rec_entry_t *snap = malloc(sizeof(*snap) * (n ? n : 1));
    if (snap) memcpy(snap, g_e, sizeof(*snap) * n);
    char cur[REC_NAME_LEN + 1];
    snprintf(cur, sizeof(cur), "%s", g_cur_name);
    pthread_mutex_unlock(&g_lock);
    if (!snap) { reply(fd, 500, "no memory\n"); return; }
    const char *head = "HTTP/1.0 200 OK\r\nContent-Type: application/x-ndjson\r\n\r\n";
    if (send_all(fd, head, strlen(head)) != 0) { free(snap); return; }
    for (int i = 0; i < n; i++) {
        if (!strcmp(snap[i].name, cur) || (pending_only && snap[i].uploaded)) continue;
        char p[96];
        path_of(snap[i].name, snap[i].uploaded, p, sizeof(p));
        int f = open(p, O_RDONLY);
        if (f < 0) continue;
        uint8_t hb[REC_HDR_LEN];
        rec_hdr_t h;
        struct stat st;
        int ok = read(f, hb, sizeof(hb)) == (ssize_t)sizeof(hb) && rec_hdr_decode(hb, sizeof(hb), &h) == 0 &&
                 fstat(f, &st) == 0;
        close(f);
        if (!ok) continue;
        int closed = (h.flags & REC_F_CLOSED) != 0;
        int64_t start = h.wall_ms + (closed && h.first_pts ? (h.first_pts - h.mono_us) / 1000 : 0);
        long long dur = closed ? (long long)((h.last_pts - h.first_pts) / 1000) : -1;
        char line[256];
        int l = snprintf(line, sizeof(line),
                         "{\"name\":\"%s\",\"start_ms\":%lld,\"dur_ms\":%lld,\"bytes\":%lld,\"clock\":%d,\"person\":%d,"
                         "\"closed\":%d,\"uploaded\":%d}\n",
                         snap[i].name, (long long)start, dur, (long long)st.st_size, (h.flags & REC_F_CLOCK) != 0,
                         (h.flags & REC_F_PERSON) != 0, closed, snap[i].uploaded);
        if (send_all(fd, line, (size_t)l) != 0) break;
    }
    free(snap);
}

static void stream_path(int fd, const char *p);

static void serve_file(int fd, const char *name)
{
    pthread_mutex_lock(&g_lock);
    int i = find_entry(name);
    int up = i >= 0 ? g_e[i].uploaded : 0;
    int cur = !strcmp(name, g_cur_name);
    pthread_mutex_unlock(&g_lock);
    if (i < 0 || cur) { reply(fd, 404, "no such clip\n"); return; }
    char p[96];
    path_of(name, up, p, sizeof(p));
    stream_path(fd, p);
}

/* The field log main.sh keeps on the card (openlsc/log/: *.log this boot, *.prev .. *.prev3 the boots before, *.odd the
 * last unusual wake, *.nonet the last boot without a network), for a hang that needed a power cycle: read through the
 * relay like the clips. "bench/NAME" reads the bench mirror in openlsc/logs/. Names: letters, then one dot, then letters
 * and digits; nothing else (no path). Both live in card_dir() (akam/ on a card of an Akam install). */
static int log_name_ok(const char *s)
{
    int dot = 0, n = 0;
    for (; *s; s++, n++) {
        if (*s == '.') { if (dot++ || n == 0) return 0; }
        else if (!((*s >= 'a' && *s <= 'z') || (dot && *s >= '0' && *s <= '9'))) return 0;
    }
    return dot == 1 && n > 2 && n < 24 && s[-1] != '.';
}

static void serve_log(int fd, const char *name)
{
    int bench = !strncmp(name, "bench/", 6);
    if (bench) name += 6;
    if (!log_name_ok(name)) { reply(fd, 400, "bad log name\n"); return; }
    char p[96];
    snprintf(p, sizeof(p), "%s/%s/%s", card_dir(), bench ? "logs" : "log", name);
    stream_path(fd, p);
}

/* GET /rec/logs: what both log directories hold, "name size mtime" per line. */
static void serve_logs(int fd)
{
    char out[2048];
    size_t n = 0;
    const char *pre[2] = { "", "bench/" };
    char dirs[2][48];
    snprintf(dirs[0], sizeof(dirs[0]), "%s/log", card_dir());
    snprintf(dirs[1], sizeof(dirs[1]), "%s/logs", card_dir());
    for (int d = 0; d < 2; d++) {
        DIR *dp = opendir(dirs[d]);
        if (!dp) { n += (size_t)snprintf(out + n, sizeof(out) - n, "# %s: none\n", dirs[d]); continue; }
        struct dirent *e;
        while ((e = readdir(dp)) && n < sizeof(out) - 96) {
            if (e->d_name[0] == '.') continue;
            char p[160];
            struct stat st;
            snprintf(p, sizeof(p), "%s/%s", dirs[d], e->d_name);
            if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            n += (size_t)snprintf(out + n, sizeof(out) - n, "%s%s %lld %lld\n", pre[d], e->d_name,
                                  (long long)st.st_size, (long long)st.st_mtime);
        }
        closedir(dp);
    }
    reply(fd, 200, out);
}

static void stream_path(int fd, const char *p)
{
    int f = open(p, O_RDONLY);
    struct stat st;
    if (f < 0 || fstat(f, &st) != 0) { if (f >= 0) close(f); reply(fd, 404, "no such file\n"); return; }
    char head[160];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lld\r\n\r\n",
                     (long long)st.st_size);
    if (send_all(fd, head, (size_t)n) == 0) {
        static char buf[32768]; /* one connection at a time */
        ssize_t r;
        while ((r = read(f, buf, sizeof(buf))) > 0) {
            if (send_all(fd, buf, (size_t)r) != 0) break;
            serve_touch();
        }
    }
    close(f);
}

static void serve_mark(int fd, const char *name)
{
    pthread_mutex_lock(&g_lock);
    int i = find_entry(name);
    int up = i >= 0 ? g_e[i].uploaded : 0;
    int cur = !strcmp(name, g_cur_name);
    pthread_mutex_unlock(&g_lock);
    if (i < 0 || cur) { reply(fd, 404, "no such clip\n"); return; }
    if (up) { reply(fd, 200, "already uploaded\n"); return; }
    char from[96], to[96];
    path_of(name, 0, from, sizeof(from));
    path_of(name, 1, to, sizeof(to));
    if (rename(from, to) != 0) { reply(fd, 500, "rename failed\n"); return; }
    sync();
    pthread_mutex_lock(&g_lock);
    i = find_entry(name);
    if (i >= 0) g_e[i].uploaded = 1;
    pthread_mutex_unlock(&g_lock);
    printf("[rec] clip %s uploaded\n", name);
    reply(fd, 200, "ok\n");
}

static void serve_one(int fd)
{
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    tv.tv_sec = 20;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    char req[2048];
    size_t n = 0;
    while (n < sizeof(req) - 1) {
        ssize_t r = recv(fd, req + n, sizeof(req) - 1 - n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return;
        n += (size_t)r;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[n] = 0;
    serve_touch();
    if (g_maint) { reply(fd, 503, "card check running\n"); return; }
    char method[8], target[512];
    if (sscanf(req, "%7s %511s", method, target) != 2) { reply(fd, 400, "bad request\n"); return; }
    char *q = strchr(target, '?');
    if (q) *q++ = 0;
    char raw[64], name[REC_NAME_LEN + 1];
    int isget = !strcmp(method, "GET"), ispost = !strcmp(method, "POST");
    if (!strcmp(target, "/rec/list")) {
        if (!isget) { reply(fd, 405, "GET only\n"); return; }
        serve_list(fd, query_get(q, "pending", raw, sizeof(raw)) == 0 && !strcmp(raw, "1"));
    } else if (!strcmp(target, "/rec/logs")) {
        if (!isget) { reply(fd, 405, "GET only\n"); return; }
        serve_logs(fd);
    } else if (!strcmp(target, "/rec/log")) {
        if (!isget) { reply(fd, 405, "GET only\n"); return; }
        if (query_get(q, "name", raw, sizeof(raw)) != 0) { reply(fd, 400, "bad log name\n"); return; }
        serve_log(fd, raw);
    } else if (!strcmp(target, "/rec/file") || !strcmp(target, "/rec/mark")) {
        int file = target[5] == 'f';
        if ((file && !isget) || (!file && !ispost)) { reply(fd, 405, file ? "GET only\n" : "POST only\n"); return; }
        if (query_get(q, "name", raw, sizeof(raw)) != 0 || rec_name_parse(raw, 1, name, NULL) != 0) {
            reply(fd, 400, "bad clip name\n");
            return;
        }
        if (file) serve_file(fd, name);
        else serve_mark(fd, name);
    } else {
        reply(fd, 404, "not found\n");
    }
}

static void *server_thread(void *arg)
{
    int ls = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) { if (errno != EINTR) usleep(100000); continue; }
        serve_one(fd);
        shutdown(fd, SHUT_WR);
        close(fd);
    }
    return NULL;
}

static void start_server(void)
{
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(FILE_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    pthread_t t;
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 2) != 0 ||
        pthread_create(&t, NULL, server_thread, (void *)(intptr_t)ls) != 0) {
        printf("[rec] clip server not started: %s\n", strerror(errno));
        close(ls);
        return;
    }
    pthread_detach(t);
}

void rec_start(void)
{
    if (g_started) return;
    load();
    uint8_t *qb = malloc(Q_BYTES);
    g_e = calloc(MAX_ENTRIES, sizeof(*g_e));
    if (!qb || !g_e) {
        printf("[rec] no memory: clips off\n");
        free(qb);
        free(g_e);
        g_e = NULL;
        return;
    }
    rq_init(&g_q, qb, Q_BYTES);
    g_boot_id = (uint32_t)rtp_mono_us() ^ (uint32_t)time(NULL) ^ (uint32_t)getpid() << 16;
    /* The card state as mounted, before the writer's first pass (write test and directory scan) is done: otherwise
     * the first MQTT report says "missing" with 0 MB free for a moment at every wake (2026-12-04). The writer
     * thread still decides: a card that fails the write test becomes "error". */
    g_card = card_probe();
    if (!strcmp(g_card, "ok") || !strcmp(g_card, "readonly")) refresh_space();
    g_started = 1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    pthread_t t;
    if (pthread_create(&t, &attr, writer_thread, NULL) == 0) pthread_detach(t);
    pthread_attr_destroy(&attr);
    start_server();
    printf("[rec] SD clips: enabled=%d post=%d s max=%d s reserve=%d MB\n", g_enabled, g_post_s, g_max_s, g_reserve_mb);
}

/* ---- control keys ---- */

int rec_ctl_get(const char *key, char *out, size_t cap)
{
    if (strncmp(key, "rec.", 4) != 0) return -1;
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    if (!strcmp(key, "rec.enabled")) snprintf(out, cap, "rec.enabled=%d", g_enabled);
    else if (!strcmp(key, "rec.reserve_mb")) snprintf(out, cap, "rec.reserve_mb=%d", g_reserve_mb);
    else if (!strcmp(key, "rec.post_s")) snprintf(out, cap, "rec.post_s=%d", g_post_s);
    else if (!strcmp(key, "rec.max_s")) snprintf(out, cap, "rec.max_s=%d", g_max_s);
    else if (!strcmp(key, "rec.state")) snprintf(out, cap, "rec.state=%s", g_started ? g_state : "off");
    else if (!strcmp(key, "rec.pending")) snprintf(out, cap, "rec.pending=%d", pending_count_locked());
    else if (!strcmp(key, "rec.pending_mb")) {
        uint64_t b = 0;
        for (int i = 0; i < g_n; i++)
            if (!g_e[i].uploaded && strcmp(g_e[i].name, g_cur_name)) b += g_e[i].bytes;
        snprintf(out, cap, "rec.pending_mb=%llu", (unsigned long long)(b >> 20));
    } else if (!strcmp(key, "rec.clips")) snprintf(out, cap, "rec.clips=%d", g_n);
    else if (!strcmp(key, "rec.free_mb")) snprintf(out, cap, "rec.free_mb=%llu", (unsigned long long)(g_free >> 20));
    else if (!strcmp(key, "rec.total_mb")) snprintf(out, cap, "rec.total_mb=%llu", (unsigned long long)(g_total >> 20));
    else if (!strcmp(key, "rec.dropped")) snprintf(out, cap, "rec.dropped=%u", g_dropped_total + g_q.dropped);
    else if (!strcmp(key, "rec.rotated")) snprintf(out, cap, "rec.rotated=%u", g_rotated);
    else if (!strcmp(key, "rec.card")) snprintf(out, cap, "rec.card=%s", g_started ? g_card : "off");
    else if (!strcmp(key, "rec.card_errors")) snprintf(out, cap, "rec.card_errors=%u", g_card_errors);
    else if (!strcmp(key, "rec.fsck")) snprintf(out, cap, "rec.fsck=%s", g_fsck);
    else if (!strcmp(key, "rec.fs")) snprintf(out, cap, "rec.fs=%s", g_fstype[0] ? g_fstype : "none");
    else rc = -1;
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int rec_ctl_set(const char *key, const char *val, char *msg, size_t cap)
{
    if (strncmp(key, "rec.", 4) != 0) return -1;
    char *end;
    long v = strtol(val, &end, 10);
    int bad = end == val || *end;
    int *target = NULL;
    long lo = 0, hi = 0;
    if (!strcmp(key, "rec.repair") || !strcmp(key, "rec.format")) {
        int fmt = key[4] == 'f';
        /* formatting wipes every clip: it wants the word, not a 1 */
        if (fmt ? strcmp(val, "erase-all-clips") : strcmp(val, "1")) {
            snprintf(msg, cap, fmt ? "ERR rec.format want erase-all-clips" : "ERR rec.repair want 1");
            return 1;
        }
        if (!g_started) { snprintf(msg, cap, "ERR %s: clips are off", key); return 1; }
        pthread_mutex_lock(&g_lock);
        if (fmt) g_format_req = 1; else g_repair_req = 1;
        pthread_cond_signal(&g_cond);
        pthread_mutex_unlock(&g_lock);
        snprintf(msg, cap, "OK %s started", key);
        return 0;
    }
    if (!strcmp(key, "rec.enabled")) { target = &g_enabled; lo = 0; hi = 1; }
    else if (!strcmp(key, "rec.reserve_mb")) { target = &g_reserve_mb; lo = 0; hi = 1000000; }
    else if (!strcmp(key, "rec.post_s")) { target = &g_post_s; lo = 1; hi = 60; }
    else if (!strcmp(key, "rec.max_s")) { target = &g_max_s; lo = 10; hi = 600; }
    if (!target) { snprintf(msg, cap, "ERR %s is read-only or unknown", key); return 1; }
    if (bad || v < lo || v > hi) { snprintf(msg, cap, "ERR %s want %ld..%ld", key, lo, hi); return 1; }
    pthread_mutex_lock(&g_lock);
    *target = (int)v;
    int rc = save();
    pthread_mutex_unlock(&g_lock);
    snprintf(msg, cap, rc == 0 ? "OK %s=%ld" : "OK %s=%ld (not saved)", key, v);
    return 0;
}

void rec_ctl_list(void (*emit)(void *arg, const char *line), void *arg)
{
    static const char *const keys[] = { "rec.enabled", "rec.state", "rec.pending", "rec.pending_mb", "rec.clips",
                                        "rec.free_mb", "rec.total_mb", "rec.dropped", "rec.rotated", "rec.reserve_mb",
                                        "rec.post_s", "rec.max_s", "rec.card", "rec.card_errors", "rec.fsck",
                                        "rec.fs" };
    char line[64];
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (rec_ctl_get(keys[i], line, sizeof(line)) == 0) emit(arg, line);
}

#else
void rec_start(void) {}
void rec_video(pr_t *pr, const uint8_t *data, size_t len, int64_t pts_us, int key, int in_ring)
{ (void)pr; (void)data; (void)len; (void)pts_us; (void)key; (void)in_ring; }
void rec_audio(const int16_t *samples, size_t n, int64_t t_end_us) { (void)samples; (void)n; (void)t_end_us; }
int  rec_busy(void) { return 0; }
int  rec_pending(void) { return 0; }
void rec_close_sync(int timeout_ms) { (void)timeout_ms; }
int  rec_ctl_get(const char *key, char *out, size_t cap) { (void)key; (void)out; (void)cap; return -1; }
int  rec_ctl_set(const char *key, const char *val, char *msg, size_t cap) { (void)key; (void)val; (void)msg; (void)cap; return -1; }
void rec_ctl_list(void (*emit)(void *arg, const char *line), void *arg) { (void)emit; (void)arg; }
#endif
