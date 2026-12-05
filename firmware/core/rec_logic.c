#include "rec_logic.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, int64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)((uint64_t)v >> (8 * i)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int64_t get64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return (int64_t)v;
}

void rec_hdr_encode(const rec_hdr_t *h, uint8_t out[REC_HDR_LEN])
{
    memset(out, 0, REC_HDR_LEN);
    memcpy(out, REC_MAGIC, 4);
    put16(out + 4, REC_VERSION);
    put16(out + 6, REC_HDR_LEN);
    put64(out + 8, h->wall_ms);
    put64(out + 16, h->mono_us);
    put64(out + 24, h->first_pts);
    put64(out + 32, h->last_pts);
    put32(out + 40, h->flags);
    put32(out + 44, h->boot_id);
    put16(out + 48, h->width);
    put16(out + 50, h->height);
    put32(out + 52, h->frames);
    put32(out + 56, h->dropped);
}

int rec_hdr_decode(const uint8_t *in, size_t len, rec_hdr_t *h)
{
    if (len < REC_HDR_LEN || memcmp(in, REC_MAGIC, 4) != 0 || get16(in + 4) != REC_VERSION ||
        get16(in + 6) != REC_HDR_LEN)
        return -1;
    h->wall_ms = get64(in + 8);
    h->mono_us = get64(in + 16);
    h->first_pts = get64(in + 24);
    h->last_pts = get64(in + 32);
    h->flags = get32(in + 40);
    h->boot_id = get32(in + 44);
    h->width = get16(in + 48);
    h->height = get16(in + 50);
    h->frames = get32(in + 52);
    h->dropped = get32(in + 56);
    return 0;
}

void rec_rhdr_encode(uint8_t out[REC_RHDR_LEN], int type, int key, uint32_t len, int64_t pts_us)
{
    out[0] = (uint8_t)type;
    out[1] = key ? 1 : 0;
    out[2] = out[3] = 0;
    put32(out + 4, len);
    put64(out + 8, pts_us);
}

/* Largest record accepted when reading: far above any encoder frame, far below anything absurd. */
#define REC_MAX_RECORD (4u * 1024 * 1024)

int rec_rhdr_decode(const uint8_t *in, size_t len, int *type, int *key, uint32_t *dlen, int64_t *pts_us)
{
    if (len < REC_RHDR_LEN || (in[0] != REC_T_VIDEO && in[0] != REC_T_AUDIO) || in[1] > 1 || in[2] || in[3]) return -1;
    uint32_t l = get32(in + 4);
    if (l == 0 || l > REC_MAX_RECORD) return -1;
    *type = in[0];
    *key = in[1];
    *dlen = l;
    *pts_us = get64(in + 8);
    return 0;
}

unsigned rec_scan(const uint8_t *buf, size_t len, int64_t *first_pts, int64_t *last_pts, unsigned *frames, size_t *used)
{
    unsigned n = 0, vf = 0;
    int64_t first = 0, last = 0;
    size_t off = REC_HDR_LEN;
    while (len >= off + REC_RHDR_LEN) {
        int type, key;
        uint32_t dlen;
        int64_t pts;
        if (rec_rhdr_decode(buf + off, len - off, &type, &key, &dlen, &pts) != 0) break;
        if (len - off - REC_RHDR_LEN < dlen) break;
        if (type == REC_T_VIDEO) {
            if (!vf || pts < first) first = pts;
            if (!vf || pts > last) last = pts;
            vf++;
        }
        off += REC_RHDR_LEN + dlen;
        n++;
    }
    if (first_pts) *first_pts = first;
    if (last_pts) *last_pts = last;
    if (frames) *frames = vf;
    if (used) *used = len < REC_HDR_LEN ? 0 : off;
    return n;
}

int rec_name_make(int64_t wall_s, unsigned seq, char out[REC_NAME_LEN + 1])
{
    time_t t = (time_t)wall_s;
    struct tm tm;
    if (wall_s < 0 || !gmtime_r(&t, &tm) || tm.tm_year + 1900 > 9999) return -1;
    char buf[80]; /* the compiler cannot see that the fields are small */
    snprintf(buf, sizeof(buf), "%04d%02d%02d/%02d%02d%02d-%03u", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, seq % 1000);
    memcpy(out, buf, REC_NAME_LEN);
    out[REC_NAME_LEN] = 0;
    return 0;
}

static int digits(const char *s, int n)
{
    for (int i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

int rec_name_parse(const char *s, int allow_bare, char out[REC_NAME_LEN + 1], int *uploaded)
{
    if (!s || strlen(s) < REC_NAME_LEN) return -1;
    if (!digits(s, 8) || s[8] != '/' || !digits(s + 9, 6) || s[15] != '-' || !digits(s + 16, 3)) return -1;
    const char *rest = s + REC_NAME_LEN;
    int up;
    if (!strcmp(rest, ".akc")) up = 0;
    else if (!strcmp(rest, "-u.akc")) up = 1;
    else if (allow_bare && !*rest) up = 0;
    else return -1;
    memcpy(out, s, REC_NAME_LEN);
    out[REC_NAME_LEN] = 0;
    if (uploaded) *uploaded = up;
    return 0;
}

uint64_t rec_reserve_bytes(uint64_t total_bytes, int reserve_mb)
{
    if (reserve_mb > 0) return (uint64_t)reserve_mb << 20;
    uint64_t r = total_bytes / 20, floor = 256ull << 20;
    return r > floor ? r : floor;
}

int rec_pick_victim(const rec_entry_t *e, int n, const char *skip)
{
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (skip && !strcmp(e[i].name, skip)) continue;
        if (best < 0) { best = i; continue; }
        if (e[i].uploaded != e[best].uploaded) {
            if (e[i].uploaded) best = i;
        } else if (strcmp(e[i].name, e[best].name) < 0) {
            best = i;
        }
    }
    return best;
}

int rec_sm_step(rec_sm_t *s, int64_t now_ms, int active, int64_t post_ms, int64_t max_ms)
{
    if (!s->open) {
        if (!active) return REC_SM_NONE;
        s->open = 1;
        s->opened_ms = s->last_active_ms = now_ms;
        return REC_SM_OPEN;
    }
    if (active) s->last_active_ms = now_ms;
    if (now_ms - s->last_active_ms >= post_ms) {
        s->open = 0;
        return REC_SM_CLOSE;
    }
    if (now_ms - s->opened_ms >= max_ms) {
        s->opened_ms = now_ms;
        return REC_SM_SPLIT;
    }
    return REC_SM_NONE;
}

void rq_init(rq_t *q, uint8_t *buf, size_t cap)
{
    memset(q, 0, sizeof(*q));
    q->buf = buf;
    q->cap = cap;
}

static void ring_write(rq_t *q, size_t at, const uint8_t *src, size_t n)
{
    size_t pos = (q->head + at) % q->cap;
    size_t first = q->cap - pos < n ? q->cap - pos : n;
    memcpy(q->buf + pos, src, first);
    if (n > first) memcpy(q->buf, src + first, n - first);
}

static void ring_read(const rq_t *q, size_t at, uint8_t *dst, size_t n)
{
    size_t pos = (q->head + at) % q->cap;
    size_t first = q->cap - pos < n ? q->cap - pos : n;
    memcpy(dst, q->buf + pos, first);
    if (n > first) memcpy(dst + first, q->buf, n - first);
}

int rq_push(rq_t *q, int type, int key, int64_t pts_us, const uint8_t *data, uint32_t len)
{
    if (!q->buf || !len) return 0;
    if (type == REC_T_VIDEO && q->need_key && !key) { q->dropped++; return 0; }
    size_t total = REC_RHDR_LEN + (size_t)len;
    if (total > q->cap - q->used) {
        q->dropped++;
        if (type == REC_T_VIDEO) q->need_key = 1;
        return 0;
    }
    if (type == REC_T_VIDEO) q->need_key = 0;
    uint8_t h[REC_RHDR_LEN];
    rec_rhdr_encode(h, type, key, len, pts_us);
    ring_write(q, q->used, h, REC_RHDR_LEN);
    ring_write(q, q->used + REC_RHDR_LEN, data, len);
    q->used += total;
    return 1;
}

size_t rq_peek(const rq_t *q, const uint8_t **p1, size_t *l1, const uint8_t **p2, size_t *l2)
{
    if (q->used < REC_RHDR_LEN) return 0;
    uint8_t h[REC_RHDR_LEN];
    ring_read(q, 0, h, REC_RHDR_LEN);
    size_t total = REC_RHDR_LEN + (size_t)get32(h + 4);
    size_t first = q->cap - q->head < total ? q->cap - q->head : total;
    *p1 = q->buf + q->head;
    *l1 = first;
    *p2 = q->buf;
    *l2 = total - first;
    return total;
}

void rq_consume(rq_t *q, size_t n)
{
    if (n > q->used) n = q->used;
    q->head = (q->head + n) % q->cap;
    q->used -= n;
    if (!q->used) q->head = 0;
}
