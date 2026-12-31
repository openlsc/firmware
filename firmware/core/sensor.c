/* See sensor.h. */
#include "sensor.h"

#include <stdio.h>
#include <string.h>

#ifdef AK_BOARD_AV100
/* LSC 3225730: SC431AI, 2560x1440 MIPI (stock tuning 216-15fps-mo.conf). Level 5.0 covers 14400 MB/frame. The AV100 VI
 * driver (camera_calc_block_num) divides one frame into slice_num slices and fails STREAMON with EINVAL ("buf too
 * small") when block_num > that count (seen 2026-11-27 with 4), so block_num = slice_num = 3. The frame timing is the
 * AV130 one, as this board always sent: no AV100 capture of it was read. The day timing caps hw_exp at 12418, so the
 * night trigger is 12000 (2026-12-04: lum 9, hw_exp 12418, gain at its maximum, auto stayed in day at 15500). */
static const sensor_profile_t g_sensors[] = {
    { .name = "SC431AI", .module = NULL, .width = 2560, .height = 1440, .h264_level = 50,
      .main_block_num = 3, .kbps_default = 2048 /* first guess; no stock value read */, .night_trigger_hw_exp = 12000,
      .upside_down = 0,
      .day = { { 15, 2284, 8 }, { 10, 3426, 8 }, { 20, 1713, 8 }, { 25, 1370, 8 } },
      .night = { 10, 3426, 8 } },
};
#else
/* LSC 3215672 indoor: GC20C3, 1920x1080 MIPI. Timing from the stock capture: day {15, 2284, 8, 15}, night
 * {10, 3426, 8, 10}; VTS = 34260 / fps, and 20 and 25 fps were checked on a camera (exactly that rate over RTSP, no
 * encoder error); 30 fps (VTS 1142) was dark and grainy, so it is not offered. hw_exp tops out at 16384 by day: the
 * trigger is 95 % of it. VBR+ 1536 kbit/s is the stock _ht_hw_settings.ini value.
 *
 * LSC 3225728 outdoor 2K: SC3332, 2304x1296 MIPI, mounted upside down. Values measured by marcinjuzwiak-code on one
 * camera (openlsc/firmware#2 and #3). Stock capture: day {15, 2266, 12, 15}, night {10, 3400, 4, 10}, VTS = 34000 / fps,
 * level 4.0 (below what H.264 asks for this size, but what stock sends), VBR+ 1536 kbit/s. hw_exp tops out at 8192 at
 * 15 fps, so the trigger is 7900. 10 fps by day was not captured: it takes the VTS of the night and the third word of
 * the day. 20 and 25 fps were not checked, so they are not offered. */
static const sensor_profile_t g_sensors[] = {
    { .name = "GC20C3", .module = "sensor_gc20c3", .width = 1920, .height = 1080, .h264_level = 40,
      .main_block_num = 4, .kbps_default = 1536, .night_trigger_hw_exp = 15500, .upside_down = 0,
      .day = { { 15, 2284, 8 }, { 10, 3426, 8 }, { 20, 1713, 8 }, { 25, 1370, 8 } },
      .night = { 10, 3426, 8 } },
    { .name = "SC3332", .module = "sensor_sc3332", .width = 2304, .height = 1296, .h264_level = 40,
      .main_block_num = 4, .kbps_default = 1536, .night_trigger_hw_exp = 7900, .upside_down = 1,
      .day = { { 15, 2266, 12 }, { 10, 3400, 12 } },
      .night = { 10, 3400, 4 } },
};
#endif
#define N_SENSORS (sizeof(g_sensors) / sizeof(g_sensors[0]))

/* Kept in the binary (it is printed), where build_firmware.sh looks for it. */
static const char g_marker[] = "OPENLSC_SENSORS=" SENSOR_MODULES;

static const sensor_profile_t *g_active = &g_sensors[0];

const sensor_profile_t *sensor(void) { return g_active; }

const sensor_timing_t *sensor_day_timing(int fps)
{
    for (int i = 0; i < SENSOR_MAX_DAY_RATES; i++)
        if (g_active->day[i].fps && g_active->day[i].fps == fps) return &g_active->day[i];
    return NULL;
}

uint32_t sensor_frame_bytes(void) { return (uint32_t)g_active->width * (uint32_t)g_active->height * 3u / 2u; }
uint32_t sensor_frame_buf_size(void) { return (sensor_frame_bytes() + 4095u) / 4096u * 4096u; }

#ifdef AK_BOARD_AV100
int sensor_detect(void)
{
    printf("[sensor] %s %dx%d (the only sensor of this board)\n", g_active->name, g_active->width, g_active->height);
    return 0;
}
#else
int sensor_detect(void)
{
    FILE *f = fopen(SENSOR_MODULES_PATH, "r");
    if (!f) {
        printf("[sensor] cannot read %s: the sensor is unknown, no video (%s)\n", SENSOR_MODULES_PATH, g_marker);
        return -1;
    }
    char line[256];
    const char *seen = NULL;
    char seen_buf[sizeof(line)] = "";
    while (fgets(line, sizeof(line), f)) {
        size_t n = strcspn(line, " \n");
        line[n] = '\0'; /* /proc/modules: the module name, then a space */
        for (size_t i = 0; i < N_SENSORS; i++) {
            if (!strcmp(line, g_sensors[i].module)) {
                fclose(f);
                g_active = &g_sensors[i];
                printf("[sensor] %s %dx%d (kernel module %s)\n", g_active->name, g_active->width, g_active->height,
                       g_active->module);
                return 0;
            }
        }
        if (!seen && !strncmp(line, "sensor_", 7)) {
            snprintf(seen_buf, sizeof(seen_buf), "%s", line);
            seen = seen_buf;
        }
    }
    fclose(f);
    if (seen) printf("[sensor] the camera's sensor module %s is not supported by this build: no video (%s)\n", seen, g_marker);
    else printf("[sensor] no sensor module is loaded: no video (%s)\n", g_marker);
    return -1;
}
#endif

const sensor_profile_t *sensor_table_for_test(int *n)
{
    *n = (int)N_SENSORS;
    return g_sensors;
}
const char *sensor_marker_for_test(void) { return g_marker; }
void sensor_reset_for_test(void) { g_active = &g_sensors[0]; }
