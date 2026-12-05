#pragma once
/* Event clips on the SD card (AV100 build, rec.c): the file format, clip names, the order in which old clips are
 * deleted, the open/close rules and the RAM queue between the video/audio threads and the SD writer. No I/O here, so
 * tests/rec_logic_test.sh runs it on the host.
 *
 * Clip file (.akc), little endian, append-only: a 64-byte header, then records of a 16-byte record header and its
 * data. A file cut short by a power cut is readable up to its last complete record; such a file still has
 * REC_F_CLOSED clear and last_pts 0 (the reader then takes the times from the records).
 *
 *   header  0  "AKC1"
 *           4  u16 version (1), u16 header length (64)
 *           8  i64 wall_ms     wall clock when the clip was opened (Unix ms)
 *          16  i64 mono_us     CLOCK_MONOTONIC at the same moment: pts_us - mono_us + wall_ms*1000 = wall time
 *          24  i64 first_pts   oldest frame (set when the clip is closed, 0 before)
 *          32  i64 last_pts    newest frame (set when the clip is closed, 0 before)
 *          40  u32 flags       REC_F_*
 *          44  u32 boot_id     random per ak_rtsp run
 *          48  u16 width, u16 height
 *          52  u32 frames      video frames written (at close)
 *          56  u32 dropped     frames the queue had to drop (at close)
 *          60  u32 reserved
 *   record  0  u8 type (REC_T_*), u8 flags (bit 0: keyframe), u16 0, u32 length, i64 pts_us (CLOCK_MONOTONIC)
 *
 * Video records are H.264 access units as the encoder gives them (Annex B, SPS/PPS in front of each IDR). Audio
 * records are G.711 mu-law, 8 kHz mono; pts is the first sample. */
#include <stddef.h>
#include <stdint.h>

#define REC_MAGIC       "AKC1"
#define REC_VERSION     1
#define REC_HDR_LEN     64
#define REC_RHDR_LEN    16
#define REC_F_CLOCK     1u  /* the wall clock was set (NTP or the AIC) when the clip was opened */
#define REC_F_CLOSED    2u  /* closed normally */
#define REC_F_PERSON    4u  /* a person was detected during the clip */
#define REC_T_VIDEO     1
#define REC_T_AUDIO     2

typedef struct {
    int64_t  wall_ms, mono_us, first_pts, last_pts;
    uint32_t flags, boot_id, frames, dropped;
    uint16_t width, height;
} rec_hdr_t;

void rec_hdr_encode(const rec_hdr_t *h, uint8_t out[REC_HDR_LEN]);
/* 0, or -1 when it is not a clip header of a known version. */
int  rec_hdr_decode(const uint8_t *in, size_t len, rec_hdr_t *h);
void rec_rhdr_encode(uint8_t out[REC_RHDR_LEN], int type, int key, uint32_t len, int64_t pts_us);
/* 0 with the fields, -1 when the bytes are not a record header. */
int  rec_rhdr_decode(const uint8_t *in, size_t len, int *type, int *key, uint32_t *dlen, int64_t *pts_us);

/* Walks the records after the header: the number of complete records, and the first/last video pts and the video
 * frame count. Stops at the first incomplete or invalid record; *used is where that is (bytes from the start). */
unsigned rec_scan(const uint8_t *buf, size_t len, int64_t *first_pts, int64_t *last_pts, unsigned *frames, size_t *used);

/* Clip names: "YYYYMMDD/HHMMSS-NNN" (UTC, NNN = sequence within the run), the day folder and the base of the file
 * name. On the card: <dir>/<name>.akc, renamed to <dir>/<name>-u.akc once the server has the clip. */
#define REC_NAME_LEN 19
int  rec_name_make(int64_t wall_s, unsigned seq, char out[REC_NAME_LEN + 1]);
/* Accepts "<name>.akc" and "<name>-u.akc" (or the bare name when allow_bare); writes the bare name, *uploaded.
 * 0, or -1 for anything else (so a name from a request can never leave the clip folder). */
int  rec_name_parse(const char *s, int allow_bare, char out[REC_NAME_LEN + 1], int *uploaded);

/* Card space kept free: reserve_mb when > 0, otherwise 5 % of the card but at least 256 MB. */
uint64_t rec_reserve_bytes(uint64_t total_bytes, int reserve_mb);

typedef struct {
    char     name[REC_NAME_LEN + 1];
    uint8_t  uploaded;
    uint64_t bytes;
} rec_entry_t;

/* The clip to delete next when the card is short of space: the oldest uploaded one, or when none is uploaded the
 * oldest one not yet uploaded. The clip named skip (being written, may be NULL) is never chosen. -1 when none. */
int  rec_pick_victim(const rec_entry_t *e, int n, const char *skip);

/* When a clip opens and closes. Called about every 100 ms with "is there motion" (md.state). */
enum { REC_SM_NONE, REC_SM_OPEN, REC_SM_CLOSE, REC_SM_SPLIT };
typedef struct { int open; int64_t opened_ms, last_active_ms; } rec_sm_t;
int  rec_sm_step(rec_sm_t *s, int64_t now_ms, int active, int64_t post_ms, int64_t max_ms);

/* The queue between the producers (video: RTSP thread, audio: capture thread) and the SD writer: a byte ring holding
 * records exactly as they go into the file. The caller serialises access (one mutex); the writer may write the
 * peeked bytes without the lock, because producers only append into free space and only rq_consume frees it.
 * A video frame that does not fit is dropped, and every video frame after it up to the next keyframe too (they
 * cannot be decoded without it). */
typedef struct {
    uint8_t *buf;
    size_t   cap, head, used;
    int      need_key;
    unsigned dropped;
} rq_t;

void rq_init(rq_t *q, uint8_t *buf, size_t cap);
/* 1 queued, 0 dropped. */
int  rq_push(rq_t *q, int type, int key, int64_t pts_us, const uint8_t *data, uint32_t len);
/* The oldest record as one or two spans (the second is empty unless it wraps); 0 when the queue is empty, else the
 * record's total length. */
size_t rq_peek(const rq_t *q, const uint8_t **p1, size_t *l1, const uint8_t **p2, size_t *l2);
void rq_consume(rq_t *q, size_t n);
