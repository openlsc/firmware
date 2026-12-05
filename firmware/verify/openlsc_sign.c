/* openlsc-sign: release signing for firmware images (runs on the build machine, never on a camera).
 *
 *   openlsc-sign keygen SECRET_FILE PUB_FILE   new key pair; SECRET_FILE is created 0600 and must not exist
 *   openlsc-sign pub SECRET_FILE|-             print the public key (hex)
 *   openlsc-sign sign --board B --version V --counter N --key SECRET_FILE|- IN OUT
 *       IN must be exactly the board's partition size and end in 4096 bytes of erased padding (0xFF);
 *       OUT gets the signed trailer there. The result is checked with the derived public key before it is kept.
 *
 * The secret key file holds the 32-byte ed25519 seed as 64 hex digits. "-" reads it from stdin, so it can come
 * from the macOS Keychain (security find-generic-password -w ... | openlsc-sign sign --key - ...). A secret file
 * readable by group or others is refused. The secret never appears on the command line or in the output. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "monocypher/monocypher-ed25519.h"
#include "monocypher/monocypher.h"
#include "trailer.h"

static int die(const char *m) { fprintf(stderr, "openlsc-sign: %s\n", m); return 1; }

static int read_secret(const char *path, uint8_t seed[32])
{
    char buf[256];
    size_t n;
    if (!strcmp(path, "-")) n = fread(buf, 1, sizeof(buf) - 1, stdin);
    else {
        struct stat st;
        if (stat(path, &st)) return die("cannot read the secret key file");
        if (st.st_mode & 077) return die("the secret key file is readable by group or others: chmod 600 it");
        FILE *f = fopen(path, "r");
        if (!f) return die("cannot read the secret key file");
        n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
    }
    buf[n] = 0;
    int bad = aksg_parse_pub(buf, seed);   /* same 64-hex format */
    crypto_wipe(buf, sizeof(buf));
    return bad ? die("the secret key is not 64 hex digits") : 0;
}

static int keygen(const char *sec, const char *pubf)
{
    uint8_t seed[32], sk[64], pk[32];
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read(fd, seed, 32) != 32) return die("cannot read /dev/urandom");
    close(fd);
    char hex[65];
    aksg_hex(seed, 32, hex);
    crypto_ed25519_key_pair(sk, pk, seed);   /* wipes seed */
    fd = open(sec, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) { crypto_wipe(hex, sizeof(hex)); return die(errno == EEXIST ? "the secret key file already exists" : "cannot create the secret key file"); }
    int ok = write(fd, hex, 64) == 64 && write(fd, "\n", 1) == 1;
    ok = !fsync(fd) && ok;
    close(fd);
    crypto_wipe(hex, sizeof(hex));
    crypto_wipe(sk, sizeof(sk));
    if (!ok) return die("cannot write the secret key file");
    aksg_hex(pk, 32, hex);
    FILE *f = fopen(pubf, "w");
    if (!f || fprintf(f, "%s\n", hex) < 0 || fclose(f)) return die("cannot write the public key file");
    uint8_t id[8];
    char kid[17];
    aksg_key_id(pk, id);
    aksg_hex(id, 8, kid);
    printf("public key %s (key id %s) written to %s\n", hex, kid, pubf);
    return 0;
}

static int sign(int argc, char **argv)
{
    const char *board = NULL, *version = NULL, *key = NULL, *in = NULL, *out = NULL;
    long counter = -1;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--board") && i + 1 < argc) board = argv[++i];
        else if (!strcmp(argv[i], "--version") && i + 1 < argc) version = argv[++i];
        else if (!strcmp(argv[i], "--key") && i + 1 < argc) key = argv[++i];
        else if (!strcmp(argv[i], "--counter") && i + 1 < argc) {
            char *e; errno = 0; counter = strtol(argv[++i], &e, 10);
            if (errno || *e || counter < 0 || counter > 0xffffffffL) return die("--counter must be 0..4294967295");
        }
        else if (!in) in = argv[i];
        else if (!out) out = argv[i];
        else return die("too many arguments");
    }
    size_t size = aksg_board_size(board);
    if (!size || !version || !key || !in || !out || counter < 0) return die("usage: sign --board B --version V --counter N --key SECRET|- IN OUT");
    size_t vl = strlen(version);
    if (!vl || vl > AKSG_VERSION) return die("--version must be 1 to 32 characters");
    for (size_t i = 0; i < vl; i++) if (version[i] < 0x21 || version[i] > 0x7e) return die("--version must be printable ASCII without spaces");
    if (!strcmp(in, out)) return die("IN and OUT must differ");

    FILE *f = fopen(in, "rb");
    if (!f) return die("cannot read IN");
    uint8_t *img = malloc(size + 1);
    if (!img) return die("out of memory");
    size_t n = fread(img, 1, size + 1, f);
    fclose(f);
    if (n != size) { fprintf(stderr, "openlsc-sign: IN is %zu bytes, a %s image is %zu\n", n, board, size); return 1; }
    for (size_t i = size - AKSG_TRAILER; i < size; i++)
        if (img[i] != 0xff) return die("the last 4096 bytes of IN are not erased padding (0xFF): content too large, or already signed");

    uint8_t seed[32], sk[64], pk[32];
    if (read_secret(key, seed)) return 1;
    crypto_ed25519_key_pair(sk, pk, seed);

    aksg_t a;
    memset(&a, 0, sizeof(a));
    snprintf(a.board, sizeof(a.board), "%s", board);
    snprintf(a.version, sizeof(a.version), "%s", version);
    a.covered = (uint32_t)(size - AKSG_TRAILER);
    a.counter = (uint32_t)counter;
    aksg_key_id(pk, a.key_id);
    crypto_sha512(a.hash, img, a.covered);
    uint8_t *t = img + a.covered;
    memset(t, 0, AKSG_TRAILER);
    aksg_header(&a, t);
    crypto_ed25519_sign(a.sig, sk, t, AKSG_SIGNED);
    crypto_wipe(sk, sizeof(sk));
    memcpy(t + AKSG_SIGNED, a.sig, 64);

    /* Check what will be written, through the same parser the camera uses. */
    aksg_t b;
    const char *why;
    if (aksg_parse(t, &b, &why) || aksg_check_sig(&b, pk) || memcmp(b.hash, a.hash, 64))
        return die("self-check of the signed image failed");

    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%s.tmp", out);
    f = fopen(tmp, "wb");
    if (!f || fwrite(img, 1, size, f) != size || fflush(f) || fsync(fileno(f)) || fclose(f) || rename(tmp, out))
        return die("cannot write OUT");
    free(img);
    char kid[17], h[129];
    aksg_hex(a.key_id, 8, kid);
    aksg_hex(a.hash, 64, h);
    printf("signed board=%s version=%s counter=%u key=%s sha512=%s\n", a.board, a.version, (unsigned)a.counter, kid, h);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "keygen")) return keygen(argv[2], argv[3]);
    if (argc == 3 && !strcmp(argv[1], "pub")) {
        uint8_t seed[32], sk[64], pk[32];
        char hex[65];
        if (read_secret(argv[2], seed)) return 1;
        crypto_ed25519_key_pair(sk, pk, seed);
        crypto_wipe(sk, sizeof(sk));
        aksg_hex(pk, 32, hex);
        printf("%s\n", hex);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "sign")) return sign(argc - 2, argv + 2);
    fprintf(stderr, "usage: openlsc-sign keygen SECRET PUB | pub SECRET|- | sign --board B --version V --counter N --key SECRET|- IN OUT\n");
    return 2;
}
