/* Host test of firmware/core/sensor.c: detection from /proc/modules, and the profile table's rules (every sensor offers
 * the default frame rate first, rates within the video settings' bounds, the build-check marker lists exactly the
 * detectable modules). tests/sensor_test.sh builds it for AV130 and AV100. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ak_rtsp.h"
#include "sensor.h"
#include "video_cfg.h"

static int g_fail, g_pass;
#define CHECK(cond, what) do { if (cond) { g_pass++; } else { g_fail++; printf("FAIL: %s (%s:%d)\n", what, __FILE__, __LINE__); } } while (0)

static void modules(const char *text)
{
    FILE *f = fopen(SENSOR_MODULES_PATH, "w");
    if (!f) { perror(SENSOR_MODULES_PATH); exit(2); }
    fputs(text, f);
    fclose(f);
}

static void test_table(void)
{
    int n = 0;
    const sensor_profile_t *t = sensor_table_for_test(&n);
    CHECK(n >= 1, "at least one sensor");
    char want[256] = "OPENLSC_SENSORS=";
    int first = 1;
    for (int i = 0; i < n; i++) {
        const sensor_profile_t *s = &t[i];
        char what[128];
        snprintf(what, sizeof(what), "%s: size, level, blocks, bitrate, trigger", s->name);
        CHECK(s->name && *s->name && s->width > 0 && s->height > 0 && s->width % 16 == 0 && s->height % 8 == 0 &&
              (s->h264_level == 40 || s->h264_level == 41 || s->h264_level == 50 || s->h264_level == 51) &&
              s->main_block_num > 0 && s->kbps_default >= VIDEO_KBPS_MIN && s->kbps_default <= VIDEO_KBPS_MAX &&
              s->night_trigger_hw_exp > 0 && s->night_trigger_hw_exp <= 16384 && (s->upside_down == 0 || s->upside_down == 1),
              what);
        snprintf(what, sizeof(what), "%s: the default frame rate (ENC_FPS) is its first day rate", s->name);
        CHECK(s->day[0].fps == ENC_FPS, what);
        for (int j = 0; j < SENSOR_MAX_DAY_RATES; j++) {
            const sensor_timing_t *d = &s->day[j];
            if (!d->fps) continue;
            snprintf(what, sizeof(what), "%s: day %d fps within %d..%d, VTS > 0, rate unique", s->name, d->fps,
                     VIDEO_FPS_LOW, VIDEO_FPS_HIGH);
            int dup = 0;
            for (int k = 0; k < j; k++) dup |= s->day[k].fps == d->fps;
            CHECK(d->fps >= VIDEO_FPS_LOW && d->fps <= VIDEO_FPS_HIGH && d->vts > 0 && !dup, what);
        }
        snprintf(what, sizeof(what), "%s: night timing", s->name);
        CHECK(s->night.fps >= VIDEO_FPS_LOW && s->night.fps <= VIDEO_FPS_HIGH && s->night.vts > 0, what);
        if (s->module) {
            snprintf(what, sizeof(what), "%s: module name sensor_<name>", s->name);
            CHECK(!strncmp(s->module, "sensor_", 7) && !strchr(s->module, ' '), what);
            if (!first) strcat(want, " ");
            strcat(want, s->module);
            first = 0;
        }
    }
    CHECK(!strcmp(sensor_marker_for_test(), want), "the build-check marker lists exactly the detectable modules (SENSOR_MODULES)");
}

static void test_frame_rates(void)
{
    sensor_reset_for_test();
    video_cfg_reset_for_test();
    CHECK(video_cfg_fps_ok(ENC_FPS), "the default frame rate is allowed");
    CHECK(!video_cfg_fps_ok(30) && !video_cfg_fps_ok(0) && !video_cfg_fps_ok(12), "30, 0 and 12 fps are not");
    CHECK(sensor_day_timing(12) == NULL, "no timing for a rate the sensor does not offer");
    CHECK(video_day_timing() == &sensor()->day[0], "the active day timing is the default one");
}

#ifdef AK_BOARD_AV100
static void test_board(void)
{
    sensor_reset_for_test();
    modules("");
    CHECK(sensor_detect() == 0 && !strcmp(sensor()->name, "SC431AI"), "AV100: one sensor, nothing to detect");
    CHECK(sensor()->width == 2560 && sensor()->height == 1440 && sensor()->h264_level == 50 && sensor()->main_block_num == 3,
          "AV100: 2560x1440, level 5.0, 3 blocks (as before the sensor table)");
    CHECK(sensor()->kbps_default == 2048 && sensor()->night_trigger_hw_exp == 12000, "AV100: 2048 kbit/s, trigger 12000");
}
#else
static void test_board(void)
{
    sensor_reset_for_test();
    CHECK(!strcmp(sensor()->name, "GC20C3"), "before detection: the board default, GC20C3");
    CHECK(sensor()->width == 1920 && sensor()->height == 1080 && sensor()->h264_level == 40 && sensor()->main_block_num == 4,
          "GC20C3: 1920x1080, level 4.0, 4 blocks (as before the sensor table)");
    CHECK(sensor_frame_bytes() == 3110400 && sensor_frame_buf_size() == 3112960, "GC20C3: frame 3110400, buffer 3112960");
    CHECK(sensor()->kbps_default == 1536 && sensor()->night_trigger_hw_exp == 15500 && !sensor()->upside_down,
          "GC20C3: 1536 kbit/s, trigger 15500, not upside down");
    const sensor_timing_t *d15 = sensor_day_timing(15), *d10 = sensor_day_timing(10);
    CHECK(d15 && d15->vts == 2284 && d15->arg == 8 && d10 && d10->vts == 3426 && sensor_day_timing(20)->vts == 1713 &&
          sensor_day_timing(25)->vts == 1370, "GC20C3 day timings: 34260 / fps, third word 8");
    CHECK(sensor()->night.fps == 10 && sensor()->night.vts == 3426 && sensor()->night.arg == 8, "GC20C3 night {10, 3426, 8}");

    modules("ak_venc_bridge 16384 0 - Live 0xbf0a0000\nsensor_gc20c3 20480 0 - Live 0xbf000000\nak_isp 1 0 - Live 0\n");
    CHECK(sensor_detect() == 0 && !strcmp(sensor()->name, "GC20C3"), "sensor_gc20c3 loaded: GC20C3");

    /* LSC 3225728 (openlsc/firmware#2, #3) */
    sensor_reset_for_test();
    modules("ak_isp 1 0 - Live 0\nsensor_sc3332 20480 0 - Live 0xbf000000\n");
    CHECK(sensor_detect() == 0 && !strcmp(sensor()->name, "SC3332"), "sensor_sc3332 loaded: SC3332");
    CHECK(sensor()->width == 2304 && sensor()->height == 1296 && sensor()->h264_level == 40 && sensor()->main_block_num == 4,
          "SC3332: 2304x1296, level 4.0, 4 blocks");
    CHECK(sensor_frame_bytes() == 4478976 && sensor_frame_buf_size() == 4481024, "SC3332: frame 4478976, buffer 4481024");
    CHECK(sensor()->kbps_default == 1536 && sensor()->night_trigger_hw_exp == 7900 && sensor()->upside_down,
          "SC3332: 1536 kbit/s, trigger 7900, upside down");
    d15 = sensor_day_timing(15);
    d10 = sensor_day_timing(10);
    CHECK(d15 && d15->vts == 2266 && d15->arg == 12 && d10 && d10->vts == 3400 && d10->arg == 12,
          "SC3332 day timings: 34000 / fps, third word 12");
    CHECK(video_cfg_fps_ok(10) && video_cfg_fps_ok(15) && !video_cfg_fps_ok(20) && !video_cfg_fps_ok(25),
          "SC3332: 10 and 15 fps only");
    CHECK(sensor()->night.fps == 10 && sensor()->night.vts == 3400 && sensor()->night.arg == 4, "SC3332 night {10, 3400, 4}");
    video_cfg_t c;
    video_cfg_defaults(&c);
    CHECK(c.flip == 1 && c.mirror == 1 && c.bitrate == 1536 && c.fps == 15, "SC3332: turned by 180 degrees by default");

    sensor_reset_for_test();
    video_cfg_defaults(&c);
    CHECK(c.flip == 0 && c.mirror == 0 && video_cfg_fps_ok(25), "GC20C3 again: not turned, 25 fps allowed");
    modules("ak_isp 1 0 - Live 0\nsensor_ov9999 20480 0 - Live 0xbf000000\n");
    CHECK(sensor_detect() == -1 && !strcmp(sensor()->name, "GC20C3"), "an unknown sensor module: refused, board default kept");
    modules("ak_isp 1 0 - Live 0\n");
    CHECK(sensor_detect() == -1, "no sensor module at all: refused");
    modules("sensor_gc20c3x 1 0 - Live 0\nxsensor_gc20c3 1 0 - Live 0\n");
    CHECK(sensor_detect() == -1, "only an exact module name matches");
    remove(SENSOR_MODULES_PATH);
    CHECK(sensor_detect() == -1, "an unreadable module list: refused");
}
#endif

int main(void)
{
    test_table();
    test_frame_rates();
    test_board();
    printf("sensor_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
