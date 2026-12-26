/* The image sensor: everything that differs between the sensors a board carries (resolution, H.264 level, the
 * frame timing the ISP wants, the night-mode exposure trigger, how the sensor is mounted).
 *
 * One ak_rtsp binary serves every camera of a board. On AV130 the sensor is the one whose kernel module the stock
 * boot script loaded: sensor_driver.sh, from the camera's own stock APP, inserts its one sensor_<name>.ko with
 * check_id=1, so the module is in /proc/modules only when the chip answered. sensor_detect() reads that once, first
 * thing in main, before anything uses the values below. AV100 (LSC 3225730) has one sensor and no detection.
 *
 * Adding a sensor: one entry in g_sensors (sensor.c) with the values of a capture of its stock firmware, and its
 * module name in SENSOR_MODULES (firmware/board/av130/build_firmware.sh refuses a stock APP whose sensor module is not
 * listed there). The VENC bitstream ring (ENC_VENC_SIZE) and the encoder pool fallback (ENC_RING_SIZE) are the 1080p
 * stock values; a larger sensor must be checked against them on a camera. See docs/compatible-cameras.md
 * ("Adding a new model"). */
#pragma once
#include <stdint.h>

/* One frame rate: AK_ISP_set_frame_rate({fps, vts, arg, fps}) */
typedef struct {
    int fps; /* frames per second; 0 = unused slot */
    int vts; /* lines per frame (vertical total size) */
    int arg; /* the third word, sent as the stock app sends it for this sensor and mode (its meaning is not known) */
} sensor_timing_t;

#define SENSOR_MAX_DAY_RATES 4

typedef struct {
    const char *name;               /* "GC20C3": log lines */
    const char *module;             /* the kernel module the stock boot loads ("sensor_gc20c3"); NULL: not detected */
    int width, height;              /* main stream = the full sensor */
    int h264_level;                 /* level * 10 in CREATE_ENC */
    int main_block_num;             /* VI main channel blocks */
    int kbps_default;               /* VBR+ ceiling when the video settings name none */
    uint32_t night_trigger_hw_exp;  /* default night.trigger_hw_exp: just under the day exposure ceiling */
    int upside_down;                /* 1: mounted turned by 180 degrees, so flip and mirror default to 1 */
    sensor_timing_t day[SENSOR_MAX_DAY_RATES]; /* the day frame rates video.fps may choose, the default first */
    sensor_timing_t night;          /* night mode */
} sensor_profile_t;

/* Every sensor module this build knows, space separated. build_firmware.sh finds this marker in the ak_rtsp binary
 * ("OPENLSC_SENSORS=..."); tests/native/sensor_test.c checks it lists exactly the modules of g_sensors. */
#ifdef AK_BOARD_AV100
#define SENSOR_MODULES "" /* one sensor, no detection */
#else
#define SENSOR_MODULES "sensor_gc20c3"
#endif

#ifndef SENSOR_MODULES_PATH /* tests point it elsewhere */
#define SENSOR_MODULES_PATH "/proc/modules"
#endif

/* Picks the sensor from SENSOR_MODULES_PATH. 0: found, sensor() returns it. -1: no known sensor module is loaded (or
 * the file is unreadable); sensor() keeps the board default, and video must not start. Logs one line either way.
 * AV100: always 0, nothing is read. */
int sensor_detect(void);
/* The active profile: the detected one, before (or without) a detection the board default (GC20C3 on AV130,
 * SC431AI on AV100). Never NULL. */
const sensor_profile_t *sensor(void);
/* The day timing for fps, NULL when the active sensor does not offer that frame rate. */
const sensor_timing_t *sensor_day_timing(int fps);
/* Main channel NV12 frame: exact bytes, and page-aligned (the VI buffer size). */
uint32_t sensor_frame_bytes(void);
uint32_t sensor_frame_buf_size(void);
/* The ISP's 3D noise reduction reference buffer: width x height x 15/8, page-aligned (stock AV100: 6914048). */
uint32_t sensor_3dnr_buf_size(void);

/* TEST-ONLY: every profile of this build (n set), and the module list marker as built into the binary. */
const sensor_profile_t *sensor_table_for_test(int *n);
const char *sensor_marker_for_test(void);
/* TEST-ONLY: back to the board default, as before any detection. */
void sensor_reset_for_test(void);
