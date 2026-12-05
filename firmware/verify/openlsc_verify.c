/* openlsc-verify: checks the signed trailer of a firmware image before it is written to flash (runs on the camera).
 *
 *   openlsc-verify --board B --pub FILE [--pub FILE] [--min-counter N] IMAGE|-
 *       ok:      "ok board=B version=V counter=N key=ID sha512=H", exit 0
 *       refused: "refused: REASON", exit 1 (nothing about the image may be trusted then)
 *   openlsc-verify --board B --info IMAGE|-
 *       the trailer fields, NOT verified (for reading the installed image back from flash), exit 0 or 1
 *   exit 2: usage or I/O error
 *   openlsc-verify --fetch URL OUT MAX
 *       the OTA download (plain HTTP, see fetch.c) on cameras whose BusyBox has no wget; exit 0, 1 or 2
 *
 * IMAGE may be a file, a raw flash device (/dev/mtdN) or "-" (stdin); it is read once, as a stream, and must be
 * exactly the board's partition size. Up to four public keys (current and next release key). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "monocypher/monocypher-ed25519.h"
#include "monocypher/monocypher.h"
#include "fetch.h"
#include "trailer.h"

#define MAX_PUBS 4

static int refuse(const char *why) { printf("refused: %s\n", why); return 1; }
static int usage(void)
{
    fprintf(stderr, "usage: openlsc-verify --board B --pub FILE [--pub FILE] [--min-counter N] IMAGE|-\n"
                    "       openlsc-verify --board B --info IMAGE|-\n"
                    "       openlsc-verify --fetch URL OUT MAX\n");
    return 2;
}

static int read_full(int fd, uint8_t *b, size_t n, size_t *got)
{
    *got = 0;
    while (*got < n) {
        ssize_t r = read(fd, b + *got, n - *got);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return -1;
        if (r == 0) break;
        *got += (size_t)r;
    }
    return 0;
}

static int load_pub(const char *path, uint8_t pub[32])
{
    char buf[256];
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return aksg_parse_pub(buf, pub);
}

int main(int argc, char **argv)
{
    const char *board = NULL, *image = NULL, *pubs[MAX_PUBS];
    int npub = 0, info = 0;
    unsigned long min_counter = 0;
    if (argc >= 2 && !strcmp(argv[1], "--fetch")) {
        int rc = argc == 5 ? fetch_main(argv[2], argv[3], argv[4]) : 2;
        return rc == 2 ? usage() : rc;
    }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--board") && i + 1 < argc) board = argv[++i];
        else if (!strcmp(argv[i], "--pub") && i + 1 < argc) { if (npub == MAX_PUBS) return usage(); pubs[npub++] = argv[++i]; }
        else if (!strcmp(argv[i], "--min-counter") && i + 1 < argc) {
            char *e; errno = 0; min_counter = strtoul(argv[++i], &e, 10);
            if (errno || *e || min_counter > 0xffffffffUL) return usage();
        }
        else if (!strcmp(argv[i], "--info")) info = 1;
        else if (argv[i][0] == '-' && argv[i][1]) return usage();
        else if (!image) image = argv[i];
        else return usage();
    }
    size_t size = aksg_board_size(board);
    if (!size || !image || (!info && !npub)) return usage();

    uint8_t keys[MAX_PUBS][32];
    for (int k = 0; k < npub; k++)
        if (load_pub(pubs[k], keys[k])) { fprintf(stderr, "openlsc-verify: cannot read public key %s\n", pubs[k]); return 2; }

    int fd = strcmp(image, "-") ? open(image, O_RDONLY) : 0;
    if (fd < 0) { fprintf(stderr, "openlsc-verify: %s: %s\n", image, strerror(errno)); return 2; }

    /* Stream: hash the covered part, keep the trailer, then require EOF. */
    static uint8_t buf[65536], trailer[AKSG_TRAILER];
    crypto_sha512_ctx ctx;
    crypto_sha512_init(&ctx);
    size_t covered = size - AKSG_TRAILER, done = 0, got;
    while (done < covered) {
        size_t want = covered - done < sizeof(buf) ? covered - done : sizeof(buf);
        if (read_full(fd, buf, want, &got)) { fprintf(stderr, "openlsc-verify: read error: %s\n", strerror(errno)); return 2; }
        crypto_sha512_update(&ctx, buf, got);
        done += got;
        if (got < want) break;
    }
    if (done == covered) {
        if (read_full(fd, trailer, AKSG_TRAILER, &got)) { fprintf(stderr, "openlsc-verify: read error\n"); return 2; }
        done += got;
    }
    uint8_t extra;
    size_t more = 0;
    if (done == size && read_full(fd, &extra, 1, &more)) more = 0;
    if (fd) close(fd);
    uint8_t hash[64];
    crypto_sha512_final(&ctx, hash);
    if (done != size || more) {
        char m[96];
        snprintf(m, sizeof(m), "image is %s%zu bytes, a %s image is %zu", more ? "over " : "", done, board, size);
        return refuse(m);
    }

    aksg_t a;
    const char *why = NULL;
    if (aksg_parse(trailer, &a, &why)) return refuse(why);
    char kid[17], h[129];
    aksg_hex(a.key_id, 8, kid);
    if (info) {
        aksg_hex(a.hash, 64, h);
        printf("board=%s version=%s counter=%u key=%s sha512=%s (not verified)\n", a.board, a.version,
               (unsigned)a.counter, kid, h);
        return 0;
    }
    if (strcmp(a.board, board)) { char m[64]; snprintf(m, sizeof(m), "image is for board %s, not %s", a.board, board); return refuse(m); }
    if (a.covered != covered) return refuse("trailer covered length does not match the board size");
    int k = -1;
    for (int i = 0; i < npub; i++) {
        uint8_t id[8];
        aksg_key_id(keys[i], id);
        if (!memcmp(id, a.key_id, 8)) { k = i; break; }
    }
    if (k < 0) { char m[64]; snprintf(m, sizeof(m), "signed by unknown key %s", kid); return refuse(m); }
    if (aksg_check_sig(&a, keys[k])) return refuse("bad signature");
    if (crypto_verify64(hash, a.hash)) return refuse("image content does not match its signature (hash)");
    if (a.counter < min_counter) {
        char m[96]; snprintf(m, sizeof(m), "release counter %u is below %lu (downgrade)", (unsigned)a.counter, min_counter);
        return refuse(m);
    }
    aksg_hex(hash, 64, h);
    printf("ok board=%s version=%s counter=%u key=%s sha512=%s\n", a.board, a.version, (unsigned)a.counter, kid, h);
    return 0;
}
