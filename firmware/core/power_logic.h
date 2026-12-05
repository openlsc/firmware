/* Pure decisions of the power policy (power.c), kept apart so that host tests can drive them. */
#ifndef POWER_LOGIC_H
#define POWER_LOGIC_H

#include <stdint.h>

/* The way into sleep, from the standby status of this boot ("ready", "off", "error:..."), whether this boot is a
 * wake 0x11 (the AIC lost Wi-Fi in standby) and whether the AIC recovery-reboot limit allows one more.
 * Returns 0 to stay awake (an error a person can still fix over the network), 1 to go on; *aic_reset says
 * whether the AIC is rebooted instead of a plain sleep.
 * A link-lost wake reboots the AIC whatever the standby status: on 2026-12-05 such a boot had error:subscribe, the
 * early "stay awake" return skipped the reboot, Wi-Fi died 2.5 min later and the host stayed up for 7 hours. */
int power_sleep_plan(const char *standby, int link_lost, int reset_allowed, int *aic_reset);

/* Network watch while awake. The host MQTT session is the evidence of a working network ("connected", or "off"
 * when MQTT is not configured, which gives no evidence either way and so never fires); a viewer counts too. */
typedef struct {
    int64_t last_ok_ms;
    int fired;
} netwatch_t;

void netwatch_init(netwatch_t *w, int64_t now_ms);
/* Returns 1 once when nothing showed a network for limit_ms; it can fire again only after the network was back. */
int netwatch_tick(netwatch_t *w, int64_t now_ms, const char *mqtt_state, int viewers, int64_t limit_ms);

#endif
