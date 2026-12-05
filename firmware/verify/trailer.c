#include "trailer.h"

#include <string.h>

#include "monocypher/monocypher-ed25519.h"
#include "monocypher/monocypher.h"

static const struct { const char *name; size_t size; } BOARDS[] = {
    { "av130", 5242880 },   /* LSC 3215672 indoor: APP, mtd7 */
    { "av100", 4374528 },   /* LSC 3225730 solar: APP2 (0x42c000) */
};

size_t aksg_board_size(const char *board)
{
    for (size_t i = 0; i < sizeof(BOARDS) / sizeof(BOARDS[0]); i++)
        if (board && !strcmp(board, BOARDS[i].name)) return BOARDS[i].size;
    return 0;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

void aksg_key_id(const uint8_t pub[32], uint8_t id[8])
{
    uint8_t h[64];
    crypto_sha512(h, pub, 32);
    memcpy(id, h, 8);
}

/* A NUL padded field: printable ASCII, then only NULs, at least one character. */
static int text_field(const uint8_t *p, size_t n, char *out)
{
    size_t len = 0;
    while (len < n && p[len]) len++;
    if (!len) return -1;
    for (size_t i = 0; i < len; i++) if (p[i] < 0x21 || p[i] > 0x7e) return -1;
    for (size_t i = len; i < n; i++) if (p[i]) return -1;
    memcpy(out, p, len);
    out[len] = 0;
    return 0;
}

int aksg_parse(const uint8_t t[AKSG_TRAILER], aksg_t *a, const char **why)
{
    const char *w = NULL;
    memset(a, 0, sizeof(*a));
    if (memcmp(t, "AKSG", 4)) w = "no signature trailer";
    else if (t[4] != 1) w = "unknown trailer format";
    else if (t[5] || t[6] || t[7]) w = "trailer reserved bytes not zero";
    else if (text_field(t + 8, AKSG_BOARD, a->board)) w = "trailer board field malformed";
    else if (text_field(t + 24, AKSG_VERSION, a->version)) w = "trailer version field malformed";
    else {
        for (size_t i = AKSG_HDR; i < AKSG_TRAILER; i++) if (t[i]) { w = "trailer tail not zero"; break; }
    }
    if (w) { if (why) *why = w; return -1; }
    a->covered = rd32(t + 16);
    a->counter = rd32(t + 20);
    memcpy(a->key_id, t + 56, 8);
    memcpy(a->hash, t + 64, 64);
    memcpy(a->sig, t + 128, 64);
    return 0;
}

void aksg_header(const aksg_t *a, uint8_t out[AKSG_SIGNED])
{
    memset(out, 0, AKSG_SIGNED);
    memcpy(out, "AKSG", 4);
    out[4] = 1;
    memcpy(out + 8, a->board, strnlen(a->board, AKSG_BOARD));
    wr32(out + 16, a->covered);
    wr32(out + 20, a->counter);
    memcpy(out + 24, a->version, strnlen(a->version, AKSG_VERSION));
    memcpy(out + 56, a->key_id, 8);
    memcpy(out + 64, a->hash, 64);
}

int aksg_check_sig(const aksg_t *a, const uint8_t pub[32])
{
    uint8_t h[AKSG_SIGNED];
    aksg_header(a, h);
    return crypto_ed25519_check(a->sig, pub, h, sizeof(h)) ? -1 : 0;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int aksg_parse_pub(const char *s, uint8_t pub[32])
{
    for (int i = 0; i < 32; i++) {
        int hi = hexval((unsigned char)s[2 * i]), lo = hi < 0 ? -1 : hexval((unsigned char)s[2 * i + 1]);
        if (hi < 0 || lo < 0) return -1;
        pub[i] = (uint8_t)(hi << 4 | lo);
    }
    s += 64;
    while (*s == ' ' || *s == '\t' || *s == '\r') s++;
    if (*s && *s != '\n' && *s != '#') return -1;
    return 0;
}

void aksg_hex(const uint8_t *b, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[2 * n] = 0;
}
