/* Host test of firmware/verify: Monocypher's ed25519 against RFC 8032 section 7.1 and SHA-512 against FIPS 180-2,
 * then the trailer parser and signature check. Built by tests/verify_test.sh. */
#include <stdio.h>
#include <string.h>

#include "monocypher/monocypher-ed25519.h"
#include "monocypher/monocypher.h"
#include "trailer.h"

static int g_failed;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_failed++; } } while (0)

static void unhex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) { unsigned v; sscanf(s + 2 * i, "%2x", &v); out[i] = (uint8_t)v; }
}

static const struct { const char *sk, *pk, *msg, *sig; } RFC8032[] = {
    { "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
      "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
      "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
    { "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
      "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
      "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
    { "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
      "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
      "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a" },
};

static void test_vectors(void)
{
    for (size_t i = 0; i < sizeof(RFC8032) / sizeof(RFC8032[0]); i++) {
        uint8_t seed[32], sk[64], pk[32], want_pk[32], msg[2], sig[64], want_sig[64];
        size_t mlen = strlen(RFC8032[i].msg) / 2;
        unhex(RFC8032[i].sk, seed, 32);
        unhex(RFC8032[i].pk, want_pk, 32);
        unhex(RFC8032[i].msg, msg, mlen);
        unhex(RFC8032[i].sig, want_sig, 64);
        crypto_ed25519_key_pair(sk, pk, seed);
        CHECK(!memcmp(pk, want_pk, 32));
        crypto_ed25519_sign(sig, sk, msg, mlen);
        CHECK(!memcmp(sig, want_sig, 64));
        CHECK(crypto_ed25519_check(want_sig, want_pk, msg, mlen) == 0);
        want_sig[5] ^= 1;
        CHECK(crypto_ed25519_check(want_sig, want_pk, msg, mlen) != 0);
    }
    uint8_t h[64], want[64];
    crypto_sha512(h, (const uint8_t *)"abc", 3);
    unhex("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", want, 64);
    CHECK(!memcmp(h, want, 64));
}

static void make_trailer(uint8_t t[AKSG_TRAILER], const uint8_t sk[64], const uint8_t pk[32], aksg_t *a)
{
    memset(a, 0, sizeof(*a));
    strcpy(a->board, "av130");
    strcpy(a->version, "v1.2.3-test");
    a->covered = 5242880 - 4096;
    a->counter = 7;
    aksg_key_id(pk, a->key_id);
    memset(a->hash, 0x5a, 64);
    memset(t, 0, AKSG_TRAILER);
    aksg_header(a, t);
    crypto_ed25519_sign(a->sig, sk, t, AKSG_SIGNED);
    memcpy(t + AKSG_SIGNED, a->sig, 64);
}

static void test_trailer(void)
{
    uint8_t seed[32], sk[64], pk[32], other_pk[32], t[AKSG_TRAILER], u[AKSG_TRAILER];
    aksg_t a, b;
    const char *why;
    memset(seed, 1, 32);
    crypto_ed25519_key_pair(sk, pk, seed);
    memset(seed, 2, 32);
    { uint8_t sk2[64]; crypto_ed25519_key_pair(sk2, other_pk, seed); }

    CHECK(aksg_board_size("av130") == 5242880);
    CHECK(aksg_board_size("av100") == 4374528);
    CHECK(aksg_board_size("av13") == 0 && aksg_board_size(NULL) == 0);

    make_trailer(t, sk, pk, &a);
    CHECK(aksg_parse(t, &b, &why) == 0);
    CHECK(!strcmp(b.board, "av130") && !strcmp(b.version, "v1.2.3-test") && b.counter == 7 && b.covered == 5242880 - 4096);
    CHECK(aksg_check_sig(&b, pk) == 0);
    CHECK(aksg_check_sig(&b, other_pk) != 0);

    /* every signed byte matters */
    for (size_t i = 0; i < AKSG_SIGNED; i++) {
        if (i >= 5 && i < 8) continue;   /* reserved: refused by the parser, tested below */
        memcpy(u, t, sizeof(u));
        u[i] ^= 0x01;
        if (aksg_parse(u, &b, &why) == 0) CHECK(aksg_check_sig(&b, pk) != 0);
    }
    memcpy(u, t, sizeof(u)); u[0] = 'X';           CHECK(aksg_parse(u, &b, &why) != 0);
    memcpy(u, t, sizeof(u)); u[4] = 2;             CHECK(aksg_parse(u, &b, &why) != 0);
    memcpy(u, t, sizeof(u)); u[6] = 1;             CHECK(aksg_parse(u, &b, &why) != 0);
    memcpy(u, t, sizeof(u)); u[AKSG_HDR] = 1;      CHECK(aksg_parse(u, &b, &why) != 0);
    memcpy(u, t, sizeof(u)); u[4095] = 1;          CHECK(aksg_parse(u, &b, &why) != 0);
    memcpy(u, t, sizeof(u)); memset(u + 8, 0, 8);  CHECK(aksg_parse(u, &b, &why) != 0);   /* empty board */
    memcpy(u, t, sizeof(u)); u[8 + 6] = 'x';       CHECK(aksg_parse(u, &b, &why) != 0);   /* text after the NUL */
    memcpy(u, t, sizeof(u)); u[24] = ' ';          CHECK(aksg_parse(u, &b, &why) != 0);   /* space in version */

    uint8_t p[32];
    CHECK(aksg_parse_pub("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a\n", p) == 0);
    CHECK(aksg_parse_pub("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a # release 1\n", p) == 0);
    CHECK(aksg_parse_pub("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f70751", p) != 0);
    CHECK(aksg_parse_pub("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a00", p) != 0);
    CHECK(aksg_parse_pub("g75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", p) != 0);
}

int main(void)
{
    test_vectors();
    test_trailer();
    if (g_failed) { fprintf(stderr, "verify_test: %d FAILED\n", g_failed); return 1; }
    printf("verify_test: OK\n");
    return 0;
}
