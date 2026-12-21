#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>

#include "ak_ioctls.h"
#include "isp.h"
#include "ircut.h"
#include "ae.h"
#include "night.h"
#include "night_logic.h"
#include "sensor.h"
#include "orient.h"
#include "md.h"
#include "imgq.h"
#include "video_cfg.h"
#include "leds.h"

/* -------------------------------------------------------------------------
 * Auto day/night mode.
 *
 * The decision itself (when to go to night, when to come back) lives in night_logic.c, a pure state machine with
 * its own host test; this file polls the AE, performs the switches (IR-cut filter, IR LED, frame rate, night /
 * day ISP calibration), owns the live tuning and the 8091 keys. The reasoning is in night_logic.h and in
 * specs/image-day-night-leds.md.
 *
 * Background: observing the stock anyka_ipc (night_mode_check, day_mode_check,
 * driven by ht_night_mode_auto_th) showed a synthetic "EV" computed from the AE state
 * (ak_vpss_get_ev(): roughly gain * exposure) compared with thresholds from _ht_hw_settings.ini [night_mode]:
 *   ps_soft_day_to_night_lum   = 6,300,000  (day->night trigger)
 *   ps_soft_night_to_day_lum   = 2,000,000  (night->day trigger)
 *   ps_soft_day/night_check_frame_num = 10  (consecutive confirming samples)
 *   ps_soft_auto_lock_time_ms  = 60,000     (anti-flap lock after a switch)
 * A stock day/night capture (specs/image-day-night-leds.md) shows the day->night switch happens when the AE is saturated (exposure
 * 16384 x ISP gain 1.5x = 6.29 M in Q8), and the night->day switch also depends on AWB statistics (the
 * "non infrared ratio") which are not decoded here: see night_logic.h for what is done instead.
 *
 * Fresh isp_hook capture confirmed the coordinated switch stock performs: IR-cut solenoid + WB table +
 * AK_ISP_set_frame_rate({15,2284,8,15} day <-> {10,3426,8,10} night) all change together.
 * ------------------------------------------------------------------------- */

/* The frame timings are the sensor's (sensor.h): by day the one of the configured frame rate (video_day_timing()),
 * at night always sensor()->night (GC20C3: {15, 2284, 8} and {10, 3426, 8}). */

#define POLL_US        (NL_POLL_MS * 1000)  /* 100 ms, matches stock's ht_night_mode_auto_th cadence */
#define STALE_POLLS    10                   /* no new AE sample for 1 s (it ticks at 15 Hz): treat as no sample */

static volatile int g_night_running;
static pthread_t    g_night_tid;
static int g_night_tid_started; /* set once pthread_create succeeded */

/* Live-tunable thresholds + manual override, exposed for control.c.
 * Guarded by g_night_lock below (unlike ae.c's g_tuning, which stays
 * lock-free). */
static night_tuning_t g_tuning = {
    .trigger_hw_exp      = 0,  /* the sensor's, filled in at the first use (tuning_init_locked) */
    .gain_pct            = NIGHT_DEF_GAIN_PCT,
    .day_hw_exp          = NIGHT_DEF_DAY_HW_EXP,
    .confirm_samples     = NIGHT_DEF_CONFIRM_SAMPLES,
    .day_confirm_samples = NIGHT_DEF_DAY_CONFIRM,
    .lock_ms             = NIGHT_DEF_LOCK_MS,
    .min_night_ms        = NIGHT_DEF_MIN_NIGHT_MS,
    .probe_ms            = NIGHT_DEF_PROBE_MS,
    .probe_settle_ms     = NIGHT_DEF_PROBE_SETTLE_MS,
    .override            = NIGHT_MODE_AUTO,
};
/* control.c updates g_tuning from a different pthread than night_loop().
 * Protect the multi-field tuning snapshot and use a generation counter so a
 * manual DAY/NIGHT/AUTO change invalidates stale debounce/lock state. */
static pthread_mutex_t g_night_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned        g_mode_generation = 0;
static volatile int g_is_night = 0;  /* current actual state, boot = day */
static char            g_logic_status[256] = "mode=day (monitor not started)";  /* night.logic, under g_night_lock */

/* The default trigger is the sensor's (sensor.h), known once main has detected it, which is before any thread can
 * get here. Under g_night_lock. */
static int g_tuning_init;
static void tuning_init_locked(void)
{
    if (g_tuning_init) return;
    g_tuning.trigger_hw_exp = sensor()->night_trigger_hw_exp;
    g_tuning_init = 1;
}

static unsigned night_get_snapshot(night_tuning_t *out)
{
    unsigned generation;
    pthread_mutex_lock(&g_night_lock);
    tuning_init_locked();
    *out = g_tuning;
    generation = g_mode_generation;
    pthread_mutex_unlock(&g_night_lock);
    return generation;
}

void night_get_tuning(night_tuning_t *out)
{
    (void)night_get_snapshot(out);
}

static volatile int g_persist = 1;  /* control.c clears it for a network SET: RAM only, no flash write */
void night_set_persist(int on) { g_persist = on ? 1 : 0; }

int night_set_tuning(const night_tuning_t *in)
{
    int changed;
    pthread_mutex_lock(&g_night_lock);
    tuning_init_locked();
    changed = g_tuning.override != in->override;
    if (changed)
        ++g_mode_generation;
    g_tuning = *in;
    pthread_mutex_unlock(&g_night_lock);
    /* Saved only when the mode really changed (flash wear), like the picture settings. */
    if (changed && g_persist && night_mode_save(NIGHT_CONF_FILE, in->override) < 0) {
        int e = errno;
        printf("[night] cannot save night.mode (lost at the next reboot): %s\n", strerror(e));
        return e;
    }
    return 0;
}
int  night_is_night(void) { return g_is_night; }

static void set_frame_rate(const sensor_timing_t *ft)
{
    uint32_t frame_rate[4] = { (uint32_t)ft->fps, (uint32_t)ft->vts, (uint32_t)ft->arg, (uint32_t)ft->fps };
    isp_tunnel(ISP_INNER_SET_FRAME_RATE, frame_rate);
    uint32_t sensor_fps[4] = { (uint32_t)ft->fps, 0, 0, (uint32_t)ft->fps };
    isp_tunnel(ISP_INNER_SET_SENSOR_FPS, sensor_fps);

    /* SET_FRAME_RATE appears to reset the exposure attr's dead-band/speed
     * fields (exp_stable_range/exp_hold_range/exp_speed) back to their
     * sensor_isp.conf hardware defaults (4/5/16) — the same narrow/fast
     * values that caused the original bistable AE hunting before that fix.
     * Symptom without this: AE hunts normally after a night<->day switch
     * even though ae.c's tuning is unchanged, because the on-chip values
     * were silently reverted underneath it. Re-apply whatever is currently
     * configured (default or live-tuned via control.c) so it survives the
     * frame-rate reconfiguration. */
    ae_tuning_t t;
    ae_get_tuning(&t);
    ae_set_tuning(&t);
}


/* How long motion detection looks away (md.h): for a whole switch, and for the exposure to settle after the
 * picture changed (a switch finished, a probe ended). */
#define MD_PAUSE_SWITCH_MS 10000
#define MD_PAUSE_SETTLE_MS 8000
static void switch_to_night_locked(void)
{
    md_pause(MD_PAUSE_SWITCH_MS); /* the filter, the LEDs and the ISP reload: none of it is movement */
    ircut_switch(1);
    set_frame_rate(&sensor()->night);
    /* Full night ISP calibration (2026-07-05) — replaces the old
     * isp_set_wb_manual(256,256,256)-only approach. That was a reasonable
     * guess before this was found, but it actively fights the real night
     * subfile's own WB config now: isp_pipeline_init_night() reloads all 24
     * modules (WDR/NR/gamma/CCM/sharpness/WB/etc — a real, separate
     * calibration found concatenated in sensor_isp.conf, not just a WB
     * tweak), so a manual WB override afterward would silently undo part of
     * it. See isp.c's isp_pipeline_init_night() for the full discovery
     * trail. If this subfile isn't present on some other unit/firmware,
     * isp_pipeline_init_night() logs and returns -1 without sending
     * anything — falls back to whatever calibration was already active
     * rather than risk sending garbage. */
    if (isp_pipeline_init_night() != 0) {
        fprintf(stderr, "[night] falling back: night ISP calibration unavailable, "
                        "day calibration + IR-cut/frame-rate switch only\n");
    } else {
        isp_reset_picture_baselines();
        (void)orient_after_mode_switch();
    }
    /* The pipeline reload just re-sent module 0x14 (AE), which includes its
     * own EXPOSURE sub-block — the exact same "reset the dead-band/exp_max
     * fields back to sensor_isp.conf's raw defaults" risk set_frame_rate()'s
     * own comment already documents for SET_FRAME_RATE, now happening AFTER
     * that reapplication instead of before it. Re-apply once more so
     * whatever AE tuning is currently configured survives the full reload,
     * not just the frame-rate call. */
    {
        ae_tuning_t t;
        ae_get_tuning(&t);
        ae_set_tuning(&t);
    }
    imgq_after_mode_switch(1);
    md_pause(MD_PAUSE_SETTLE_MS);
}

static void switch_to_day_locked(void)
{
    md_pause(MD_PAUSE_SWITCH_MS); /* the filter, the LEDs and the ISP reload: none of it is movement */
    ircut_switch(0);
    set_frame_rate(video_day_timing());
    /* Restore the day ISP calibration (see switch_to_night()'s comment) —
     * replaces the old isp_set_wb_manual(460,256,504)-only restore. */
    if (isp_pipeline_init() != 0) {
        fprintf(stderr, "[night] day ISP calibration reload failed\n");
    } else {
        isp_reset_picture_baselines();
        (void)orient_after_mode_switch();
    }
    /* See switch_to_night()'s matching comment — the reload can reset AE
     * dead-band/exp_max fields, re-apply current tuning to be safe. */
    {
        ae_tuning_t t;
        ae_get_tuning(&t);
        ae_set_tuning(&t);
    }
    /* The day reload sent the file's WB block; img.wb=manual puts its own back. */
    imgq_after_mode_switch(0);
    md_pause(MD_PAUSE_SETTLE_MS);
}

/* The whole switch runs under the ISP configuration lock, and g_is_night changes before it is released, so an
 * 8091 img.reload / img.wb / img.dump (isp_cfg_lock) never sees a half-switched ISP or a stale mode. */
static void switch_to_night(void)
{
    isp_cfg_lock();
    switch_to_night_locked();
    g_is_night = 1;
    isp_cfg_unlock();
    ledsys_night(1);
}

#ifdef AK_BOARD_AV100
/* Night light (LSC 3225730: no IR LEDs, a white light, "full colour" night vision). At night the white light comes on
 * while there is motion and stays NIGHT_LIGHT_HOLD_MS after the last of it (motion detection pauses around the
 * switch and drops md.state meanwhile, so the hold bridges the pause). While lit, the picture is the day one: filter
 * in, day ISP calibration, in colour. The night logic skips the samples while lit and NIGHT_LIGHT_SETTLE_MS after,
 * because its own light would read as daylight. */
#define NIGHT_LIGHT_HOLD_MS   30000
#define NIGHT_LIGHT_SETTLE_MS 15000
/* A cap: steady motion (branches, insects the light itself draws) would otherwise keep the light on, and the camera
 * awake, all night on a 1-2 W lamp. At most 2 minutes on, then at least 5 off (motion is still recorded, unlit). */
#define NIGHT_LIGHT_MAX_MS    120000
#define NIGHT_LIGHT_REST_MS   300000
static int     g_lit;
static int64_t g_lit_until, g_lit_settle, g_lit_since, g_lit_rest;

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void reapply_ae(void)
{
    ae_tuning_t t;
    ae_get_tuning(&t);
    ae_set_tuning(&t);
}

/* Under isp_cfg_lock. */
static void night_light_locked(int on)
{
    md_pause(MD_PAUSE_SWITCH_MS); /* the light and the ISP reload: not movement */
    int rc;
    if (on) {
        ircut_set_night_light(1);
        ircut_filter(0);
        rc = isp_pipeline_init();
    } else {
        ircut_set_night_light(0);
        ircut_filter(1);
        rc = isp_pipeline_init_night();
    }
    if (rc == 0) {
        isp_reset_picture_baselines();
        (void)orient_after_mode_switch();
    }
    reapply_ae();
    imgq_after_mode_switch(!on);
    md_pause(MD_PAUSE_SETTLE_MS);
    g_lit = on;
}

/* Called by the monitor every poll. Returns 1 while the night logic must not use the exposure. */
static int night_light_step(void)
{
    int64_t now = mono_ms();
    int allowed = g_is_night && ircut_night_light_allowed();
    if (allowed && md_motion()) g_lit_until = now + NIGHT_LIGHT_HOLD_MS;
    if (g_lit && now - g_lit_since >= NIGHT_LIGHT_MAX_MS) {
        g_lit_rest = now + NIGHT_LIGHT_REST_MS;
        printf("[night] night light on for %d s: resting %d s\n", NIGHT_LIGHT_MAX_MS / 1000, NIGHT_LIGHT_REST_MS / 1000);
    }
    int want = allowed && now < g_lit_until && now >= g_lit_rest;
    if (want != g_lit) {
        if (want) g_lit_since = now;
        isp_cfg_lock();
        night_light_locked(want);
        isp_cfg_unlock();
        g_lit_settle = now + NIGHT_LIGHT_SETTLE_MS;
        printf("[night] night light %s\n", want ? "on (motion): colour picture" : "off: night picture");
    }
    return g_lit || now < g_lit_settle;
}
#endif

static void switch_to_day(void)
{
    isp_cfg_lock();
#ifdef AK_BOARD_AV100
    if (g_lit) { ircut_set_night_light(0); g_lit = 0; } /* the day switch below sets filter and ISP itself */
#endif
    switch_to_day_locked();
    g_is_night = 0;
    isp_cfg_unlock();
    ledsys_night(0);
}

static void publish_status(const nl_state_t *nl, const night_tuning_t *t)
{
    char line[sizeof(g_logic_status)];
    nl_status(nl, t, line, sizeof(line));
    pthread_mutex_lock(&g_night_lock);
    memcpy(g_logic_status, line, sizeof(g_logic_status));
    pthread_mutex_unlock(&g_night_lock);
}

/* The light sensor (night.adc, defined with the 8091 keys below). */
#define ADC_CONFIRM_NIGHT 3   /* polls (100 ms): fast, so a PIR wake in the dark lights up at once */
#define ADC_CONFIRM_DAY   30  /* 3 s */
static int read_adc(int ch);
static int g_adc_dark, g_adc_day;

static void *night_loop(void *arg)
{
#ifdef AK_BOARD_AV100
    int adc_n = 0, adc_d = 0;
#endif
    (void)arg;
    nl_state_t nl;
    unsigned   seen_mode_generation = 0;
    int        have_mode_generation = 0;
    unsigned   n = 0;
    uint32_t   seen_seq = ae_stats_seq();
    unsigned   stale = 0;
    night_tuning_t t;

    printf("[night] auto day/night monitor started (poll=%dms)\n", NL_POLL_MS);
    night_get_snapshot(&t);
    nl_reset(&nl, &t, g_is_night);

    while (g_night_running) {
        usleep(POLL_US);

        unsigned mode_generation = night_get_snapshot(&t);

        if (!have_mode_generation) {
            seen_mode_generation = mode_generation;
            have_mode_generation = 1;
        } else if (mode_generation != seen_mode_generation) {
            seen_mode_generation = mode_generation;
            if (nl.mode == NL_PROBING)
                ircut_ir_led_probe(0);
            nl_reset(&nl, &t, g_is_night);
            publish_status(&nl, &t);
            printf("[night] mode changed -> reset confirm/lock/probe state\n");
        }

        if (t.override == NIGHT_MODE_FORCE_DAY) {
            if (g_is_night)
                switch_to_day();
            continue;
        }

        if (t.override == NIGHT_MODE_FORCE_NIGHT) {
            if (!g_is_night)
                switch_to_night();
#ifdef AK_BOARD_AV100
            night_light_step();
#endif
            continue;
        }

#ifdef AK_BOARD_AV100
        if (night_light_step()) {
            adc_n = adc_d = 0;
            if ((++n % 5) == 0) publish_status(&nl, &t);
            continue;
        }
        /* The light sensor decides when it can be read; the exposure logic below is the fallback. */
        int adc = read_adc(1);
        if (adc >= 0) {
            if (!g_is_night && adc <= g_adc_dark) {
                adc_d = 0;
                if (++adc_n >= ADC_CONFIRM_NIGHT) {
                    printf("[night] switching to NIGHT mode: light sensor %d (<= %d)\n", adc, g_adc_dark);
                    switch_to_night();
                    adc_n = 0;
                    nl_reset(&nl, &t, g_is_night);
                }
            } else if (g_is_night && adc >= g_adc_day) {
                adc_n = 0;
                if (++adc_d >= ADC_CONFIRM_DAY) {
                    printf("[night] switching to DAY mode: light sensor %d (>= %d)\n", adc, g_adc_day);
                    switch_to_day();
                    adc_d = 0;
                    nl_reset(&nl, &t, g_is_night);
                }
            } else {
                adc_n = adc_d = 0;
            }
            if ((++n % 5) == 0) publish_status(&nl, &t);
            continue;
        }
#endif

        nl_sample_t s;
        nl_limits_t lim;
        int         have = 0, lum = 0;
        have = ae_get_last_stats(&lum, &s.hw_exp, &s.sgain, &s.isp) == 0;
        /* A sample that stopped being refreshed (AE frozen by ae.enabled=0, ioctl failing) says nothing about the
         * light: in particular a probe must not end as "lit room" on the last IR lit value. */
        uint32_t seq = ae_stats_seq();
        if (seq != seen_seq) { seen_seq = seq; stale = 0; }
        else if (stale < STALE_POLLS) stale++;
        if (stale >= STALE_POLLS) have = 0;
        s.lum = lum;
        ae_get_limits(&lim.sgain_max, &lim.isp_max);

        char        why[sizeof(nl.last)];
        nl_action_t act = nl_step(&nl, &t, have ? &s : NULL, &lim, ircut_ir_led_allowed(), why, sizeof(why));

        switch (act) {
        case NL_GO_NIGHT:
            printf("[night] switching to NIGHT mode: %s\n", why);
            switch_to_night();
            printf("[night] transition complete -> state=night lock=%dms\n", t.lock_ms);
            break;
        case NL_GO_DAY:
            printf("[night] switching to DAY mode: %s\n", why);
            switch_to_day();
            printf("[night] transition complete -> state=day lock=%dms\n", t.lock_ms);
            break;
        case NL_PROBE_START:
            printf("[night] ambient light probe: %s\n", why);
            md_pause(2 * t.probe_settle_ms + MD_PAUSE_SETTLE_MS); /* dark for the probe, then IR back on */
            ircut_ir_led_probe(1);
            break;
        case NL_PROBE_END:
            printf("[night] %s\n", why);
            ircut_ir_led_probe(0);
            md_pause(MD_PAUSE_SETTLE_MS);
            break;
        default:
            break;
        }
        if (act != NL_NONE || (++n % 5) == 0)
            publish_status(&nl, &t);
    }

    if (nl.mode == NL_PROBING)
        ircut_ir_led_probe(0);
    printf("[night] auto day/night monitor stopped\n");
    return NULL;
}

int night_start(void)
{
    /* Saved manual mode, applied before the monitor thread exists so its first decision already honours it
     * (a forced mode never flips at boot). Skipped if a SET already changed the mode. */
    night_override_t saved;
    pthread_mutex_lock(&g_night_lock);
    tuning_init_locked();
    if (g_mode_generation == 0 && night_mode_load(NIGHT_CONF_FILE, &saved)) {
        g_tuning.override = saved;
        printf("[night] saved mode: %s\n", saved == NIGHT_MODE_FORCE_DAY ? "day" : "night");
    }
    pthread_mutex_unlock(&g_night_lock);
    g_night_running = 1;
    if (pthread_create(&g_night_tid, NULL, night_loop, NULL) != 0) {
        perror("[night] pthread_create");
        g_night_running = 0;
        return -1;
    }
    g_night_tid_started = 1;
    return 0;
}

void night_stop(void)
{
    g_night_running = 0;
    if (!g_night_tid_started) return; /* start failed or never ran (error path before it): nothing to join */
    pthread_join(g_night_tid, NULL);
    g_night_tid_started = 0;
}

/* ---- 8091 keys (see night.h) ---- */

static int is_ours(const char *key)
{
    static const char *const keys[] = { "night.gain_pct", "night.day_confirm_samples", "night.min_night_ms",
                                        "night.probe_ms", "night.probe_settle_ms", "night.ae", "night.logic",
                                        "night.adc", "night.adc_dark", "night.adc_day" };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (!strcmp(key, keys[i])) return 1;
    return 0;
}

/* night.adc: the light sensor stock reads to decide day and night (app_boot's night_mode_adc / daynight_adc_diff,
 * "BLACK night(adc=...), force light" on a PIR wake): /sys/bus/iio/devices/iio:device0/in_voltage1_raw. Read live, for
 * calibration; the other channels are listed too, in case the board wires it elsewhere. -1: not readable. */
static int read_adc(int ch)
{
    char path[64], buf[16];
    snprintf(path, sizeof(path), "/sys/bus/iio/devices/iio:device0/in_voltage%d_raw", ch);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    return atoi(buf);
}

/* Day and night from the light sensor, as stock does: night at or below g_adc_dark, day at or above g_adc_day (the gap
 * keeps dusk from flapping). 2026-12-04: 0 in the dark, 172 with our own white light on, which is why the reading is
 * ignored while the night light is lit and for a while after (night_light_step). Not saved: tune over 8091 for now.
 * The exposure logic below stays as the fallback when the sensor cannot be read. */
static int g_adc_dark = 5, g_adc_day = 30;

static void q8(char *out, size_t cap, uint32_t v)
{
    snprintf(out, cap, "%u.%02ux", v / 256u, (v % 256u) * 100u / 256u);
}

int night_ctl_get(const char *key, char *out, size_t cap)
{
    if (!is_ours(key)) return -1;
    night_tuning_t t;
    night_get_snapshot(&t);
    if (!strcmp(key, "night.gain_pct"))                 snprintf(out, cap, "night.gain_pct=%u", t.gain_pct);
    else if (!strcmp(key, "night.day_confirm_samples")) snprintf(out, cap, "night.day_confirm_samples=%d", t.day_confirm_samples);
    else if (!strcmp(key, "night.min_night_ms"))        snprintf(out, cap, "night.min_night_ms=%d", t.min_night_ms);
    else if (!strcmp(key, "night.probe_ms"))            snprintf(out, cap, "night.probe_ms=%d", t.probe_ms);
    else if (!strcmp(key, "night.probe_settle_ms"))     snprintf(out, cap, "night.probe_settle_ms=%d", t.probe_settle_ms);
    else if (!strcmp(key, "night.adc_dark")) snprintf(out, cap, "night.adc_dark=%d", g_adc_dark);
    else if (!strcmp(key, "night.adc_day"))  snprintf(out, cap, "night.adc_day=%d", g_adc_day);
    else if (!strcmp(key, "night.adc"))
        snprintf(out, cap, "night.adc=%d (ch0=%d ch2=%d ch3=%d, read-only)", read_adc(1), read_adc(0), read_adc(2), read_adc(3));
    else if (!strcmp(key, "night.logic")) {
        pthread_mutex_lock(&g_night_lock);
        snprintf(out, cap, "night.logic=%s (read-only)", g_logic_status);
        pthread_mutex_unlock(&g_night_lock);
    } else {
        /* night.ae: what the decision sees, live */
        int lum;
        nl_sample_t s;
        nl_limits_t lim;
        char sg[16], ip[16], ms[16], mi[16];
        ae_get_limits(&lim.sgain_max, &lim.isp_max);
        q8(ms, sizeof(ms), lim.sgain_max);
        q8(mi, sizeof(mi), lim.isp_max);
        if (ae_get_last_stats(&lum, &s.hw_exp, &s.sgain, &s.isp) != 0) {
            snprintf(out, cap, "night.ae=no AE sample yet max_sgain=%s max_isp=%s (read-only)", ms, mi);
        } else {
            s.lum = lum;
            q8(sg, sizeof(sg), s.sgain);
            q8(ip, sizeof(ip), s.isp);
            snprintf(out, cap, "night.ae=lum=%d hw_exp=%u sgain=%s isp=%s max_sgain=%s max_isp=%s saturated=%d "
                               "(read-only)", lum, s.hw_exp, sg, ip, ms, mi, nl_saturated(&t, &s, &lim));
        }
    }
    return 0;
}

void night_ctl_list(void (*emit)(void *arg, const char *line), void *arg)
{
    static const char *const keys[] = { "night.gain_pct", "night.day_confirm_samples", "night.min_night_ms",
                                        "night.probe_ms", "night.probe_settle_ms", "night.ae", "night.logic",
                                        "night.adc", "night.adc_dark", "night.adc_day" };
    char line[320];
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (night_ctl_get(keys[i], line, sizeof(line)) == 0) emit(arg, line);
}

static int parse_range(const char *val, long lo, long hi, long *out)
{
    char *end = NULL;
    long v = strtol(val, &end, 10);
    if (val[0] == '\0' || !end || *end != '\0' || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

int night_ctl_set(const char *key, const char *val, char *msg, size_t cap)
{
    if (!is_ours(key)) return -1;
    if (!strcmp(key, "night.ae") || !strcmp(key, "night.logic") || !strcmp(key, "night.adc")) {
        snprintf(msg, cap, "ERR %s is read-only", key);
        return 1;
    }
    if (!strcmp(key, "night.adc_dark") || !strcmp(key, "night.adc_day")) {
        long a;
        if (parse_range(val, 0, 4095, &a) != 0) {
            snprintf(msg, cap, "ERR invalid %s value %s (want an integer in [0,4095])", key, val);
            return 1;
        }
        if (!strcmp(key, "night.adc_dark")) g_adc_dark = (int)a;
        else g_adc_day = (int)a;
        snprintf(msg, cap, "OK %s=%ld", key, a);
        return 0;
    }
    long lo = 0, hi = 0;
    if (!strcmp(key, "night.gain_pct"))                 { lo = 1;    hi = 100; }
    else if (!strcmp(key, "night.day_confirm_samples")) { lo = 1;    hi = 36000; }
    else if (!strcmp(key, "night.min_night_ms"))        { lo = 0;    hi = 86400000; }
    else if (!strcmp(key, "night.probe_ms"))            { lo = 10000; hi = 86400000; }
    else                                                { lo = 500;  hi = 60000; }  /* night.probe_settle_ms */
    long v;
    if (parse_range(val, lo, hi, &v) != 0) {
        snprintf(msg, cap, "ERR invalid %s value %s (want an integer in [%ld,%ld])", key, val, lo, hi);
        return 1;
    }
    night_tuning_t t;
    night_get_snapshot(&t);
    if (!strcmp(key, "night.gain_pct"))                 t.gain_pct = (uint32_t)v;
    else if (!strcmp(key, "night.day_confirm_samples")) t.day_confirm_samples = (int)v;
    else if (!strcmp(key, "night.min_night_ms"))        t.min_night_ms = (int)v;
    else if (!strcmp(key, "night.probe_ms"))            t.probe_ms = (int)v;
    else                                                t.probe_settle_ms = (int)v;
    night_set_tuning(&t);
    snprintf(msg, cap, "OK %s=%ld", key, v);
    return 0;
}
