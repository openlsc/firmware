#include "md.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "ak_rtsp.h"
#include "cfg_file.h"
#include "md_logic.h"
#include "npu.h"

#define MD_CONF_FILE     "/etc/config/akam/md"
#define MD_PERIOD_US     500000
#define MD_SETTLE_TICKS  6 /* samples skipped after start-up and after a day/night switch (3 s) */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int         g_enabled = 0; /* opt-in, like ONVIF and MQTT */
static char        g_sensitivity[8] = "medium";
static md_params_t g_params;
static md_state_t  g_state;
static int64_t     g_last_motion_ms = -1;
static int         g_persist = 1;
static int         g_preroll_s = 10;
static int         g_started;
static int64_t g_pir_until;
static int64_t     g_pause_until; /* monotonic ms, see md_pause() */
/* Person detection (npu.h): the setting, and what the current or last motion showed. */
static int         g_person_detect;
static int         g_person;
static unsigned    g_person_score, g_persons;
/* A box counts as a person from this score up (0..1000). The AV100 helper reports boxes from 400 up, so this decides;
 * the indoor helper still cuts at 700 itself. */
#define MD_PERSON_THRESHOLD_MIN 400
#define MD_PERSON_THRESHOLD_MAX 1000
static int         g_person_threshold = 600;
#define MD_PERSON_BLOCK_THRESHOLD 12 /* gentler than the motion threshold: this only asks "did it move at all" */

#ifdef AK_BOARD_AV100
#include <fcntl.h>
/* Bench: physical page of one of our mappings (/proc/self/pagemap, root only); 0 when unknown. */
static uint32_t pagemap_pfn(const void *va)
{
    volatile uint8_t touch = *(const volatile uint8_t *)va;
    (void)touch;
    int fd = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0) return 0;
    uint64_t e = 0;
    ssize_t n = pread(fd, &e, sizeof(e), (off_t)(((uintptr_t)va >> 12) * 8));
    close(fd);
    return n == sizeof(e) && (e >> 63) ? (uint32_t)(e & 0x7fffffffffffffull) : 0;
}
#endif

/* The picture the detector gets. The indoor camera's model takes the 320x180 picture md compares; the AV100's
 * stock model (RES_360P) takes the 640x360 sub channel, whose buffers the ISP writes continuously, like TD's. */
#ifdef AK_BOARD_AV100
#define NPU_TO_MD 2
static const uint8_t *npu_picture(int td_buf) { (void)td_buf; return (const uint8_t *)g_vi_sub_bufs[0]; }
#else
#define NPU_TO_MD 1
static const uint8_t *npu_picture(int td_buf) { return (const uint8_t *)g_vi_td_bufs[td_buf]; }
#endif

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void load(void)
{
    md_preset(g_sensitivity, &g_params);
    FILE *f = fopen(MD_CONF_FILE, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "enabled=", 8)) {
            g_enabled = line[8] != '0';
        } else if (!strncmp(line, "person=", 7)) {
            g_person_detect = line[7] == '1';
        } else if (!strncmp(line, "person_threshold=", 17)) {
            int v = atoi(line + 17);
            if (v >= MD_PERSON_THRESHOLD_MIN && v <= MD_PERSON_THRESHOLD_MAX) g_person_threshold = v;
        } else if (!strncmp(line, "preroll=", 8)) {
            int v = atoi(line + 8);
            if (v >= 0 && v <= 15) g_preroll_s = v;
        } else if (!strncmp(line, "sensitivity=", 12)) {
            md_params_t p;
            if (md_preset(line + 12, &p) == 0) {
                snprintf(g_sensitivity, sizeof(g_sensitivity), "%s", line + 12);
                g_params = p;
            }
        }
    }
    fclose(f);
}

static int save(void)
{
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "enabled=%d\nsensitivity=%s\npreroll=%d\nperson=%d\nperson_threshold=%d\n", g_enabled,
                     g_sensitivity, g_preroll_s, g_person_detect, g_person_threshold);
    return cfg_write_atomic(MD_CONF_FILE, buf, (size_t)n);
}

static void ensure_loaded(void);

static void *md_thread(void *arg)
{
    (void)arg;
    /* Detection must never cost the video path anything. */
    setpriority(PRIO_PROCESS, 0, 10);

    static uint8_t prev[VI_TD_BUF_COUNT][MD_BLOCKS], cur[MD_BLOCKS];
    static uint8_t best_before[MD_BLOCKS], best_after[MD_BLOCKS]; /* the pair behind this sample's score */
    int have[VI_TD_BUF_COUNT] = {0};
    int settle = MD_SETTLE_TICKS;

    for (;;) {
        usleep(MD_PERIOD_US);

        pthread_mutex_lock(&g_lock);
        int enabled = g_enabled;
        int person_detect = g_person_detect;
        int person_threshold = g_person_threshold;
        md_params_t params = g_params;
        int paused = md_paused(g_pause_until, now_ms());
        pthread_mutex_unlock(&g_lock);

        if (!enabled || settle > 0 || paused) {
            if (settle > 0) settle--;
            memset(have, 0, sizeof(have));
            pthread_mutex_lock(&g_lock);
            if (g_state.active) { /* do not leave "motion" standing while we are not looking */
                g_state.active = 0;
                g_state.streak = 0;
            }
            g_state.score = 0;
            pthread_mutex_unlock(&g_lock);
            continue;
        }

        /* The driver alternates between its two buffers, so each is compared with its own previous
         * content and the larger change counts. A frame being written while it is read only adds a
         * partial change, which the two-sample trigger absorbs. */
        unsigned score = 0;
        int best = -1;
        for (int b = 0; b < VI_TD_BUF_COUNT; b++) {
            const uint8_t *luma = g_vi_td_bufs[b];
            if (!luma || luma == (const uint8_t *)-1) continue;
            md_reduce(luma, cur);
            if (have[b]) {
                unsigned s = md_score(prev[b], cur, params.pixel_threshold);
                if (best < 0 || s > score) {
                    score = s;
                    best = b;
                    memcpy(best_before, prev[b], sizeof(cur));
                    memcpy(best_after, cur, sizeof(cur));
                }
            }
            memcpy(prev[b], cur, sizeof(cur));
            have[b] = 1;
        }

        int64_t t = now_ms();
        pthread_mutex_lock(&g_lock);
        int tr = md_feed(&g_state, &params, score, t);
        if (score >= params.area_x100) g_last_motion_ms = t;
        unsigned events = g_state.events, peak = g_state.peak;
        if (tr > 0) g_person = 0; /* a new motion: nobody seen in it yet */
        int look = person_detect && g_state.active && !g_person && best >= 0 && score >= params.area_x100;
        pthread_mutex_unlock(&g_lock);

        /* Is it a person? Asked on the moving samples of a motion until one says yes. The accelerator also
         * finds "people" in still things (a chair, at night), so a box counts only when the picture inside
         * it changed in this very sample. */
        if (look) {
            npu_box_t boxes[NPU_MAX_BOXES];
            int n = npu_detect(npu_picture(best), boxes);
            for (int i = 0; i < n; i++) {
                if (boxes[i].score < person_threshold) continue;
                /* md's blocks are on the 320x180 picture; the AV100 detector answers on 640x360 */
                md_box_t box = { boxes[i].left / NPU_TO_MD, boxes[i].top / NPU_TO_MD, boxes[i].right / NPU_TO_MD,
                                 boxes[i].bottom / NPU_TO_MD };
                unsigned blocks, changed;
                md_changed_in_box(best_before, best_after, MD_PERSON_BLOCK_THRESHOLD, &box, &blocks, &changed);
                if (!md_box_moved(blocks, changed)) continue;
                pthread_mutex_lock(&g_lock);
                g_person = 1;
                g_person_score = (unsigned)boxes[i].score;
                g_persons++;
                pthread_mutex_unlock(&g_lock);
                printf("[md] person (score %d, box %d,%d-%d,%d, %u of %u blocks moved)\n", (int)boxes[i].score,
                       (int)boxes[i].left, (int)boxes[i].top, (int)boxes[i].right, (int)boxes[i].bottom, changed, blocks);
                break;
            }
        }

        if (tr > 0) printf("[md] motion started (event %u, %u.%02u%%)\n", events, score / 100, score % 100);
        else if (tr < 0) printf("[md] motion ended (peak %u.%02u%%)\n", peak / 100, peak % 100);
    }
    return NULL;
}

void md_pause(int ms)
{
    pthread_mutex_lock(&g_lock);
    g_pause_until = md_pause_extend(g_pause_until, now_ms(), ms);
    pthread_mutex_unlock(&g_lock);
}

int md_motion(void)
{
    pthread_mutex_lock(&g_lock);
    int m = g_state.active || now_ms() < g_pir_until;
    pthread_mutex_unlock(&g_lock);
    return m;
}

void md_pir_wake(void)
{
    pthread_mutex_lock(&g_lock);
    g_pir_until = now_ms() + 30000; /* allow association and the recorder's next poll */
    g_state.events++;
    pthread_mutex_unlock(&g_lock);
}

void md_start(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_started) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    g_started = 1;
    ensure_loaded();
    printf("[md] motion detection: enabled=%d sensitivity=%s preroll=%d s\n", g_enabled, g_sensitivity,
           g_preroll_s);
    pthread_mutex_unlock(&g_lock);

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&th, &attr, md_thread, NULL) != 0) printf("[md] could not start the detection thread\n");
    pthread_attr_destroy(&attr);
}

/* Read at start-up too, before md_start(): loads the saved settings on first use. */
static void ensure_loaded(void)
{
    static int loaded;
    if (!loaded) {
        loaded = 1;
        load();
    }
}

int md_preroll_seconds(void)
{
    pthread_mutex_lock(&g_lock);
    ensure_loaded();
    int s = (g_enabled || now_ms() < g_pir_until) ? g_preroll_s : 0;
    pthread_mutex_unlock(&g_lock);
    return s;
}

int md_preroll_wanted(void)
{
    pthread_mutex_lock(&g_lock);
    int64_t t = now_ms();
    int w = t < g_pir_until || (g_enabled && (g_state.active ||
                                             (g_last_motion_ms >= 0 && t - g_last_motion_ms < 15000)));
    pthread_mutex_unlock(&g_lock);
    return w;
}

static int format(const char *key, char *out, size_t cap)
{
    if (!strcmp(key, "md.enabled"))          snprintf(out, cap, "md.enabled=%d", g_enabled);
    else if (!strcmp(key, "md.sensitivity")) snprintf(out, cap, "md.sensitivity=%s", g_sensitivity);
    else if (!strcmp(key, "md.state"))       snprintf(out, cap, "md.state=%d", g_state.active || now_ms() < g_pir_until);
    else if (!strcmp(key, "md.events"))      snprintf(out, cap, "md.events=%u", g_state.events);
    else if (!strcmp(key, "md.score"))       snprintf(out, cap, "md.score=%u", g_state.score);
    else if (!strcmp(key, "md.peak"))        snprintf(out, cap, "md.peak=%u", g_state.peak);
    else if (!strcmp(key, "md.preroll"))     snprintf(out, cap, "md.preroll=%d", g_preroll_s);
    else if (!strcmp(key, "md.person_detect")) snprintf(out, cap, "md.person_detect=%d", g_person_detect);
    else if (!strcmp(key, "md.person_threshold")) snprintf(out, cap, "md.person_threshold=%d", g_person_threshold);
    else if (!strcmp(key, "md.person"))      snprintf(out, cap, "md.person=%d", g_person);
    else if (!strcmp(key, "md.person_score")) snprintf(out, cap, "md.person_score=%u", g_person_score);
    else if (!strcmp(key, "md.persons"))     snprintf(out, cap, "md.persons=%u", g_persons);
    else if (!strcmp(key, "md.age"))
        snprintf(out, cap, "md.age=%d", g_last_motion_ms < 0 ? -1 : (int)((now_ms() - g_last_motion_ms) / 1000));
    else return -1;
    return 0;
}

int md_ctl_get(const char *key, char *out, size_t cap)
{
    if (!strcmp(key, "md.npu_probe")) { /* bench: one detection on the current picture, outside the lock */
        npu_probe(npu_picture(0), 0, out, cap);
        return 0;
    }
#ifdef AK_BOARD_AV100
    if (!strcmp(key, "md.npu_probe_phys")) { /* bench: the NPU reads the VI buffer itself (m_offset as physical address) */
        const uint8_t *pic = npu_picture(0);
        uint32_t first = pagemap_pfn(pic), last = pagemap_pfn(pic + NPU_FRAME_BYTES - 1);
        uint32_t span = (uint32_t)((((uintptr_t)pic + NPU_FRAME_BYTES - 1) >> 12) - ((uintptr_t)pic >> 12));
        uint32_t phys = first && last == first + span ? (first << 12) | ((uintptr_t)pic & 0xfff) : 0;
        if (phys) npu_probe(pic, phys, out, cap);
        else snprintf(out, cap, "md.npu_probe_phys=no contiguous physical address");
        size_t l = strlen(out);
        snprintf(out + l, cap - l, " pfn=%u..%u span=%u", (unsigned)first, (unsigned)last, (unsigned)span);
        return 0;
    }
#endif
    pthread_mutex_lock(&g_lock);
    int rc = format(key, out, cap);
    pthread_mutex_unlock(&g_lock);
    return rc;
}

void md_ctl_list(void (*emit)(void *arg, const char *line), void *arg)
{
    static const char *const keys[] = {"md.enabled", "md.sensitivity", "md.state", "md.events", "md.score", "md.peak", "md.age",
                                        "md.preroll", "md.person_detect", "md.person_threshold", "md.person", "md.person_score", "md.persons"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        char line[64];
        if (md_ctl_get(keys[i], line, sizeof(line)) == 0) emit(arg, line);
    }
}

void md_set_persist(int on) { g_persist = on; }

/* Bench: an 80x45 luma thumbnail of the picture the detector gets (every 8th sample of NPU_W x NPU_H), one line
 * per row: "md.npu_thumb.<row>=<160 hex digits>". */
void md_npu_thumb(void (*emit)(void *arg, const char *line), void *arg)
{
    const uint8_t *pic = npu_picture(0);
    const int step = NPU_W / 80;
    for (int r = 0; r < NPU_H / step; r++) {
        char line[200];
        int n = snprintf(line, sizeof(line), "md.npu_thumb.%d=", r);
        for (int x = 0; x < 80 && n < (int)sizeof(line) - 3; x++) n += snprintf(line + n, sizeof(line) - n, "%02x", pic[(r * step) * NPU_W + x * step]);
        emit(arg, line);
    }
}

int md_ctl_set(const char *key, const char *val, char *msg, size_t cap)
{
    if (strncmp(key, "md.", 3) != 0) return -1;
    pthread_mutex_lock(&g_lock);
    int rc = 0;
    if (!strcmp(key, "md.enabled")) {
        if (strcmp(val, "0") != 0 && strcmp(val, "1") != 0) {
            snprintf(msg, cap, "ERR md.enabled must be 0 or 1");
            rc = 1;
        } else {
            g_enabled = val[0] == '1';
        }
    } else if (!strcmp(key, "md.person_detect")) {
        if (strcmp(val, "0") != 0 && strcmp(val, "1") != 0) {
            snprintf(msg, cap, "ERR md.person_detect must be 0 or 1");
            rc = 1;
        } else if (val[0] == '1' && !npu_available()) {
            snprintf(msg, cap, "ERR md.person_detect: this image has no person detection helper");
            rc = 1;
        } else {
            g_person_detect = val[0] == '1';
        }
    } else if (!strcmp(key, "md.person_threshold")) {
        char *end = NULL;
        long v = strtol(val, &end, 10);
        if (!*val || *end || v < MD_PERSON_THRESHOLD_MIN || v > MD_PERSON_THRESHOLD_MAX) {
            snprintf(msg, cap, "ERR md.person_threshold range [%d,%d]", MD_PERSON_THRESHOLD_MIN, MD_PERSON_THRESHOLD_MAX);
            rc = 1;
        } else {
            g_person_threshold = (int)v;
        }
    } else if (!strcmp(key, "md.preroll")) {
        char *end = NULL;
        long v = strtol(val, &end, 10);
        if (!*val || *end || v < 0 || v > 15) {
            snprintf(msg, cap, "ERR md.preroll range [0,15]");
            rc = 1;
        } else {
            g_preroll_s = (int)v;
        }
    } else if (!strcmp(key, "md.sensitivity")) {
        md_params_t p;
        if (md_preset(val, &p) != 0) {
            snprintf(msg, cap, "ERR md.sensitivity must be low, medium or high");
            rc = 1;
        } else {
            snprintf(g_sensitivity, sizeof(g_sensitivity), "%s", val);
            g_params = p;
        }
    } else {
        snprintf(msg, cap, "ERR %s is read-only", key);
        rc = 1;
    }
    if (rc == 0) {
        const char *note = "";
        if (!g_persist) note = " (not saved: network peer)";
        else if (save() != 0) note = " (not saved: write failed)";
        snprintf(msg, cap, "OK %s=%s%s", key, val, note);
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}
