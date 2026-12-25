/* Exercise the AV100 worker without a motor driver. Run in an empty temporary directory. */
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int fake_ioctl(int fd, unsigned long op, void *arg);
static int fake_clock(clockid_t id, struct timespec *ts);
static int fake_wait(unsigned int us);
#define PTZ_FILE "ptz"
#define PTZ_AUTOCAL_FILE "ptz_autocal"
#define AK_BOARD_AV100
#define ioctl fake_ioctl
#define clock_gettime fake_clock
#define usleep fake_wait
#include "ptz.c"
#undef usleep
#undef clock_gettime
#undef ioctl

static int pos[2] = {800, 1875};
static int fail_write, fail_status, stuck, resets, writes, moves;
static int64_t elapsed;
/* travel: a move takes until turn() has made its steps. hold_clock: waiting does not advance the fake clock. */
static pthread_mutex_t motor_lock = PTHREAD_MUTEX_INITIALIZER;
static int travel, hold_clock, left[2];
static int fake_clock(clockid_t id, struct timespec *ts)
{
    (void)id;
    ts->tv_sec = elapsed / 1000;
    ts->tv_nsec = elapsed % 1000 * 1000000;
    return 0;
}
static int command(const char *key, const char *value);
static int finish_during_sleep;
static int fake_wait(unsigned int us)
{
    if (hold_clock) usleep(1000);
    else elapsed += us / 1000;
    if (finish_during_sleep) {
        assert(command("ptz.calibrate", "1") == 1);
        assert(command("ptz.move", "80,0") == 1);
        pthread_mutex_lock(&g_lock);
        assert(g_sleeping);
        g_state = ST_IDLE;
        pthread_mutex_unlock(&g_lock);
        finish_during_sleep = 0;
    }
    return 0;
}

static int motor_ioctl(int fd, unsigned long op, void *arg)
{
    assert(fd == TILT || fd == PAN);
    if (op == MOTOR_GET_STATUS) {
        if (fail_status) { errno = EIO; return -1; }
        struct motor_message *m = arg;
        m->pos = pos[fd];
        m->status = stuck == 1 || (stuck == 2 && moves) || left[fd];
    } else if (op == MOTOR_RESET) {
        resets++;
        pos[fd] = AX[fd].middle;
    } else if (op == MOTOR_MOVE_LIMIT) {
        moves++;
        assert(access(PTZ_FILE, F_OK) < 0); /* never a stale file while turning */
        if (travel) left[fd] = *(int *)arg;
        else pos[fd] += *(int *)arg;
    } else if (op == MOTOR_STOP) left[fd] = 0;
    else assert(op == MOTOR_SPEED_STEP);
    return 0;
}
static int fake_ioctl(int fd, unsigned long op, void *arg)
{
    pthread_mutex_lock(&motor_lock);
    int rc = motor_ioctl(fd, op, arg);
    pthread_mutex_unlock(&motor_lock);
    return rc;
}
/* Wait until motor a is on its way to position to, then let it make n steps. */
static void turn(int a, int to, int n)
{
    for (int i = 0; i < 2000; i++) {
        pthread_mutex_lock(&motor_lock);
        int there = left[a] && pos[a] + left[a] == to;
        if (there) {
            pos[a] += n;
            left[a] -= n;
        }
        pthread_mutex_unlock(&motor_lock);
        if (there) return;
        usleep(1000);
    }
    assert(0 && "motor is not on its way there");
}

void md_pause(int ms) { assert(ms == PAUSE_MS); }
void orient_get(int *flip, int *mirror) { *flip = *mirror = 0; }
int cfg_write_atomic(const char *path, const char *data, size_t len)
{
    pthread_mutex_lock(&g_lock);
    assert(g_state == ST_MOVING || g_state == ST_CALIBRATING || g_saving);
    pthread_mutex_unlock(&g_lock);
    assert(!ptz_prepare_sleep(0)); /* no power cut mid-write */
    if (fail_write) { errno = ENOSPC; return -1; }
    FILE *f = fopen(path, "w");
    assert(f && fwrite(data, 1, len, f) == len && fclose(f) == 0);
    writes++;
    return 0;
}

static int command(const char *key, const char *value)
{
    char msg[128];
    return ptz_ctl_set(key, value, msg, sizeof(msg));
}
static void wait_state(state_t expected)
{
    for (int i = 0; i < 2000; i++) {
        pthread_mutex_lock(&g_lock);
        int done = g_state == expected && g_req == REQ_NONE;
        pthread_mutex_unlock(&g_lock);
        if (done) return;
        usleep(1000);
    }
    assert(0 && "worker did not finish");
}
static int unsaved(void)
{
    pthread_mutex_lock(&g_lock);
    int u = g_unsaved;
    pthread_mutex_unlock(&g_lock);
    return u;
}
/* Idle, and a position that had to wait is written. */
static void wait_saved(void)
{
    wait_state(ST_IDLE);
    for (int i = 0; i < 2000 && unsaved(); i++) usleep(1000);
    assert(!unsaved());
}

/* Moves that take time. In: calibrated, idle, position saved. */
static void test_nudges(void)
{
    int p[2], w = writes;
    hold_clock = travel = 1;
    elapsed += SAVE_EVERY_MS;                      /* the next write is due at once */
    int pan = pos[PAN], tilt = pos[TILT];
    assert(command("ptz.move", "100,0") == 0);
    turn(PAN, pan + 100, 40);
    assert(command("ptz.move", "100,0") == 0);     /* a second press on the way: 200 in all */
    turn(PAN, pan + 200, 10);
    assert(command("ptz.move", "0,-100") == 0);    /* the other axis does not cut the pan short */
    turn(TILT, tilt - 100, -100);
    turn(PAN, pan + 200, 150);
    wait_state(ST_IDLE);
    assert(pos[PAN] == pan + 200 && pos[TILT] == tilt - 100);
    assert(writes == w + 1 && !unsaved() && restore_position(p) && p[PAN] == pan + 200 && p[TILT] == tilt - 100);

    assert(command("ptz.move", "100,0") == 0);
    turn(PAN, pan + 300, 30);
    assert(command("ptz.stop", "1") == 0);
    wait_state(ST_IDLE);
    assert(pos[PAN] == pan + 230);
    assert(command("ptz.move", "-30,0") == 0);     /* after a stop: from the real position */
    turn(PAN, pan + 200, -30);
    wait_state(ST_IDLE);
    assert(command("ptz.run", "1,0") == 0);
    turn(PAN, PTZ_PAN_MAX, 50);
    assert(command("ptz.move", "10,0") == 0);      /* during a hold: from the real position */
    turn(PAN, pan + 260, 10);
    wait_state(ST_IDLE);

    /* All of that within 30 s of the last write: nothing written, and no stale file for a crash to restore. */
    assert(writes == w + 1 && unsaved() && access(PTZ_FILE, F_OK) < 0);
    hold_clock = 0;                                /* the 30 s pass */
    wait_saved();
    assert(writes == w + 2 && restore_position(p) && p[PAN] == pan + 260);
    travel = 0;
}

/* A position that waits for its write is written before the power goes. */
static void test_sleep_saves(void)
{
    int p[2], w = writes, pan = pos[PAN];
    hold_clock = 1;
    assert(command("ptz.move", "10,0") == 0);
    wait_state(ST_IDLE);
    assert(writes == w && unsaved());
    assert(!ptz_prepare_sleep(0));                 /* automatic: asks for the write, retried a second later */
    wait_saved();
    assert(writes == w + 1 && ptz_prepare_sleep(0) && restore_position(p) && p[PAN] == pan + 10);
    ptz_cancel_sleep();
    assert(command("ptz.move", "10,0") == 0);
    wait_state(ST_IDLE);
    assert(writes == w + 1 && ptz_prepare_sleep(1)); /* requested: waits for the write */
    assert(writes == w + 2 && restore_position(p) && p[PAN] == pan + 20);
    ptz_cancel_sleep();
    travel = 1;
    assert(command("ptz.move", "10,0") == 0);
    turn(PAN, pan + 30, 5);
    assert(!ptz_prepare_sleep(0));
    turn(PAN, pan + 30, 5);
    assert(ptz_prepare_sleep(1));                  /* requested as the move ends */
    assert(writes == w + 3 && restore_position(p) && p[PAN] == pan + 30);
    ptz_cancel_sleep();
    assert(command("ptz.move", "10,0") == 0);
    fail_write = 1;                                /* a storage error must not keep the camera awake */
    turn(PAN, pan + 40, 10);
    assert(ptz_prepare_sleep(1) && access(PTZ_FILE, F_OK) < 0);
    ptz_cancel_sleep();
    fail_write = travel = hold_clock = 0;
}

int main(void)
{
    /* Timer wake before motor init, or a device with no motors. */
    assert(ptz_prepare_sleep(0));
    ptz_cancel_sleep();
    g_state = ST_MOVING;
    assert(!ptz_prepare_sleep(0));
    assert(!g_sleeping);
    finish_during_sleep = 1;
    assert(ptz_prepare_sleep(1) && !finish_during_sleep);
    assert(command("ptz.calibrate", "1") == 1);
    ptz_cancel_sleep(); /* standby failed, the host is still up */
    assert(!g_sleeping);
    g_state = ST_CALIBRATING;
    assert(!ptz_prepare_sleep(0));
    assert(ptz_prepare_sleep(1) && elapsed == PTZ_DRAIN_MS);
    ptz_cancel_sleep();
    elapsed = 0;
    g_fd[TILT] = TILT;
    g_fd[PAN] = PAN;
    g_state = ST_UNCAL;
    autocal_locked();                             /* no flag file: nothing asked */
    assert(g_req == REQ_NONE);
    FILE *flag = fopen(PTZ_AUTOCAL_FILE, "w");
    assert(flag && fclose(flag) == 0);
    g_state = ST_IDLE;
    autocal_locked();                             /* a saved position: no calibration */
    assert(g_req == REQ_NONE);
    g_state = ST_UNCAL;
    autocal_locked();
    assert(g_req == REQ_CALIBRATE);
    g_req = REQ_NONE;
    assert(unlink(PTZ_AUTOCAL_FILE) == 0);
    assert(command("ptz.calibrate", "1") == 0);
    assert(command("ptz.calibrate", "1") == 1);
    assert(command("ptz.move", "80,0") == 1);
    assert(command("ptz.stop", "1") == 1);
    assert(g_req == REQ_CALIBRATE);
    assert(!ptz_prepare_sleep(0));
    g_state = ST_CALIBRATING;
    g_req = REQ_NONE;
    assert(command("ptz.calibrate", "1") == 1);
    g_state = ST_UNCAL;
    assert(command("ptz.calibrate", "1") == 0);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, worker, NULL));
    wait_state(ST_IDLE);
    assert(resets == 2 && writes == 1 && access(PTZ_FILE, F_OK) == 0);
    assert(ptz_prepare_sleep(0));
    assert(command("ptz.move", "80,0") == 1);
    ptz_cancel_sleep();
    int restored[2];
    assert(restore_position(restored) && restored[PAN] == 1875 && restored[TILT] == 1015);
    assert(command("ptz.stop", "1") == 0);
    wait_state(ST_IDLE);
    assert(writes == 1);
    assert(command("ptz.move", "80,0") == 0);
    wait_saved();
    assert(writes == 2 && restore_position(restored) && restored[PAN] == 1955);
    fail_write = 1;
    assert(command("ptz.move", "-80,0") == 0);
    wait_saved();
    assert(writes == 2 && !restore_position(restored));
    fail_write = 0;
    assert(command("ptz.stop", "1") == 0);
    wait_saved();
    assert(writes == 3 && restore_position(restored) && restored[PAN] == 1875);
    test_nudges();
    test_sleep_saves();
    assert(command("ptz.goto", "1875,1015") == 0);
    wait_saved();
    writes = 3;
    pos[TILT] = 0;
    assert(command("ptz.stop", "1") == 0);
    wait_state(ST_UNCAL);
    assert(writes == 3 && !restore_position(restored));
    assert(command("ptz.calibrate", "1") == 0);
    wait_state(ST_IDLE);
    fail_status = 1;
    assert(command("ptz.move", "80,0") == 1);
    assert(command("ptz.calibrate", "1") == 0);
    wait_state(ST_UNCAL);
    assert(!g_calibrated && access(PTZ_FILE, F_OK) < 0);
    assert(command("ptz.goto", "1800,800") == 1);
    fail_status = 0;
    stuck = 1;
    elapsed = resets = 0;
    assert(command("ptz.calibrate", "1") == 0);
    wait_state(ST_UNCAL);
    assert(elapsed == RESET_MAX_MS && writes == 4);
    stuck = 2;
    elapsed = resets = moves = 0;
    assert(command("ptz.calibrate", "1") == 0);
    wait_state(ST_UNCAL);
    assert(elapsed == 30200 && writes == 4);
    puts("ptz_worker: OK");
    return 0;
}
