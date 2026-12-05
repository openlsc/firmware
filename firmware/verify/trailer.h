/* Signed image trailer (OTA and card images, both boards).
 *
 * An image is exactly the partition size of its board. Its last 4096 bytes are the trailer:
 *
 *   off  size  field
 *     0     4  magic "AKSG"
 *     4     1  format (1)
 *     5     3  reserved, zero
 *     8     8  board, NUL padded ("av130" indoor, "av100" solar)
 *    16     4  covered length, little endian (= image size - 4096)
 *    20     4  release counter, little endian (only ever goes up)
 *    24    32  version string, NUL padded (printable ASCII)
 *    56     8  key id: first 8 bytes of SHA-512(public key)
 *    64    64  SHA-512 of the covered bytes (the image without the trailer)
 *   128    64  ed25519 signature (RFC 8032) over bytes 0..127
 *   192  3904  zero
 *
 * The covered part is the whole filesystem image plus its padding, so the signature also fixes the padding. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define AKSG_TRAILER   4096
#define AKSG_SIGNED    128   /* bytes the signature covers */
#define AKSG_HDR       192   /* bytes with content; the rest of the trailer is zero */
#define AKSG_VERSION   32
#define AKSG_BOARD     8

typedef struct {
    char     board[AKSG_BOARD + 1];
    uint32_t covered;
    uint32_t counter;
    char     version[AKSG_VERSION + 1];
    uint8_t  key_id[8];
    uint8_t  hash[64];
    uint8_t  sig[64];
} aksg_t;

/* Partition size of a board, 0 when the board is unknown. */
size_t aksg_board_size(const char *board);

/* Key id of a public key. */
void aksg_key_id(const uint8_t pub[32], uint8_t id[8]);

/* Parse a trailer (AKSG_TRAILER bytes). 0 on success, else a short reason in *why. Checks the layout only, not
 * the signature or the hash. */
int aksg_parse(const uint8_t t[AKSG_TRAILER], aksg_t *out, const char **why);

/* Serialise the signed part (bytes 0..127) of a trailer. */
void aksg_header(const aksg_t *a, uint8_t out[AKSG_SIGNED]);

/* Check the signature against one public key: 0 when it is valid. */
int aksg_check_sig(const aksg_t *a, const uint8_t pub[32]);

/* Read a 64-hex-digit public key (an optional trailing newline or "# comment" line allowed). 0 on success. */
int aksg_parse_pub(const char *text, uint8_t pub[32]);

/* Lowercase hex of n bytes into out (2n+1). */
void aksg_hex(const uint8_t *b, size_t n, char *out);
