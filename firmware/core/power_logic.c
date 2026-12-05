#include "power_logic.h"

#include <string.h>

int power_sleep_plan(const char *standby, int link_lost, int reset_allowed, int *aic_reset)
{
    *aic_reset = 0;
    if (!standby) return 0;                          /* network setup not finished */
    int no_network = !strcmp(standby, "error:connect");
    if ((no_network || link_lost) && reset_allowed) {
        *aic_reset = 1;
        return 1;
    }
    /* No network must not keep the host awake: nobody can reach it (2026-12-03: 80 minutes of battery). A deep
     * sleep costs the least and its timer wake is the retry. Other errors keep the camera reachable to fix them. */
    if (!strncmp(standby, "error:", 6) && !no_network) return 0;
    return 1;
}

void netwatch_init(netwatch_t *w, int64_t now_ms)
{
    w->last_ok_ms = now_ms;
    w->fired = 0;
}

int netwatch_tick(netwatch_t *w, int64_t now_ms, const char *mqtt_state, int viewers, int64_t limit_ms)
{
    if (viewers > 0 || !strcmp(mqtt_state, "connected") || !strcmp(mqtt_state, "off")) {
        w->last_ok_ms = now_ms;
        w->fired = 0;
        return 0;
    }
    if (w->fired || now_ms - w->last_ok_ms < limit_ms) return 0;
    w->fired = 1;
    return 1;
}
