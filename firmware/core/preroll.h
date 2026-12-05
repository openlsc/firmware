#pragma once
/* Lead-in buffer: the last seconds of encoded video, kept in RAM while no client is playing (not in upstream
 * akam-fw). A recorder that connects because the camera reported motion (md.h) is first sent these frames, so
 * its recording starts before the movement, then the live frames follow without a gap.
 *
 * This file is the container only, with no I/O (host-tested: tests/native/preroll_test.c). Frames are copied
 * into one fixed arena used as a ring; the oldest are overwritten. Single-threaded: only the RTSP thread uses it. */
#include <stddef.h>
#include <stdint.h>

#define PR_MAX_FRAMES 512

typedef struct {
    uint32_t off, len;
    int64_t  capture_us;
    uint32_t seq;  /* pr_push order, counted across pr_clear: lets a reader (rec.c) follow the ring */
    uint8_t  key;
} pr_frame_t;

typedef struct {
    uint8_t   *arena;
    size_t     cap;
    size_t     w;        /* next write offset */
    pr_frame_t f[PR_MAX_FRAMES];
    unsigned   head, count;
    int64_t    max_age_us;
    int        playing;  /* between pr_begin() and pr_clear(): frames are no longer dropped for their age */
    int        need_key; /* an unsent frame was overwritten: playout resumes at the next keyframe */
    uint32_t   next_seq; /* seq of the next pr_push */
} pr_t;

void pr_init(pr_t *p, uint8_t *arena, size_t cap, int64_t max_age_us);
void pr_clear(pr_t *p);

/* Appends a frame (copied). */
void pr_push(pr_t *p, const uint8_t *data, size_t len, int64_t capture_us, int key);

/* Starts a playout: drops everything before the keyframe that gives at least window_us of lead-in (or the
 * oldest keyframe when the buffer is shorter). Returns the number of frames to play, 0 when there is no
 * keyframe (the buffer is then empty). */
unsigned pr_begin(pr_t *p, int64_t now_us, int64_t window_us);

/* Oldest frame to send, NULL when there is none. The pointer is valid until the next call of any function. */
const pr_frame_t *pr_peek(pr_t *p);
void pr_pop(pr_t *p);

/* Read-only access for a second reader that follows the ring by sequence number (rec.c): the oldest frame still
 * kept with seq >= from (NULL when there is none); *gap is set when frames from "from" on were lost. The data
 * pointer is valid until the next pr_push/pr_clear. */
const pr_frame_t *pr_find(const pr_t *p, uint32_t from, int *gap);
/* seq of the oldest keyframe kept, or p->next_seq when there is none. */
uint32_t pr_oldest_key(const pr_t *p);
static inline const uint8_t *pr_data(const pr_t *p, const pr_frame_t *f) { return p->arena + f->off; }
