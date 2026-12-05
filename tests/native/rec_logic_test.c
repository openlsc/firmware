/* Host test of firmware/core/rec_logic.c (run by tests/rec_logic_test.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rec_logic.h"

#define CHECK(c) do { if (!(c)) { printf("rec_logic_test: FAILED line %d: %s\n", __LINE__, #c); return 1; } } while (0)

/* Drains the queue into out (as the writer does). Returns bytes. */
static size_t drain(rq_t *q, uint8_t *out, size_t cap)
{
    size_t n = 0, t;
    const uint8_t *p1, *p2;
    size_t l1, l2;
    while ((t = rq_peek(q, &p1, &l1, &p2, &l2)) > 0) {
        if (n + t > cap) break;
        memcpy(out + n, p1, l1);
        memcpy(out + n + l1, p2, l2);
        n += t;
        rq_consume(q, t);
    }
    return n;
}

int main(void)
{
    /* header round trip */
    rec_hdr_t h = { .wall_ms = 1764796500123LL, .mono_us = 123456789, .first_pts = 120000000, .last_pts = 130000000,
                    .flags = REC_F_CLOCK | REC_F_PERSON, .boot_id = 0xdeadbeef, .frames = 150, .dropped = 2,
                    .width = 2560, .height = 1440 }, g;
    uint8_t hb[REC_HDR_LEN];
    rec_hdr_encode(&h, hb);
    CHECK(rec_hdr_decode(hb, sizeof(hb), &g) == 0);
    CHECK(g.wall_ms == h.wall_ms && g.mono_us == h.mono_us && g.first_pts == h.first_pts && g.last_pts == h.last_pts);
    CHECK(g.flags == h.flags && g.boot_id == h.boot_id && g.frames == 150 && g.dropped == 2 && g.width == 2560 &&
          g.height == 1440);
    CHECK(rec_hdr_decode(hb, 63, &g) == -1);
    hb[0] = 'X';
    CHECK(rec_hdr_decode(hb, sizeof(hb), &g) == -1);

    /* names */
    char nm[REC_NAME_LEN + 1], b[REC_NAME_LEN + 1];
    int up;
    CHECK(rec_name_make(1764796500, 7, nm) == 0 && !strcmp(nm, "20251203/211500-007"));
    CHECK(rec_name_make(0, 1234, nm) == 0 && !strcmp(nm, "19700101/000000-234"));
    CHECK(rec_name_parse("20251203/211500-007.akc", 0, b, &up) == 0 && !strcmp(b, "20251203/211500-007") && !up);
    CHECK(rec_name_parse("20251203/211500-007-u.akc", 0, b, &up) == 0 && !strcmp(b, "20251203/211500-007") && up);
    CHECK(rec_name_parse("20251203/211500-007", 1, b, &up) == 0 && !up);
    CHECK(rec_name_parse("20251203/211500-007", 0, b, &up) == -1);
    CHECK(rec_name_parse("../../../etc/passwd", 1, b, &up) == -1);
    CHECK(rec_name_parse("20251203/../00-007.akc", 1, b, &up) == -1);
    CHECK(rec_name_parse("20251203/211500-007.akc/..", 1, b, &up) == -1);
    CHECK(rec_name_parse("20251203/211500-007.akcx", 1, b, &up) == -1);
    CHECK(rec_name_parse("2025120a/211500-007.akc", 1, b, &up) == -1);
    CHECK(rec_name_parse("", 1, b, &up) == -1 && rec_name_parse(NULL, 1, b, &up) == -1);

    /* reserve */
    CHECK(rec_reserve_bytes(32ull << 30, 0) == (32ull << 30) / 20);
    CHECK(rec_reserve_bytes(1ull << 30, 0) == 256ull << 20);
    CHECK(rec_reserve_bytes(32ull << 30, 1000) == 1000ull << 20);

    /* victims: uploaded oldest first, then pending oldest; skip the open one */
    rec_entry_t e[4] = {
        { "20251203/100000-001", 0, 10 }, { "20251202/100000-001", 0, 10 },
        { "20251203/090000-001", 1, 10 }, { "20251203/080000-002", 1, 10 },
    };
    CHECK(rec_pick_victim(e, 4, NULL) == 3);
    e[3].uploaded = 0;
    CHECK(rec_pick_victim(e, 4, NULL) == 2);
    e[2].uploaded = 0;
    CHECK(rec_pick_victim(e, 4, NULL) == 1);
    CHECK(rec_pick_victim(e, 4, "20251202/100000-001") == 3);
    CHECK(rec_pick_victim(e, 1, "20251203/100000-001") == -1);
    CHECK(rec_pick_victim(e, 0, NULL) == -1);

    /* open/close rules: post-roll 5 s, max 120 s */
    rec_sm_t s = { 0 };
    CHECK(rec_sm_step(&s, 0, 0, 5000, 120000) == REC_SM_NONE);
    CHECK(rec_sm_step(&s, 100, 1, 5000, 120000) == REC_SM_OPEN);
    CHECK(rec_sm_step(&s, 3000, 0, 5000, 120000) == REC_SM_NONE);
    CHECK(rec_sm_step(&s, 4000, 1, 5000, 120000) == REC_SM_NONE); /* motion again inside the post-roll */
    CHECK(rec_sm_step(&s, 8999, 0, 5000, 120000) == REC_SM_NONE);
    CHECK(rec_sm_step(&s, 9000, 0, 5000, 120000) == REC_SM_CLOSE);
    CHECK(rec_sm_step(&s, 9100, 0, 5000, 120000) == REC_SM_NONE);
    CHECK(rec_sm_step(&s, 10000, 1, 5000, 120000) == REC_SM_OPEN);
    for (int64_t t = 10100; t < 130000; t += 100) CHECK(rec_sm_step(&s, t, 1, 5000, 120000) == REC_SM_NONE);
    CHECK(rec_sm_step(&s, 130000, 1, 5000, 120000) == REC_SM_SPLIT);
    CHECK(rec_sm_step(&s, 130100, 1, 5000, 120000) == REC_SM_NONE && s.open);

    /* queue: records come out as written; wrap-around; drop up to the next keyframe */
    enum { CAP = 1000 };
    uint8_t *qb = malloc(CAP), out[8192], data[600];
    for (int i = 0; i < 600; i++) data[i] = (uint8_t)(i * 7);
    rq_t q;
    rq_init(&q, qb, CAP);
    CHECK(rq_push(&q, REC_T_VIDEO, 1, 1000, data, 300) == 1);
    CHECK(rq_push(&q, REC_T_AUDIO, 0, 1100, data, 100) == 1);
    CHECK(rq_push(&q, REC_T_VIDEO, 0, 1200, data, 500) == 1);   /* 316 + 116 + 516 = 948 */
    CHECK(rq_push(&q, REC_T_VIDEO, 0, 1300, data, 100) == 0);   /* full: dropped */
    CHECK(q.need_key && q.dropped == 1);
    CHECK(rq_push(&q, REC_T_AUDIO, 0, 1310, data, 10) == 1);    /* audio still fits (26) and is not held back */
    uint8_t file[8192];
    rec_hdr_encode(&h, file);
    size_t n = drain(&q, file + REC_HDR_LEN, sizeof(file) - REC_HDR_LEN);
    CHECK(n == 316 + 116 + 516 + 26 && q.used == 0);
    CHECK(rq_push(&q, REC_T_VIDEO, 0, 1400, data, 50) == 0);    /* still waiting for a keyframe */
    CHECK(rq_push(&q, REC_T_VIDEO, 1, 1500, data, 590) == 1 && !q.need_key);
    CHECK(rq_push(&q, REC_T_VIDEO, 0, 1600, data, 300) == 1);   /* 606 + 316 = 922, wraps the ring */
    size_t m = drain(&q, file + REC_HDR_LEN + n, sizeof(file) - REC_HDR_LEN - n);
    CHECK(m == 606 + 316);
    int64_t fp, lp;
    unsigned fr;
    size_t used;
    CHECK(rec_scan(file, REC_HDR_LEN + n + m, &fp, &lp, &fr, &used) == 6);
    CHECK(fp == 1000 && lp == 1600 && fr == 4 && used == REC_HDR_LEN + n + m);
    /* the wrapped record's bytes are intact */
    int type, key;
    uint32_t dl;
    int64_t pts;
    size_t last = REC_HDR_LEN + n + 606;
    CHECK(rec_rhdr_decode(file + last, 16, &type, &key, &dl, &pts) == 0 && type == REC_T_VIDEO && dl == 300 &&
          pts == 1600 && !memcmp(file + last + 16, data, 300));
    /* a cut-off file reads up to its last complete record */
    CHECK(rec_scan(file, last + 100, &fp, &lp, &fr, &used) == 5 && used == last && lp == 1500);
    CHECK(rec_scan(file, 10, &fp, &lp, &fr, &used) == 0 && used == 0);
    (void)out;
    free(qb);
    printf("rec_logic_test: OK\n");
    return 0;
}
