#include "ptz.h"

#ifdef AK_BOARD_AV100
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "cfg_file.h"
#include "md.h"
#include "orient.h"
#include "ptz_logic.h"

/* ak_motor ioctls and structs, from the AnyCloud39 SDK's ak_motor.h. */
#define AK_MOTOR_MAGIC   'm'
#define MOTOR_PARM       _IOW(AK_MOTOR_MAGIC, 0x00, int)
#define MOTOR_SPEED_STEP _IOW(AK_MOTOR_MAGIC, 0x20, int)
#define MOTOR_MOVE_LIMIT _IOW(AK_MOTOR_MAGIC, 0x40, int)
#define MOTOR_STOP       _IOW(AK_MOTOR_MAGIC, 0x42, int)
#define MOTOR_GET_STATUS _IOW(AK_MOTOR_MAGIC, 0x43, int)
#define MOTOR_RESET      _IOW(AK_MOTOR_MAGIC, 0x60, int)
struct motor_parm { int pos, speed_step, steps_one_circle, total_steps, boundary_steps; };
struct motor_message { int status, pos, speed_step, speed_angle, steps_one_circle, total_steps, boundary_steps, attach_timer; };
struct motor_reset_data { int total_steps, cur_step; };
#define MOTOR_IS_RUNNING 1

#ifndef PTZ_FILE
#define PTZ_FILE     "/etc/config/openlsc/ptz"
#endif
#ifndef PTZ_AUTOCAL_FILE
#define PTZ_AUTOCAL_FILE "/etc/config/openlsc/ptz_autocal"   /* empty: calibrate at start when no position is saved */
#endif
#define RUN_KEEP_MS  1500
#define PAUSE_MS     3000
#define RESET_MAX_MS 90000
#define SAVE_EVERY_MS 30000 /* flash wear: at most one position write per 30 s, except before a sleep */

enum { TILT = 0, PAN = 1 };
/* Driver parameters as stock sets them (total and boundary), at speeds that keep the steps: the tilt lost steps on
 * the way down at stock's 300 Hz and repeats at 150 Hz; the pan returned exactly at 600 Hz, 300 Hz is easier to aim. */
static const struct { const char *dev; int speed, total, boundary, min, max, middle; } AX[2] = {
    { "/dev/motor0", 150, 1600, 50, PTZ_TILT_MIN, PTZ_TILT_MAX, 800 },
    { "/dev/motor1", 300, 3750, 0, PTZ_PAN_MIN, PTZ_PAN_MAX, 1875 },
};

typedef enum { REQ_NONE, REQ_GOTO, REQ_RUN, REQ_STOP, REQ_CALIBRATE } req_t;
typedef enum { ST_NONE, ST_UNCAL, ST_IDLE, ST_MOVING, ST_CALIBRATING } state_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static int g_fd[2] = { -1, -1 };
static int g_calibrated;
static int g_sleeping;
static int64_t g_worker_started;
static state_t g_state = ST_NONE;
static req_t g_req;
static int g_req_target[2]; /* REQ_GOTO: motor positions */
static int g_req_dir[2];    /* REQ_RUN: -1, 0, 1 per motor */
static int g_run_dir[2];    /* the hold being carried out, all 0 when none */
static int64_t g_run_until;
static int g_goto;          /* the move being carried out is a REQ_GOTO, to g_dest */
static int g_dest[2];
static int g_unsaved;       /* standing still at a position that is not in the file yet */
static int g_flush;         /* a sleep waits for that position: save it now */
static int g_saving;        /* the worker is writing it */
/* Worker only: what the file holds, -1 when there is none, and when the next write is due. */
static int g_saved[2] = { -1, -1 };
static int64_t g_save_after;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The motor's position, -1 when the driver does not answer; *running when it is moving. */
static int axis_pos(int a, int *running)
{
    struct motor_message m;
    memset(&m, 0, sizeof(m));
    if (ioctl(g_fd[a], MOTOR_GET_STATUS, &m) < 0) {
        printf("[ptz] motor%d status: %s\n", a, strerror(errno));
        return -1;
    }
    if (running) *running = m.status == MOTOR_IS_RUNNING;
    return m.pos;
}

static int axis_stop(int a)
{
    int v = 0;
    if (ioctl(g_fd[a], MOTOR_STOP, &v) == 0) return 0;
    printf("[ptz] motor%d stop: %s\n", a, strerror(errno));
    return -1;
}

static int axis_to(int a, int target)
{
    int running = 0, pos = axis_pos(a, &running);
    if (pos < 0) return -1;
    if (running) {
        if (axis_stop(a) < 0 || (pos = axis_pos(a, NULL)) < 0) return -1;
    }
    int d = target - pos;
    if (d && ioctl(g_fd[a], MOTOR_MOVE_LIMIT, &d) < 0) {
        printf("[ptz] motor%d move %d: %s\n", a, d, strerror(errno));
        return -1;
    }
    return 0;
}

static int any_running(void)
{
    int r0 = 0, r1 = 0;
    if (axis_pos(TILT, &r0) < 0 || axis_pos(PAN, &r1) < 0) return -1;
    return r0 || r1;
}

/* Only the motor worker changes the saved coordinates. Never restore an old
 * coordinate frame after the driver has lost its reference. */
static void invalidate_position(void)
{
    g_saved[PAN] = g_saved[TILT] = -1;
    if (unlink(PTZ_FILE) < 0 && errno != ENOENT)
        printf("[ptz] cannot remove stale position: %s\n", strerror(errno));
}

/* 0 when the position is in the file (or could not be written), 1 when the write
 * has to wait for SAVE_EVERY_MS, -1 when the position cannot be trusted. Keep
 * the worker busy through the atomic write. A storage error does not lose the
 * current motor reference, but an older position is unsafe on wake. */
static int save_position(int force)
{
    int p = axis_pos(PAN, NULL), t = axis_pos(TILT, NULL);
    if (p < PTZ_PAN_MIN || p > PTZ_PAN_MAX || t < PTZ_TILT_MIN || t > PTZ_TILT_MAX) {
        printf("[ptz] invalid final position: pan %d tilt %d\n", p, t);
        return -1;
    }
    if (p == g_saved[PAN] && t == g_saved[TILT]) return 0;
    if (!force && now_ms() < g_save_after) return 1;
    g_save_after = now_ms() + SAVE_EVERY_MS;
    char buf[48];
    int n = ptz_state_format(p, t, buf, sizeof(buf));
    if (n > 0 && cfg_write_atomic(PTZ_FILE, buf, (size_t)n) == 0) {
        g_saved[PAN] = p;
        g_saved[TILT] = t;
    } else {
        printf("[ptz] saving the position failed: %s\n", strerror(errno));
        invalidate_position();
    }
    return 0;
}

static int calibrate(void)
{
    for (int a = TILT; a <= PAN; a++) {
        if (axis_stop(a) < 0) return -1;
        struct motor_reset_data rd = { -1, -1 };
        md_pause(PAUSE_MS);
        if (ioctl(g_fd[a], MOTOR_RESET, &rd) < 0) {
            printf("[ptz] motor%d reset: %s\n", a, strerror(errno));
            return -1;
        }
        int64_t until = now_ms() + RESET_MAX_MS;
        int running = 1;
        while (running && now_ms() < until) {
            md_pause(PAUSE_MS);
            usleep(100000);
            if (axis_pos(a, &running) < 0) return -1;
        }
        if (running) {
            printf("[ptz] motor%d homing timed out\n", a);
            return -1;
        }
        int speed = AX[a].speed;
        if (ioctl(g_fd[a], MOTOR_SPEED_STEP, &speed) < 0) {
            printf("[ptz] motor%d speed: %s\n", a, strerror(errno));
            return -1;
        }
    }
    /* The tilt's RESET middle, 800, looks at the ceiling. */
    if (axis_to(TILT, (PTZ_TILT_MIN + PTZ_TILT_MAX) / 2) < 0 ||
        axis_to(PAN, AX[PAN].middle) < 0) return -1;
    int64_t until = now_ms() + 30000;
    while (now_ms() < until) {
        int moving = any_running();
        if (moving <= 0) return moving;
        md_pause(PAUSE_MS);
        usleep(100000);
    }
    printf("[ptz] centering timed out\n");
    return -1;
}

/* Wait for a request; meanwhile write a position that had to wait, when it is
 * due or a sleep asks for it. g_lock held on entry and return. */
static void wait_request(void)
{
    while (g_req == REQ_NONE) {
        if (!g_unsaved) {
            pthread_cond_wait(&g_cond, &g_lock);
            continue;
        }
        if (!g_flush && now_ms() < g_save_after) {
            pthread_mutex_unlock(&g_lock);
            usleep(50000);
            pthread_mutex_lock(&g_lock);
            continue;
        }
        g_saving = 1;
        g_worker_started = now_ms();
        pthread_mutex_unlock(&g_lock);
        int valid = save_position(1) == 0;
        if (!valid) invalidate_position();
        pthread_mutex_lock(&g_lock);
        g_saving = g_unsaved = g_flush = 0;
        if (!valid) {
            g_calibrated = 0;
            g_state = ST_UNCAL;
            if (g_req != REQ_CALIBRATE) g_req = REQ_NONE;
        }
    }
}

static void *worker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        wait_request();
        g_worker_started = now_ms();
        req_t r = g_req;
        g_req = REQ_NONE;
        g_unsaved = 0; /* decided again when the motors stand still */
        int target[2] = { g_req_target[0], g_req_target[1] };
        int dir[2] = { g_req_dir[0], g_req_dir[1] };

        if (r == REQ_CALIBRATE) {
            g_state = ST_CALIBRATING;
            g_run_dir[0] = g_run_dir[1] = 0;
            g_goto = 0;
            pthread_mutex_unlock(&g_lock);
            invalidate_position(); /* homing moves the coordinate frame */
            int ok = calibrate() == 0;
            if (ok) ok = save_position(1) == 0;
            if (!ok) {
                axis_stop(TILT);
                axis_stop(PAN);
                invalidate_position();
            }
            md_pause(PAUSE_MS);
            pthread_mutex_lock(&g_lock);
            g_flush = 0;
            g_calibrated = ok;
            g_state = g_calibrated ? ST_IDLE : ST_UNCAL;
            printf("[ptz] calibration %s\n", ok ? "done" : "failed");
            continue;
        }

        g_state = ST_MOVING;
        g_run_dir[0] = g_run_dir[1] = 0;
        g_goto = r == REQ_GOTO;
        memcpy(g_dest, target, sizeof(g_dest));
        pthread_mutex_unlock(&g_lock);
        /* The file goes before the motors turn: a crash or power loss then
         * means "uncalibrated" at the next boot, never a wrong position. */
        if (g_saved[PAN] >= 0 && (r == REQ_RUN || (r == REQ_GOTO && memcmp(target, g_saved, sizeof(target)))))
            invalidate_position();
        md_pause(PAUSE_MS);
        int failed = 0;
        for (int a = TILT; a <= PAN; a++) {
            if (r == REQ_STOP || (r == REQ_RUN && !dir[a]))
                failed |= axis_stop(a) < 0;
            else {
                int dest = r == REQ_GOTO ? target[a] : (dir[a] > 0 ? AX[a].max : AX[a].min);
                failed |= axis_to(a, dest) < 0;
            }
        }
        pthread_mutex_lock(&g_lock);
        if (r == REQ_RUN) {
            g_run_dir[0] = dir[0];
            g_run_dir[1] = dir[1];
            g_run_until = now_ms() + RUN_KEEP_MS;
        }

        int64_t deadline = now_ms() + 30000; /* longest travel is under 13 s */
        /* Wait for the move to end, a new request, or the hold to lapse. */
        for (;;) {
            if (!failed && g_req != REQ_NONE) break;
            int expired = (g_run_dir[0] || g_run_dir[1]) && now_ms() > g_run_until;
            if (expired) g_run_dir[0] = g_run_dir[1] = 0;
            pthread_mutex_unlock(&g_lock);
            if (expired) {
                failed |= axis_stop(TILT) < 0;
                failed |= axis_stop(PAN) < 0;
            }
            md_pause(PAUSE_MS);
            int moving = failed ? -1 : any_running();
            if (moving < 0 || (moving && now_ms() >= deadline)) {
                printf("[ptz] motor command failed or travel timed out\n");
                axis_stop(TILT);
                axis_stop(PAN);
                invalidate_position();
                pthread_mutex_lock(&g_lock);
                g_calibrated = 0;
                g_goto = 0;
                g_state = ST_UNCAL;
                if (g_req != REQ_CALIBRATE) g_req = REQ_NONE;
                break;
            }
            if (moving) usleep(50000);
            pthread_mutex_lock(&g_lock);
            if (!moving) break;
        }
        if (g_req != REQ_NONE) continue;
        if (!g_calibrated) {
            g_state = ST_UNCAL;
            continue;
        }
        g_run_dir[0] = g_run_dir[1] = 0;
        int force = g_sleeping || g_flush;
        pthread_mutex_unlock(&g_lock);
        md_pause(PAUSE_MS);
        int saved = save_position(force), valid = saved >= 0;
        if (!valid) invalidate_position();
        pthread_mutex_lock(&g_lock);
        if (!valid && g_req != REQ_CALIBRATE) g_req = REQ_NONE;
        g_unsaved = saved == 1;
        if (!g_unsaved) g_flush = 0;
        g_goto = 0;
        g_calibrated = valid;
        g_state = valid ? ST_IDLE : ST_UNCAL;
    }
    return NULL;
}

static int restore_position(int pos[2])
{
    char buf[128];
    int fd = open(PTZ_FILE, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT) printf("[ptz] opening position: %s\n", strerror(errno));
        return 0;
    }
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0) printf("[ptz] reading position: %s\n", strerror(errno));
    close(fd);
    if (n < 0) return 0;
    if ((size_t)n < sizeof(buf) && !memchr(buf, 0, (size_t)n)) {
        buf[n] = 0;
        if (ptz_state_parse(buf, &pos[PAN], &pos[TILT]) == 0) return 1;
    }
    printf("[ptz] invalid saved position\n");
    return 0;
}

/* A rehearsal keeps the settings in RAM, so no position survives a boot: an empty ptz_autocal file in the settings
 * directory asks for the calibration at start instead of leaving pan/tilt refused until someone calibrates. g_lock
 * held. */
static void autocal_locked(void)
{
    if (g_state != ST_UNCAL || access(PTZ_AUTOCAL_FILE, F_OK) != 0) return;
    g_req = REQ_CALIBRATE;
    pthread_cond_signal(&g_cond);
    printf("[ptz] %s present: calibrating\n", PTZ_AUTOCAL_FILE);
}

void ptz_init(void)
{
    for (int a = TILT; a <= PAN; a++) {
        g_fd[a] = open(AX[a].dev, O_RDWR | O_CLOEXEC);
        if (g_fd[a] < 0) {
            printf("[ptz] %s: %s: no pan/tilt\n", AX[a].dev, strerror(errno));
            if (a == PAN) close(g_fd[TILT]);
            g_fd[TILT] = g_fd[PAN] = -1;
            return;
        }
    }
    int pos[2] = { AX[TILT].middle, AX[PAN].middle };
    int restored = restore_position(pos);
    for (int a = TILT; a <= PAN; a++) {
        struct motor_parm parm = { pos[a], AX[a].speed, 4096, AX[a].total, AX[a].boundary };
        if (ioctl(g_fd[a], MOTOR_PARM, &parm) < 0) {
            printf("[ptz] motor%d parameters: %s\n", a, strerror(errno));
            restored = 0;
        }
    }
    pthread_mutex_lock(&g_lock);
    g_calibrated = restored;
    if (restored) memcpy(g_saved, pos, sizeof(g_saved));
    g_state = g_calibrated ? ST_IDLE : ST_UNCAL;
    printf("[ptz] pan %d tilt %d (%s)\n", axis_pos(PAN, NULL), axis_pos(TILT, NULL),
           g_calibrated ? "saved position" : "uncalibrated: SET ptz.calibrate 1");
    pthread_t th;
    if (pthread_create(&th, NULL, worker, NULL) == 0) pthread_detach(th);
    else g_state = ST_NONE;
    autocal_locked();
    pthread_mutex_unlock(&g_lock);
}

/* Two 90 s reset windows, 30 s to centre, plus margin for driver
 * calls and the final write. A wedged driver must not flatten the battery. */
#define PTZ_DRAIN_MS 240000
int ptz_prepare_sleep(int drain)
{
    pthread_mutex_lock(&g_lock);
    int64_t until = now_ms() + PTZ_DRAIN_MS;
    while (g_req != REQ_NONE || g_state == ST_MOVING || g_state == ST_CALIBRATING || g_unsaved) {
        int64_t now = now_ms();
        if (now >= until || ((g_state == ST_MOVING || g_state == ST_CALIBRATING || g_saving) &&
                             now - g_worker_started >= PTZ_DRAIN_MS)) {
            printf("[ptz] worker stalled, proceeding with sleep without a confirmed position\n");
            break;
        }
        if (g_unsaved) g_flush = 1; /* the worker looks every 50 ms */
        if (!drain) {
            pthread_mutex_unlock(&g_lock);
            return 0;
        }
        g_sleeping = 1;
        pthread_mutex_unlock(&g_lock);
        usleep(100000);
        pthread_mutex_lock(&g_lock);
    }
    g_sleeping = 1;
    pthread_mutex_unlock(&g_lock);
    return 1;
}

void ptz_cancel_sleep(void)
{
    pthread_mutex_lock(&g_lock);
    g_sleeping = 0;
    pthread_mutex_unlock(&g_lock);
}

static const char *state_name(state_t s)
{
    switch (s) {
    case ST_UNCAL:       return "uncalibrated";
    case ST_IDLE:        return "idle";
    case ST_MOVING:      return "moving";
    case ST_CALIBRATING: return "calibrating";
    default:             return "none";
    }
}

int ptz_ctl_get(const char *key, char *out, size_t cap)
{
    if (strncmp(key, "ptz.", 4) != 0) return -1;
    pthread_mutex_lock(&g_lock);
    state_t st = g_state;
    pthread_mutex_unlock(&g_lock);
    if (!strcmp(key, "ptz.state")) snprintf(out, cap, "ptz.state=%s", state_name(st));
    else if (!strcmp(key, "ptz.range"))
        snprintf(out, cap, "ptz.range=%d,%d,%d,%d", PTZ_PAN_MIN, PTZ_PAN_MAX, PTZ_TILT_MIN, PTZ_TILT_MAX);
    else if (st != ST_NONE && (!strcmp(key, "ptz.pan") || !strcmp(key, "ptz.tilt"))) {
        int pos = axis_pos(key[4] == 'p' ? PAN : TILT, NULL);
        if (pos < 0) return -1;
        snprintf(out, cap, "%s=%d", key, pos);
    } else return -1;
    return 0;
}

int ptz_ctl_set(const char *key, const char *val, char *msg, size_t cap)
{
    if (strncmp(key, "ptz.", 4) != 0) return -1;
    pthread_mutex_lock(&g_lock);
    int rc = 1;
    if (g_state == ST_NONE) {
        snprintf(msg, cap, "ERR %s: this camera has no pan/tilt", key);
    } else if (g_sleeping && (strcmp(key, "ptz.stop") || g_state != ST_MOVING)) {
        snprintf(msg, cap, "ERR %s: sleeping", key);
    } else if (g_state == ST_CALIBRATING || g_req == REQ_CALIBRATE) {
        snprintf(msg, cap, "ERR %s: calibrating", key);
    } else if (!strcmp(key, "ptz.calibrate")) {
        if (strcmp(val, "1")) snprintf(msg, cap, "ERR ptz.calibrate want 1");
        else {
            g_req = REQ_CALIBRATE;
            pthread_cond_signal(&g_cond);
            snprintf(msg, cap, "OK ptz.calibrate=1");
            rc = 0;
        }
    } else if (!strcmp(key, "ptz.stop")) {
        if (strcmp(val, "1")) snprintf(msg, cap, "ERR ptz.stop want 1");
        else {
            g_req = REQ_STOP;
            pthread_cond_signal(&g_cond);
            snprintf(msg, cap, "OK ptz.stop=1");
            rc = 0;
        }
    } else if (!g_calibrated) {
        snprintf(msg, cap, "ERR %s: position unknown, SET ptz.calibrate 1 first", key);
    } else if (!strcmp(key, "ptz.run")) {
        int dx, dy, dp, dt, flip, mirror;
        if (ptz_parse_pair(val, -1, 1, &dx, &dy) != 0) snprintf(msg, cap, "ERR ptz.run want dx,dy of -1, 0 or 1");
        else {
            orient_get(&flip, &mirror);
            ptz_view_to_motor(dx, dy, flip, mirror, &dp, &dt);
            if (g_state == ST_MOVING && g_req == REQ_NONE && g_run_dir[PAN] == dp && g_run_dir[TILT] == dt && (dp || dt)) {
                g_run_until = now_ms() + RUN_KEEP_MS; /* the same hold, still pressed */
            } else {
                g_req = (dp || dt) ? REQ_RUN : REQ_STOP;
                g_req_dir[PAN] = dp;
                g_req_dir[TILT] = dt;
                pthread_cond_signal(&g_cond);
            }
            snprintf(msg, cap, "OK ptz.run=%d,%d", dx, dy);
            rc = 0;
        }
    } else if (!strcmp(key, "ptz.move") || !strcmp(key, "ptz.goto")) {
        int x, y, target[2];
        int move = key[4] == 'm';
        if (ptz_parse_pair(val, move ? -4096 : 0, move ? 4096 : 4096, &x, &y) != 0) {
            snprintf(msg, cap, move ? "ERR ptz.move want dx,dy within 4096 steps" : "ERR ptz.goto want pan,tilt");
        } else {
            if (move) {
                int flip, mirror, dp, dt;
                orient_get(&flip, &mirror);
                ptz_view_to_motor(x, y, flip, mirror, &dp, &dt);
                /* From where the motors are going, so that quick nudges add up. */
                const int *going = g_req == REQ_GOTO ? g_req_target : g_req == REQ_NONE && g_goto ? g_dest : NULL;
                int base_p = going ? going[PAN] : axis_pos(PAN, NULL);
                int base_t = going ? going[TILT] : axis_pos(TILT, NULL);
                if (base_p < 0 || base_t < 0) {
                    snprintf(msg, cap, "ERR ptz.move: position unreadable");
                    pthread_mutex_unlock(&g_lock);
                    return 1;
                }
                target[PAN] = base_p + dp;
                target[TILT] = base_t + dt;
            } else {
                target[PAN] = x;
                target[TILT] = y;
            }
            g_req = REQ_GOTO;
            g_req_target[PAN] = ptz_clamp(target[PAN], PTZ_PAN_MIN, PTZ_PAN_MAX);
            g_req_target[TILT] = ptz_clamp(target[TILT], PTZ_TILT_MIN, PTZ_TILT_MAX);
            pthread_cond_signal(&g_cond);
            snprintf(msg, cap, "OK ptz.goto=%d,%d", g_req_target[PAN], g_req_target[TILT]);
            rc = 0;
        }
    } else {
        snprintf(msg, cap, "ERR %s is read-only or unknown", key);
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

void ptz_ctl_list(void (*emit)(void *arg, const char *line), void *arg)
{
    static const char *const keys[] = { "ptz.state", "ptz.pan", "ptz.tilt", "ptz.range" };
    char line[96];
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (ptz_ctl_get(keys[i], line, sizeof(line)) == 0) emit(arg, line);
}

#else
#include <string.h>
void ptz_init(void) {}
int ptz_prepare_sleep(int drain) { (void)drain; return 1; }
void ptz_cancel_sleep(void) {}
int  ptz_ctl_get(const char *key, char *out, size_t cap) { (void)key; (void)out; (void)cap; return -1; }
int  ptz_ctl_set(const char *key, const char *val, char *msg, size_t cap) { (void)key; (void)val; (void)msg; (void)cap; return -1; }
void ptz_ctl_list(void (*emit)(void *arg, const char *line), void *arg) { (void)emit; (void)arg; }
#endif
