/* Exercise the AV100 worker without a motor driver. Run in an empty temporary directory. */
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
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
    elapsed += us / 1000;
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

static int fake_ioctl(int fd, unsigned long op, void *arg)
{
    assert(fd == TILT || fd == PAN);
    if (op == MOTOR_GET_STATUS) {
        if (fail_status) { errno = EIO; return -1; }
        struct motor_message *m = arg;
        m->pos = pos[fd];
        m->status = stuck == 1 || (stuck == 2 && moves);
    } else if (op == MOTOR_RESET) {
        resets++;
        pos[fd] = AX[fd].middle;
    } else if (op == MOTOR_MOVE_LIMIT) {
        moves++;
        pos[fd] += *(int *)arg;
    } else assert(op == MOTOR_STOP || op == MOTOR_SPEED_STEP);
    return 0;
}

void md_pause(int ms) { assert(ms == PAUSE_MS); }
void orient_get(int *flip, int *mirror) { *flip = *mirror = 0; }
int cfg_write_atomic(const char *path, const char *data, size_t len)
{
    pthread_mutex_lock(&g_lock);
    assert(g_state == ST_MOVING || g_state == ST_CALIBRATING);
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
    wait_state(ST_IDLE);
    assert(writes == 2 && restore_position(restored) && restored[PAN] == 1955);
    fail_write = 1;
    assert(command("ptz.move", "-80,0") == 0);
    wait_state(ST_IDLE);
    assert(writes == 2 && !restore_position(restored));
    fail_write = 0;
    assert(command("ptz.stop", "1") == 0);
    wait_state(ST_IDLE);
    assert(writes == 3 && restore_position(restored) && restored[PAN] == 1875);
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
