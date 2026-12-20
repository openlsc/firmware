#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "aic_mqtt.h"
#include "oslink.h"

#ifdef __linux__
/* Exercise the real transition without starting the network or policy threads. The stock app_boot is looked for
 * at a path of the test's own (created for the stock case, absent for the flashed image). */
static char test_app_boot[512] = "/nonexistent/app_boot";
#define APP_BOOT_PATH test_app_boot
#include "power.c"
static int ptz_busy, ptz_reserved, ptz_drains;
int ptz_prepare_sleep(int drain)
{
    assert(!ptz_reserved);
    if (ptz_busy && !drain) return 0;
    if (ptz_busy) ptz_drains++;
    ptz_busy = 0;
    ptz_reserved = 1;
    return 1;
}
void ptz_cancel_sleep(void) { assert(ptz_reserved); ptz_reserved = 0; }
static int standby_calls, deep_calls, stopped, flushed, flushed_sleeping, disconnects;
int osl_aic_mqtt_disconnect(void) { ++disconnects; return 0; }
int osl_mqtt_standby(void) { ++standby_calls; return -1; }
int osl_deep_sleep(void) { ++deep_calls; return 0; }
static int aic_reboots;
int osl_aic_reboot(void) { ++aic_reboots; return 0; }
int cfg_write_atomic(const char *path, const char *data, size_t len) { (void)path; (void)data; (void)len; return 0; }
void mqtt_svc_stop(void) { ++stopped; }
void mqtt_svc_flush(unsigned ms) { (void)ms; ++flushed; flushed_sleeping += !standby_calls && !strcmp(g_state, "sleeping"); }
static int ota_running, guards_cleared;
int ota_busy(void) { return ota_running; }
void audio_out_clear_guard(void) { ++guards_cleared; }
void ledsys_before_sleep(void) { assert(ptz_reserved); }
static int rec_closes;
void rec_close_sync(int timeout_ms) { (void)timeout_ms; ++rec_closes; }
int  rec_busy(void) { return 0; }
int  rec_pending(void) { return 0; }
#endif

static int calls, fail_at;
int osl_aic_mqtt_connect(const char *host, uint16_t port, const char *client_id,
                         const char *username, const char *password, uint16_t keepalive)
{
    assert(++calls == 1);
    assert(!strcmp(host, "192.0.2.1") && port == 1883 && keepalive == 45);
    assert(!strcmp(client_id, "client") && !strcmp(username, "account") && !strcmp(password, "secret"));
    return fail_at == 1 ? -1 : 0;
}

int osl_aic_mqtt_subscribe(const char *topic)
{
    assert(++calls == 2 && !strcmp(topic, "account/wake"));
    return fail_at == 2 ? -1 : 0;
}

static void populate(const char *path, const char *text, mode_t mode)
{
    FILE *f = fopen(path, "w");
    assert(f && fputs(text, f) >= 0 && fclose(f) == 0);
    assert(chmod(path, mode) == 0);
}

static void wiped(const aic_mqtt_cfg_t *cfg)
{
    const unsigned char *bytes = (const unsigned char *)cfg;
    for (size_t n = 0; n < sizeof *cfg; ++n) assert(!bytes[n]);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *path = argv[1];
    const char valid[] = "192.0.2.1\r\n1883\r\nclient\r\naccount\r\nsecret";
    aic_mqtt_cfg_t cfg;
    assert(aic_mqtt_load(path, &cfg) == -1 && errno == ENOENT);
    populate(path, valid, 0600);
    assert(!aic_mqtt_load(path, &cfg));
    for (fail_at = 0; fail_at <= 2; ++fail_at) {
        calls = 0;
        assert(aic_mqtt_start(&cfg) == -fail_at);
        assert(calls == (fail_at == 1 ? 1 : 2));
    }
    aic_mqtt_wipe(&cfg);
    wiped(&cfg);
    const char *invalid[] = {
        "broker\n1883\nclient\naccount\nsecret", "192.0.2.1\n0\nclient\naccount\nsecret",
        "192.0.2.1\n65536\nclient\naccount\nsecret", "192.0.2.1\n1883\nclient\naccount\n",
        "192.0.2.1\n1883\nclient\naccount\ns\xff", "192.0.2.1\n1883\nclient\naccount\nsecret\nextra",
        "192.0.2.1\n1883\nclient\naccount\n0123456789012345678901234567890123456789012345678901234567890123456789",
    };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        populate(path, invalid[i], 0600);
        assert(aic_mqtt_load(path, &cfg) == -1 && errno == EINVAL);
        wiped(&cfg);
    }
    populate(path, valid, 0640);
    assert(aic_mqtt_load(path, &cfg) == -1 && errno == EINVAL);
    wiped(&cfg);
#ifdef __linux__
    const char *errors[] = {"error:config", "error:subscribe", "error:sleep"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; ++i) {
        g_standby = errors[i];
        go_to_sleep("requested", 1);
        assert(!standby_calls && !deep_calls && !stopped && !flushed);
    }
    assert(!guards_cleared);
    /* no network: an AIC reboot (its Wi-Fi can stay dead otherwise), then the deep sleep if the AIC did not cut the
     * power; never an endless wait that drains the battery */
    g_standby = "error:connect";
    go_to_sleep("nothing keeps the camera awake", 0);
    assert(!standby_calls && !disconnects && deep_calls == 1 && stopped == 1 && !flushed && guards_cleared == 1);
    assert(aic_reboots == 1 && !ptz_reserved);
    deep_calls = stopped = guards_cleared = 0;
    /* a firmware update holds the camera awake whatever asks for sleep */
    g_standby = "ready";
    g_wake = OSL_WAKE_WIFI;
    ota_running = 1;
    go_to_sleep("idle", 0);
    assert(!standby_calls && !disconnects && !deep_calls && !stopped && !flushed && !guards_cleared);
    ota_running = 0;
    /* on stock (app_boot present, it starts BLE at every host boot), an AIC that has not booted since standby (a
     * Wi-Fi wake) must not enter standby again: deep sleep instead */
    snprintf(test_app_boot, sizeof test_app_boot, "%s.app_boot", path);
    populate(test_app_boot, "", 0600);
    go_to_sleep("idle", 0);
    assert(!standby_calls && disconnects == 1 && deep_calls == 1 && stopped == 1 && !flushed);
    assert(guards_cleared == 1);     /* the speaker crash guard is cleared before the power cut */
    assert(!strcmp(g_standby, "ready"));
    deep_calls = stopped = 0;
    /* every wake that boots the AIC may use standby */
    const int fresh[] = {OSL_WAKE_TIMER, OSL_WAKE_PIR, OSL_WAKE_POWER_ON, 0};
    for (size_t i = 0; i < sizeof fresh / sizeof *fresh; ++i) assert(aic_fresh(fresh[i]));
    assert(!aic_fresh(OSL_WAKE_WIFI) && !aic_fresh(0x81) && !aic_fresh(-1));
    g_wake = OSL_WAKE_TIMER;
    /* An automatic attempt while moving has no shutdown side effects.
     * An explicit request waits for the worker and releases it on standby failure. */
    ptz_busy = 1;
    go_to_sleep("idle", 0);
    assert(!ptz_reserved && ptz_busy && !standby_calls && !flushed && guards_cleared == 1);
    go_to_sleep("requested", 1);
    assert(!ptz_reserved && !ptz_busy && ptz_drains == 1);
    go_to_sleep("idle", 0);
    assert(standby_calls == 1 && disconnects == 1 && !deep_calls && !stopped);
    /* "sleeping" is published before the standby request, on the session a failed request leaves running */
    assert(flushed == 1 && flushed_sleeping == 1);
    assert(!strcmp(g_state, "online") && !strcmp(g_standby, "error:sleep"));
    /* the flashed image has no app_boot: nothing spoils the next standby, so a Wi-Fi wake uses standby too, with no
     * AIC reboot (that reboot let the AIC sleep on its timer, unreachable over MQTT) */
    assert(unlink(test_app_boot) == 0);
    standby_calls = disconnects = deep_calls = stopped = flushed = flushed_sleeping = 0;
    g_standby = "ready";
    g_wake = OSL_WAKE_WIFI;
    go_to_sleep("idle", 0);
    assert(standby_calls == 1 && !disconnects && !deep_calls && !stopped && flushed == 1 && flushed_sleeping == 1);
#endif
    puts("AIC MQTT tests passed");
}
