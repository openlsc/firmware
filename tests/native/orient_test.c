/* Real orientation state machine, simulated ISP. No camera or filesystem. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "ak_ioctls.h"
#include "orient.h"
#include "ptz_logic.h"

static int locked, calls, refuse, actual_flip, actual_mirror;

void isp_cfg_lock(void) { assert(!locked); locked = 1; }
void isp_cfg_unlock(void) { assert(locked); locked = 0; }
void md_pause(int ms) { assert(ms > 0); }
int isp_tunnel(uint32_t cmd, void *data)
{
    assert(locked && cmd == ISP_INNER_FLIP_MIRROR);
    calls++;
    if (refuse) return -1;
    actual_flip = ((int32_t *)data)[0];
    actual_mirror = ((int32_t *)data)[1];
    return 0;
}

static void check_picture(void)
{
    int f, m, pan, tilt;
    orient_get(&f, &m);
    assert(f == actual_flip && m == actual_mirror);
    ptz_view_to_motor(80, 80, f, m, &pan, &tilt);
    assert(pan == (actual_mirror ? -80 : 80));
    assert(tilt == (actual_flip ? -80 : 80));
}

static void reload(int fail)
{
    isp_cfg_lock();
#ifdef AK_BOARD_AV100
    actual_flip = actual_mirror = 1;
#else
    actual_flip = actual_mirror = 0;
#endif
    refuse = fail;
    assert(orient_after_mode_switch() == -fail);
    isp_cfg_unlock();
    check_picture();
}

int main(void)
{
    int f, m;
    assert(orient_set(0, 1) == 0 && !calls);
    orient_get(&f, &m);
    assert(!f && m);
    orient_ready();
    check_picture();
    assert(calls == 1);
    reload(1);
    assert(orient_pending());
    refuse = 0;
    assert(orient_set(0, 1) == 0 && calls == 3 && !orient_pending());
    check_picture();
    assert(orient_set(0, 1) == 0 && calls == 3);
    refuse = 1;
    assert(orient_set(1, 0) == -1 && orient_pending());
    check_picture();
    reload(0);
    assert(actual_flip && !actual_mirror && !orient_pending());
    assert(orient_set(0, 0) == 0);
    reload(0);
    assert(!actual_flip && !actual_mirror && !locked);
    puts("orientation recovery: OK");
}
