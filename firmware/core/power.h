#pragma once
#include <stddef.h>
/* Power manager of the LSC 3225730 battery camera (AV100 build): the wake reason, Wi-Fi through the AIC, the iot0
 * address, battery telemetry and the decision when to deep-sleep. Uses oslink.h; see
 * docs/av100/oslink.md for the measured behaviour.
 *
 * Settings (all optional), /etc/config/openlsc/power, key=value lines:
 *   autosleep=0|1   deep-sleep when nothing keeps the camera awake (default 1)
 *   awake_s=N       how long a power-on or reboot keeps it awake, 30..86400 (default 600)
 *   event_s=N       how long a motion (PIR) wake keeps it awake at least, 10..3600 (default 60)
 * Wi-Fi: /etc/config/openlsc/wifi, lines ssid=... and pass=..., mode 0600 (refused otherwise). Never logged.
 *
 * Control keys (8091 and MQTT): power.wake (timer|pir|power_on|reboot|wifi|0xNN), power.state
 * (starting|connecting|online|no_network|sleeping), power.battery (percent), power.battery_mv, power.battery_state,
 * power.rssi, power.awake_left (seconds until the camera may sleep), power.link (OSLINK counters), power.clock
 * (where the wall clock came from: none|aic|ntp, see timesync.h);
 * SET power.stay_min=N (0..120: stay awake at least N more minutes) and SET power.sleep=1 (sleep now).
 *
 * Reaching a sleeping camera: it is online only a few seconds per timer wake (every ~15 min). The MQTT "Stay awake"
 * entity is therefore a mailbox (mqtt_ha.c F_MAILBOX): Home Assistant publishes it retained, the broker holds it, the
 * camera takes it right after subscribing at its next wake, obeys it once and deletes it (empty retained publish). */

/* main(), before anything that may block: link + heartbeat, wake reason, battery, Wi-Fi in the background.
 * 0, or -1 when the AIC link failed (the camera then runs without power management). */
int  power_init(void);
/* The wake reason (OSL_WAKE_*), -1 unknown. */
int  power_wake(void);
/* Timer wake: no video. Waits for the network, publishes over MQTT (if configured), waits 3 s for a stay request
 * held by the broker (the stay-awake mailbox), and deep-sleeps unless one arrived; then it returns and main() starts
 * the camera. */
void power_timer_wake(void);
/* Starts the thread that keeps the camera awake while it is needed and deep-sleeps after (main(), once the stream
 * is up). */
void power_start_policy(void);

int  power_ctl_get(const char *key, char *out, size_t cap);
int  power_ctl_set(const char *key, const char *val, char *msg, size_t cap);
void power_ctl_list(void (*emit)(void *arg, const char *line), void *arg);
