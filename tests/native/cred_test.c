/* Host test of firmware/core/cred.c: the credentials file (format, permissions,
 * reload), the shared failure limiter, the per-peer lockout and the HTTP
 * Digest hook. Real files in a temporary directory.
 * Build/run: tests/cred_test.sh <temp-dir> */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cred.h"
#include "md5.h"
#include "rtsp_auth.h"

static int fails;
#define CHECK(cond, msg) do { if (cond) printf("  ok   - %s\n", msg); \
    else { printf("  FAIL - %s (line %d)\n", msg, __LINE__); fails++; } } while (0)

static char dir[256], cpath[300], apath[300];
static int64_t mono = 1000000000LL;
static int64_t fake_mono(void) { return mono; }
static rtsp_auth_db_t limiter;
static const char *gu(void)
{
    static char u[64];
    return cred_get_user(u, sizeof(u)) ? u : NULL;
}

static void put(const char *path, const char *content, mode_t mode)
{
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { perror("open"); exit(2); }
    if (write(fd, content, strlen(content)) < 0) exit(2);
    fchmod(fd, mode);
    close(fd);
    rename(tmp, path);
}
static void put_creds(const char *user, const char *pass)
{
    char buf[400];
    snprintf(buf, sizeof(buf), "user=%s\npass=%s\n", user, pass);
    put(cpath, buf, 0600);
}
/* every test starts from an empty directory state and a fresh store */
static void fresh(void)
{
    unlink(cpath);
    unlink(apath);
    rtsp_auth_db_init(&limiter, apath);
    cred_init(cpath, &limiter);
    mono += 100000000LL;
}
static void later(void) { mono += 4LL * 1000000; } /* past CRED_RECHECK_US */

static void test_parse(void)
{
    printf("credentials file format\n");
    char u[CRED_USER_MAX + 1], p[CRED_PASS_MAX + 1];
#define PARSE(s) cred_parse((s), strlen(s), u, p)
    CHECK(PARSE("user=viewer\npass=Correct-Horse-9\n") == 0 && !strcmp(u, "viewer") && !strcmp(p, "Correct-Horse-9"), "valid file");
    CHECK(PARSE("user=viewer\npass=Correct-Horse-9") == 0, "no final newline");
    CHECK(PARSE("pass=abcdefgh\nuser=bob.1_@+-\n") == 0 && !strcmp(u, "bob.1_@+-"), "any key order, full user alphabet");
    CHECK(PARSE("# written by openlsc\n\nuser=a\n\npass=b\n") == 0, "comments and blank lines");
    CHECK(PARSE("user=a\npass= a=b #c \n") == 0 && !strcmp(p, " a=b #c "), "password taken literally (spaces, '=', '#')");
    CHECK(PARSE("user=a\npass=pa ss\xc3\xa9\n") == 0, "UTF-8 bytes in the password");
    CHECK(PARSE("user=a\n") != 0, "missing pass");
    CHECK(PARSE("pass=abcdefgh\n") != 0, "missing user");
    CHECK(PARSE("") != 0, "empty file");
    CHECK(PARSE("user=a\nuser=b\npass=c\n") != 0, "duplicate user");
    CHECK(PARSE("user=a\npass=c\npass=d\n") != 0, "duplicate pass");
    CHECK(PARSE("user=a\npass=c\nextra=1\n") != 0, "unknown key");
    CHECK(PARSE("user=a\npass=c\nfoo\n") != 0, "line without '='");
    CHECK(PARSE("user=a\npass=\n") != 0, "empty password");
    CHECK(PARSE("user=\npass=c\n") != 0, "empty user");
    CHECK(PARSE("user=a b\npass=c\n") != 0, "space in the user");
    CHECK(PARSE("user=a:b\npass=c\n") != 0, "colon in the user");
    CHECK(PARSE("user=a\r\npass=c\n") != 0, "CR in the user (not LF-only)");
    CHECK(PARSE("user=a\npass=c\r\n") != 0, "CR in the password");
    CHECK(PARSE("user=a\npass=c\td\n") != 0, "control byte in the password");
    CHECK(PARSE("user=a\npass=c\x7f\n") != 0, "DEL in the password");
    CHECK(PARSE(" user=a\npass=c\n") != 0, "leading space before a key");
    CHECK(PARSE("USER=a\npass=c\n") != 0, "keys are lowercase");
    char big[600];
    memset(big, 'u', sizeof(big));
    memcpy(big, "user=", 5);
    snprintf(big + 5 + CRED_USER_MAX, sizeof(big) - 5 - CRED_USER_MAX, "\npass=c\n");
    CHECK(PARSE(big) == 0, "user of exactly 32 characters");
    snprintf(big + 5 + CRED_USER_MAX + 1, sizeof(big) - 6 - CRED_USER_MAX, "x\npass=c\n");
    CHECK(PARSE(big) != 0, "user of 33 characters");
    char pw[CRED_PASS_MAX + 2];
    memset(pw, 'p', sizeof(pw));
    pw[CRED_PASS_MAX] = '\0';
    char line[400];
    snprintf(line, sizeof(line), "user=a\npass=%s\n", pw);
    CHECK(PARSE(line) == 0, "password of exactly 128 bytes");
    pw[CRED_PASS_MAX] = 'p';
    pw[CRED_PASS_MAX + 1] = '\0';
    snprintf(line, sizeof(line), "user=a\npass=%s\n", pw);
    CHECK(PARSE(line) != 0, "password of 129 bytes");
    memset(big, '#', sizeof(big));
    memcpy(big, "user=a\npass=c\n#", 15);
    CHECK(cred_parse(big, CRED_FILE_MAX, u, p) == 0 && cred_parse(big, CRED_FILE_MAX + 1, u, p) != 0, "file size limit 512");
    CHECK(cred_parse("user=a\0b\npass=c\n", 16, u, p) != 0, "NUL byte");
}

static void test_file(void)
{
    printf("credentials file on disk, permissions, reload\n");
    fresh();
    CHECK(cred_refresh(true) == CRED_ABSENT && !cred_have_plain() && gu() == NULL, "absent file: no plain credentials");
    put_creds("viewer", "Correct-Horse-9");
    CHECK(cred_refresh(true) == CRED_OK && cred_have_plain() && !strcmp(gu(), "viewer"), "valid 0600 file");
    CHECK(cred_problem()[0] == '\0', "no problem reported");

    /* cheap polling: a change inside the recheck interval is not seen */
    put_creds("other", "Correct-Horse-9");
    mono += 1000000;
    CHECK(!strcmp(gu(), "viewer"), "no look at the disk within 3 s");
    later();
    CHECK(!strcmp(gu(), "other"), "change seen after the interval (atomic rename, same size)");

    put_creds("other", "A-much-longer-password-1");
    later();
    CHECK(cred_have_plain(), "new password loaded");
    unlink(cpath);
    later();
    CHECK(cred_refresh(false) == CRED_ABSENT && gu() == NULL, "removal seen: no plain credentials");
    put_creds("back", "Correct-Horse-9");
    later();
    CHECK(!strcmp(gu(), "back"), "file back");

    /* in-place edit that keeps size and inode: mtime must tell */
    FILE *f = fopen(cpath, "r+");
    fseek(f, 5, SEEK_SET);
    fputs("BACK", f);
    fclose(f);
    struct timespec ts[2] = { { 1700000000, 0 }, { 1700000123, 0 } };
    utimensat(AT_FDCWD, cpath, ts, 0);
    later();
    CHECK(!strcmp(gu(), "BACK"), "in-place edit seen through the mtime");

    /* permissions */
    put("x", "", 0600);
    unlink("x");
    char buf[400];
    snprintf(buf, sizeof(buf), "user=v\npass=Correct-Horse-9\n");
    mode_t bad[] = { 0640, 0604, 0644, 0660, 0666, 0777, 0620 };
    int ok = 1;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        put(cpath, buf, bad[i]);
        later();
        if (cred_refresh(true) != CRED_INVALID || cred_have_plain() || gu() != NULL) {
            printf("    mode %o accepted\n", (unsigned)bad[i]);
            ok = 0;
        }
    }
    CHECK(ok, "group/other access refused (fail closed)");
    CHECK(strstr(cred_problem(), "permissions") != NULL, "the problem says permissions, no secret in it");
    CHECK(strstr(cred_problem(), "Correct") == NULL, "problem text never holds the password");
    put(cpath, buf, 0400);
    later();
    CHECK(cred_refresh(true) == CRED_OK, "mode 0400 is fine");
    put(cpath, buf, 0600);
    later();
    CHECK(cred_refresh(false) == CRED_OK, "fixed permissions accepted again");

    put(cpath, "user=v\npass=Correct-Horse-9\nextra=1\n", 0600);
    later();
    CHECK(cred_refresh(false) == CRED_INVALID && strstr(cred_problem(), "format"), "bad format: invalid");
    put(cpath, "", 0600);
    later();
    CHECK(cred_refresh(false) == CRED_INVALID, "empty file: invalid");
    char huge[2000];
    memset(huge, '#', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';
    put(cpath, huge, 0600);
    later();
    CHECK(cred_refresh(false) == CRED_INVALID && strstr(cred_problem(), "large"), "oversized file: invalid");
    unlink(cpath);
    char target[320];
    snprintf(target, sizeof(target), "%s/real", dir);
    put(target, buf, 0600);
    symlink(target, cpath);
    later();
    CHECK(cred_refresh(true) == CRED_INVALID, "a symbolic link is refused");
    unlink(cpath);
    unlink(target);
    mkdir(cpath, 0700);
    later();
    CHECK(cred_refresh(true) == CRED_INVALID, "a directory is refused");
    rmdir(cpath);
    put(cpath, buf, 0600);
    later();
    CHECK(cred_refresh(false) == CRED_OK, "recovers once the file is right");
}

/* M1: per-peer lockout */
static void test_peer(void)
{
    printf("per-peer lockout\n");
    fresh();
    unsigned ms = 99;
    const uint32_t A = 0x0100007f, B = 0x0200007f;
    CHECK(!cred_peer_locked(A, &ms) && ms == 0, "a new peer is not locked");
    for (int i = 0; i < CRED_PEER_FREE_FAILS - 1; i++) cred_peer_failed(A);
    CHECK(!cred_peer_locked(A, NULL), "below the free failures: open");
    cred_peer_failed(A);
    CHECK(cred_peer_locked(A, &ms) && ms == 1000, "third failure: locked for 1 s");
    CHECK(!cred_peer_locked(B, NULL), "another address is unaffected");
    mono += 600000;
    CHECK(cred_peer_locked(A, &ms) && ms == 400, "still locked 600 ms later");
    mono += 450000;
    CHECK(!cred_peer_locked(A, NULL), "unlocked after the penalty");
    cred_peer_failed(A);
    CHECK(cred_peer_locked(A, &ms) && ms == 2000, "next failure: 2 s");
    mono += 2100000;
    for (int i = 0; i < 10; i++) cred_peer_failed(A);
    CHECK(cred_peer_locked(A, &ms) && ms == 16000, "capped at 16 s");
    cred_peer_ok(A);
    CHECK(!cred_peer_locked(A, NULL), "a success forgets the peer");
    cred_peer_failed(A);
    CHECK(!cred_peer_locked(A, NULL), "... and the count restarts");
    for (int i = 0; i < 3; i++) cred_peer_failed(B);
    mono += CRED_PEER_FORGET_US + 20000000;
    CHECK(!cred_peer_locked(B, NULL), "forgotten after a quiet time");
    /* the table is bounded: more addresses than slots replace the least recently failing one */
    for (uint32_t i = 1; i <= CRED_PEERS + 3; i++) for (int k = 0; k < 3; k++) cred_peer_failed(0x0a000000u + i);
    CHECK(cred_peer_locked(0x0a000000u + CRED_PEERS + 3, NULL), "the newest address is tracked beyond the table size");
}

static void hdr_digest(char *out, size_t cap, const char *user, const char *pass, const char *nonce,
                       const char *method, const char *uri)
{
    char ha1[33], resp[33];
    md5_hex_cat(ha1, user, ":" RTSP_AUTH_REALM ":", pass, (char *)NULL);
    rtsp_auth_response(resp, ha1, nonce, "00000001", "abcdef", method, uri);
    snprintf(out, cap, "Digest username=\"%s\", realm=\"openlsc\", nonce=\"%s\", uri=\"%s\", response=\"%s\", "
             "qop=auth, nc=00000001, cnonce=\"abcdef\"", user, nonce, uri, resp);
}

static void test_limiter(void)
{
    printf("shared failure limiter\n");
    fresh();
    char ha1[33], line[128], h[800];
    md5_hex_cat(ha1, "viewer", ":openlsc:", "Correct-Horse-9", (char *)NULL);
    snprintf(line, sizeof(line), "viewer:openlsc:%s\n", ha1);
    put(apath, line, 0600);
    unsigned d[8];
    for (int i = 0; i < 6; i++) {
        d[i] = 0;
        cred_note_failure(&d[i]);
    }
    CHECK(d[0] == 0 && d[1] == 0 && d[2] == 500 && d[3] == 1000 && d[4] == 2000 && d[5] == 2000,
          "delay 0, 0, 500, 1000, 2000 ms as for RTSP");
    CHECK(limiter.global_fails == 6, "the counter is the bound RTSP one");
    rtsp_auth_digest_t dg;
    unsigned dd = 77;
    hdr_digest(h, sizeof(h), "viewer", "Correct-Horse-9", "00112233445566778899aabbccddeeff", "GET", "/x");
    CHECK(cred_check_http_digest("GET", h, strlen(h), &dg, &dd) == 1 && dd == 0 && limiter.global_fails == 0,
          "a success resets the counter");
    for (int i = 0; i < 4; i++) cred_note_failure(&dd);
    CHECK(dd == 1000, "counting again");
    mono += RTSP_AUTH_FAIL_WINDOW_US + 1;
    cred_note_failure(&dd);
    CHECK(dd == 0 && limiter.global_fails == 1, "forgotten after a quiet minute");
    /* failures of an RTSP client count here and back */
    limiter.global_fails = 4;
    limiter.last_fail_us = mono;
    cred_note_failure(&dd);
    CHECK(dd == 2000, "RTSP failures slow down this service");
    CHECK(rtsp_auth_note_failure(&limiter, mono) == 2000 && limiter.global_fails == 6, "its failures slow down RTSP");
    /* delay pointer is optional */
    cred_note_failure(NULL);
    CHECK(limiter.global_fails == 7, "NULL delay_ms is accepted");
    /* no limiter bound: a private one is used */
    cred_init(cpath, NULL);
    cred_note_failure(&dd);
    CHECK(dd == 0 && limiter.global_fails == 7, "an unbound store keeps its own counter");
}

static void test_http_digest(void)
{
    printf("HTTP Digest through rtsp_auth.c\n");
    fresh();
    char nonce[RTSP_AUTH_NONCE_HEX + 1];
    int (*saved_rng)(void *, size_t) = rtsp_auth_rng;
    rtsp_auth_rng = NULL;
    CHECK(rtsp_auth_new_nonce(nonce) != 0, "no random source: no nonce");
    rtsp_auth_rng = saved_rng;
    CHECK(rtsp_auth_new_nonce(nonce) == 0 && strlen(nonce) == RTSP_AUTH_NONCE_HEX, "default generator gives a 32-hex nonce");
    CHECK(cred_auth_enabled() == false, "no htdigest file: RTSP password off");
    char ha1[33], line[128], h[800];
    md5_hex_cat(ha1, "viewer", ":openlsc:", "Correct-Horse-9", (char *)NULL);
    snprintf(line, sizeof(line), "viewer:openlsc:%s\n", ha1);
    put(apath, line, 0600);
    CHECK(cred_auth_enabled() == true, "htdigest file: enabled");
    rtsp_auth_digest_t d;
    unsigned delay = 9;
    hdr_digest(h, sizeof(h), "viewer", "Correct-Horse-9", "00112233445566778899aabbccddeeff", "POST", "/service");
    CHECK(cred_check_http_digest("POST", h, strlen(h), &d, &delay) == 1 && delay == 0, "right login");
    CHECK(!strcmp(d.nonce, "00112233445566778899aabbccddeeff") && d.qop && !strcmp(d.nc, "00000001") &&
          !strcmp(d.cnonce, "abcdef") && !strcmp(d.uri, "/service"), "nonce, nc, cnonce, uri handed to the caller");
    CHECK(cred_check_http_digest("GET", h, strlen(h), &d, &delay) == 0, "method is part of the response");
    hdr_digest(h, sizeof(h), "viewer", "wrong", "00112233445566778899aabbccddeeff", "POST", "/x");
    CHECK(cred_check_http_digest("POST", h, strlen(h), &d, &delay) == 0 && delay == 0 && limiter.global_fails == 2, "wrong password counted");
    CHECK(cred_check_http_digest("POST", h, strlen(h), &d, &delay) == 0 && delay == 500, "and delayed from the third failure");
    CHECK(cred_check_http_digest("POST", "Digest garbage", 14, &d, &delay) == 0, "malformed header");
    CHECK(cred_check_http_digest("POST", "Basic dmlld2VyOnB3", 18, &d, &delay) == 0, "Basic refused");
    unlink(apath);
    hdr_digest(h, sizeof(h), "viewer", "Correct-Horse-9", "00112233445566778899aabbccddeeff", "POST", "/x");
    CHECK(cred_check_http_digest("POST", h, strlen(h), &d, &delay) == 0, "RTSP password off: never a pass through this hook");
    put(apath, "garbage\n", 0600);
    CHECK(cred_auth_enabled() == true && cred_check_http_digest("POST", h, strlen(h), &d, &delay) == 0, "broken htdigest file: fail closed");
    unlink(apath);
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: cred_test TEMPDIR\n"); return 2; }
    snprintf(dir, sizeof(dir), "%s", argv[1]);
    snprintf(cpath, sizeof(cpath), "%s/credentials", dir);
    snprintf(apath, sizeof(apath), "%s/rtsp_auth", dir);
    cred_mono_us = fake_mono;
    test_parse();
    test_file();
    test_limiter();
    test_peer();
    test_http_digest();
    printf("%s\n", fails ? "FAILED" : "all ok");
    return fails ? 1 : 0;
}
