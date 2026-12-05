#include <stdio.h>
#include <pthread.h>

#include <string.h>
#include <unistd.h>
#include <stdint.h>

#include "leds.h"
#include "ircut.h"
#ifdef AK_BOARD_AV100
#include "oslink.h"
#endif

/* Process-wide LED policy used by main.c, control.c and rtsp.c: the engine
 * of leds.c on the camera's real paths, with night.ir_led applied through
 * ircut.c. Kept apart from leds.c so the host test of the engine links
 * without the GPIO code. */

static void ir_hook(void *user, int allowed)
{
    (void)user;
    ircut_set_ir_led_allowed(allowed);
}

#ifdef AK_BOARD_AV100
/* The blue front LED belongs to the AIC. Its firmware (led task, 0x08018b24 sets the mode) maps "set event" 0x30
 * values to LED modes: 0x09 = mode 0x65, blink about once a second until told otherwise; 0x10 = mode 0, dark.
 * (0x16, stock's "work led on", only blinks for a few seconds; 0x05/0x08 blink fast.) There is no steady on. */
static int aic_led_write(void *user, int blink)
{
    (void)user;
    uint8_t ev = blink ? 0x09 : 0x10;
    return osl_send(0x30, &ev, 1);
}
#endif

static leds_t        g_leds;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

/* The control thread starts before main() reaches ledsys_start(): the first
 * caller of either initialises the instance. */
static void init_once(void)
{
    static const leds_cfg_t cfg = {
        "/sys/class/leds/state_led", "/etc/config/openlsc", "wlan0", "/sys/class/net", 0
    };
#ifdef AK_BOARD_AV100
    static const leds_ops_t ops = { NULL, ir_hook, NULL, aic_led_write };
#else
    static const leds_ops_t ops = { NULL, ir_hook, NULL, NULL };
#endif
    leds_init(&g_leds, &ops, &cfg);
}

static leds_t *single(void)
{
    pthread_once(&g_once, init_once);
    return &g_leds;
}

int ledsys_start(void)
{
    leds_t *l = single();
    int had = leds_load_config(l);
    leds_apply(l);
    printf("[leds] status=%s night.ir_led=%s (%s)\n", leds_status_name(leds_get_status(l)),
           leds_ir_name(leds_get_ir(l)), had ? "saved settings" : "defaults");
    if (leds_thread_start(l) < 0) {
        printf("[leds] cannot start the LED thread\n");
        return -1;
    }
    return 0;
}

void ledsys_stop(void)
{
    leds_thread_stop(single());
}

void ledsys_boot_done(void) { leds_set_ready(single(), 1); }

void ledsys_before_sleep(void)
{
    leds_thread_stop(single());
#ifdef AK_BOARD_AV100
    aic_led_write(NULL, 0);
#endif
}

void ledsys_stream_delta(int delta) { leds_client_delta(single(), delta); }
void ledsys_night(int night) { leds_set_night(single(), night); }

int ledsys_ctl_get(const char *key, char *out, size_t cap)
{
#ifdef AK_BOARD_AV100
    if (!strcmp(key, "led.flood")) {
        snprintf(out, cap, "led.flood=%s", ircut_flood() ? "on" : "off");
        return 0;
    }
#endif
    return leds_ctl_get(single(), key, out, cap);
}

int ledsys_ctl_set(const char *key, const char *val, char *msg, size_t cap)
{
#ifdef AK_BOARD_AV100
    if (!strcmp(key, "led.flood")) {
        int on = !strcmp(val, "on") || !strcmp(val, "1");
        if (!on && strcmp(val, "off") && strcmp(val, "0")) {
            snprintf(msg, cap, "ERR led.flood want on|off");
            return 1;
        }
        ircut_set_flood(on);
        snprintf(msg, cap, "OK led.flood=%s", on ? "on" : "off");
        return 0;
    }
    if (!strcmp(key, "led.debug_osl")) {
        /* Bench key for finding the AIC's LED commands: "CC [BB ...]" in hex sends command CC with the bytes. */
        unsigned v[9];
        int n = sscanf(val, "%x %x %x %x %x %x %x %x %x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]);
        if (n < 1 || v[0] > 0xff) { snprintf(msg, cap, "ERR led.debug_osl want CC [BB ...] in hex"); return 1; }
        uint8_t data[8];
        for (int i = 1; i < n; i++) data[i - 1] = (uint8_t)v[i];
        int r = osl_send((uint8_t)v[0], data, (size_t)(n - 1));
        snprintf(msg, cap, r == 0 ? "OK led.debug_osl=%s" : "ERR led.debug_osl send failed (%s)", val);
        return r == 0 ? 0 : 1;
    }
    if (!strcmp(key, "led.debug_gpio")) {
        /* Bench key: "N V" exports GPIO N, makes it an output and sets it to V (0 or 1). */
        int g, lv;
        if (sscanf(val, "%d %d", &g, &lv) != 2 || g < 0 || g > 127 || (lv != 0 && lv != 1)) {
            snprintf(msg, cap, "ERR led.debug_gpio want N 0|1");
            return 1;
        }
        char path[64], num[8];
        snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d/value", g);
        if (access(path, F_OK) != 0) {
            snprintf(num, sizeof(num), "%d", g);
            FILE *f = fopen("/sys/class/gpio/export", "w");
            if (f) { fputs(num, f); fclose(f); }
            usleep(10000);
        }
        snprintf(path, sizeof(path), "/sys/class/gpio/gpio%d/direction", g);
        FILE *f = fopen(path, "w");
        if (!f) { snprintf(msg, cap, "ERR led.debug_gpio cannot use GPIO %d", g); return 1; }
        fputs(lv ? "high" : "low", f);
        fclose(f);
        snprintf(msg, cap, "OK led.debug_gpio=%d %d", g, lv);
        return 0;
    }
#endif
    return leds_ctl_set(single(), key, val, msg, cap);
}

void ledsys_ctl_list(void (*emit)(void *arg, const char *line), void *arg)
{
    leds_ctl_list(single(), emit, arg);
#ifdef AK_BOARD_AV100
    emit(arg, ircut_flood() ? "led.flood=on" : "led.flood=off");
#endif
}
