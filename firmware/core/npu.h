#pragma once
/* Person detection through a helper process (camera-build only, not upstream).
 *
 * The camera's neural-network accelerator is driven by vendor libraries that cannot be part of this
 * program (closed, built for another C library). A small helper, /usr/bin/openlsc_npu, links them; this
 * module starts it on first use and talks to it over a socket pair: one NV12 picture out, a list of boxes
 * back. The picture is 320x180 on the indoor camera (its model) and 640x360 on the AV100 (the stock RES_360P
 * model, fed from the sub channel; the AV100 helper loads the stock app_media, see docs/av100/npu.md). Without the helper, or when it fails, npu_detect() returns -1 and is tried
 * again a minute later; nothing else depends on it.
 *
 * Protocol (host byte order, both ends are on the camera):
 *   request   uint32 magic ("NPU1" 320x180, "NPU2" 640x360), uint32 flags, then NPU_FRAME_BYTES of NV12;
 *             flags 0, or (AV100 bench) the physical address of the same picture in a VI buffer for the NPU to read
 *   response  int32 count (0..NPU_MAX_BOXES, negative = failed), then NPU_MAX_BOXES npu_box_t */
#include <stddef.h>
#include <stdint.h>

#ifdef AK_BOARD_AV100
#define NPU_W           640
#define NPU_H           360
#define NPU_MAGIC       0x3255504eu /* "NPU2" */
#else
#define NPU_W           320
#define NPU_H           180
#define NPU_MAGIC       0x3155504eu /* "NPU1" */
#endif
#define NPU_FRAME_BYTES (NPU_W * NPU_H * 3 / 2)
#define NPU_MAX_BOXES   16
#define NPU_STATUS_FILE "/tmp/openlsc_npu.status" /* the AV100 helper's last stage, for md.npu_probe */
#define NPU_HELPER      "/usr/bin/openlsc_npu"
#define NPU_LIB_DIR     "/usr/lib/openlsc_npu"
/* A copy in RAM (helper and libraries in one directory) is used instead when it exists: for trying a new
 * helper without flashing, like /tmp/openlsc_image for the image options. */
#define NPU_RAM_DIR     "/tmp/openlsc_npu"

typedef struct {
    int32_t label; /* 0 human shape, 1 face */
    int32_t left, top, right, bottom;
    int32_t score; /* 0..1000 */
} npu_box_t;

/* 1 when the helper is installed. */
int npu_available(void);

/* Runs the model on one picture. Returns the number of boxes written to `boxes` (0..NPU_MAX_BOXES), or -1
 * when there is no helper or it did not answer. Blocks for the run (about 50 ms), at most 2 s. One caller. */
int npu_detect(const uint8_t *nv12, npu_box_t boxes[NPU_MAX_BOXES]);

/* Bench check (md.npu_probe): runs one picture now and describes the outcome in out. */
void npu_probe(const uint8_t *nv12, uint32_t phys, char *out, size_t cap);
