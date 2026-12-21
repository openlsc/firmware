#include "orient.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

#include "ak_ioctls.h"
#include "isp.h"
#include "md.h"

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_flip, g_mirror, g_ready;
/* Last accepted pair or the sensor's reset defaults after a pipeline reload.
 * The ISP has no readback. A refused write must remain retryable. */
static int g_sent_flip, g_sent_mirror, g_retry;

/* Stock anyka_ipc: Ak_ISP_Set_Flip_Mirror() sends two 32-bit words, flip then mirror, each 0 or 1. */
static int send_locked(void)
{
    int32_t fm[2] = { g_flip, g_mirror };
    md_pause(3000); /* the whole picture turns: that is not movement */
    int rc = isp_tunnel(ISP_INNER_FLIP_MIRROR, fm);
    g_retry = rc != 0;
    if (rc == 0) {
        g_sent_flip = g_flip;
        g_sent_mirror = g_mirror;
    }
    printf("[orient] flip=%d mirror=%d: %s\n", g_flip, g_mirror, rc == 0 ? "applied" : "refused by the ISP");
    return rc == 0 ? 0 : -1;
}

int orient_set(int flip, int mirror)
{
    isp_cfg_lock();
    pthread_mutex_lock(&g_lock);
    g_flip = flip ? 1 : 0;
    g_mirror = mirror ? 1 : 0;
    int rc = 0;
    if (g_ready && (g_retry || g_flip != g_sent_flip || g_mirror != g_sent_mirror)) rc = send_locked();
    pthread_mutex_unlock(&g_lock);
    isp_cfg_unlock();
    return rc;
}

void orient_get(int *flip, int *mirror)
{
    pthread_mutex_lock(&g_lock);
    *flip = g_ready ? g_sent_flip : g_flip;
    *mirror = g_ready ? g_sent_mirror : g_mirror;
    pthread_mutex_unlock(&g_lock);
}

int orient_pending(void)
{
    pthread_mutex_lock(&g_lock);
    int pending = g_retry;
    pthread_mutex_unlock(&g_lock);
    return pending;
}

/* Called with the ISP configuration lock and g_lock held. A successful
 * reload replaces the previous orientation even if the next ioctl fails. */
static int restore_locked(void)
{
#ifdef AK_BOARD_AV100
    /* SC431AI resets to a 180 degree turn. Always program both axes. */
    g_sent_flip = g_sent_mirror = 1;
#else
    g_sent_flip = g_sent_mirror = 0;
    if (!g_flip && !g_mirror) {
        g_retry = 0;
        return 0;
    }
#endif
    return send_locked();
}

void orient_ready(void)
{
    isp_cfg_lock();
    pthread_mutex_lock(&g_lock);
    g_ready = 1;
    (void)restore_locked();
    pthread_mutex_unlock(&g_lock);
    isp_cfg_unlock();
}

int orient_after_mode_switch(void)
{
    pthread_mutex_lock(&g_lock);
    int rc = g_ready ? restore_locked() : 0;
    pthread_mutex_unlock(&g_lock);
    return rc;
}
