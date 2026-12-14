#pragma once
/* Shared constants, device paths, and global state for the ak_rtsp binary.
 * All globals are defined in main.c and declared extern here so each
 * translation unit can access them without passing them as parameters. */

#include <stdint.h>
#include <stdbool.h>
#include <sys/mman.h>

/* -------------------------------------------------------------------------
 * Device paths
 * ------------------------------------------------------------------------- */
#define DEV_ISP         "/dev/isp-param-0"
#define DEV_SUBDEV      "/dev/v4l-subdev0"
#define DEV_VIDEO_MAIN  "/dev/video-0-0"
#define DEV_VIDEO_SUB   "/dev/video-0-1"
#define DEV_VIDEO_TD    "/dev/video-0-2"
#define DEV_VENC        "/dev/venc"
#define DEV_VENC_CHN0   "/dev/venc-chn0"
#define SENSOR_ISP_CONF "/tmp/sensor_isp.conf"
#define DEV_PCM_CAPTURE  "/dev/pcmC0D0c"  /* confirmed by isp_hook capture */
#define DEV_PCM_PLAYBACK "/dev/pcmC0D0p"  /* AoPlayPcmThread's fd — opened but unused */
#define DEV_PCM_LOOPBACK "/dev/pcmC0D0l"  /* LoopbackThread's fd — opened but unused */

/* -------------------------------------------------------------------------
 * Main channel encoding parameters (from _ht_hw_settings.ini / boot log)
 * ------------------------------------------------------------------------- */
#ifdef AK_BOARD_AV100
/* LSC 3225730: SC431AI, 2560x1440 MIPI (stock tuning 216-15fps-mo.conf). Level 5.0 covers 14400 MB/frame. */
#define ENC_WIDTH       2560
#define ENC_HEIGHT      1440
#define ENC_LEVEL       50
#elif defined(AK_SENSOR_SC3332)
/* LSC 3225728: SC3332, 2304x1296 MIPI. Stock CREATE_ENC uses level 40 for this size (stock capture 2026-12-12). */
#define ENC_WIDTH       2304
#define ENC_HEIGHT      1296
#define ENC_LEVEL       40
#else
#define ENC_WIDTH       1920
#define ENC_HEIGHT      1080
#define ENC_LEVEL       40
#endif

/* Sensor frame timing for AK_ISP_set_frame_rate {fps, vts, x, fps} (stock captures):
 *   GC20C3: day {15,2284,8,15}  night {10,3426,8,10}   (VTS = 34260 / fps)
 *   SC3332: day {15,2266,12,15} night {10,3400,4,10}   (VTS = 34000 / fps)
 * The third word differs per sensor and per mode; it is sent as the stock app sends it. */
#ifdef AK_SENSOR_SC3332
#define SENSOR_NAME          "SC3332"
#define SENSOR_LINES_PER_S   34000
#define SENSOR_DAY_VTS_15    2266
#define SENSOR_NIGHT_VTS     3400
#define SENSOR_FR_DAY_ARG    12
#define SENSOR_FR_NIGHT_ARG  4
#else
#define SENSOR_NAME          "GC20C3"
#define SENSOR_LINES_PER_S   34260
#define SENSOR_DAY_VTS_15    2284
#define SENSOR_NIGHT_VTS     3426
#define SENSOR_FR_DAY_ARG    8
#define SENSOR_FR_NIGHT_ARG  8
#endif
#define ENC_FPS         15
#ifdef AK_SENSOR_SC3332
#define ENC_MINQP       24       /* LSC 3225728: stock 28; lower floor = finer detail on static scenes */
#else
#define ENC_MINQP       28
#endif
#define ENC_GOP         30
#ifdef AK_BOARD_AV100
#define ENC_KBPS        2048     /* VBR+ max_kbps for 2560x1440 (first guess; no stock value read yet) */
#elif defined(AK_SENSOR_SC3332)
#define ENC_KBPS        3000     /* LSC 3225728: VBR+ ceiling raised from stock 1536 (2026-12-12, 1.36 Mbit/s smeared detail) */
#else
#define ENC_KBPS        1536     /* VBR+ max_kbps sent to CREATE_ENC (stock _ht_hw_settings.ini value) */
#endif
#define ENC_VENC_SIZE   777600   /* bitstream ring size observed in boot log */
#define ENC_RING_SIZE   4120384  /* H.264 1080p ring pool size from boot log */

#define VI_BUF_COUNT    1        /* Only 1 buffer needed — kernel encode mode */

#ifdef AK_BOARD_AV100
#define RTSP_SERVER_PORT 8554    /* the AIC8800 filters some low inbound ports (23 is dead); 554 is untested */
#else
#define RTSP_SERVER_PORT 554
#endif

/* -------------------------------------------------------------------------
 * Global device file descriptors (defined in main.c)
 * ------------------------------------------------------------------------- */
extern int g_isp_fd;
extern int g_subdev;
extern int g_vid_main;
extern int g_vid_sub;
extern int g_vid_td;
extern int g_venc_fd;
extern int g_chn0_fd;

/* -------------------------------------------------------------------------
 * VENC DMA state (defined in main.c, populated by venc_create_pool)
 * ------------------------------------------------------------------------- */
extern void     *g_venc_virt;   /* userspace mmap of bitstream ring */
extern uint32_t  g_venc_phys;   /* physical base address of ring    */

/* -------------------------------------------------------------------------
 * VI capture buffer state (defined in main.c, populated by vi_start_capture)
 * ------------------------------------------------------------------------- */
extern void     *g_vi_bufs[VI_BUF_COUNT];
extern uint32_t  g_vi_buf_sizes[VI_BUF_COUNT];

#define VI_SUB_BUF_COUNT 2
extern void     *g_vi_sub_bufs[VI_SUB_BUF_COUNT];
extern uint32_t  g_vi_sub_buf_sizes[VI_SUB_BUF_COUNT];
extern uint32_t  g_vi_sub_mmap_offsets[VI_SUB_BUF_COUNT]; /* QUERYBUF.m_offset — used in QBUF/re-QBUF */

#define VI_TD_BUF_COUNT  2
extern void     *g_vi_td_bufs[VI_TD_BUF_COUNT];
extern uint32_t  g_vi_td_buf_sizes[VI_TD_BUF_COUNT];
