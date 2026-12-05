/* Credential store for protocols that need the clear-text password (none in
 * the image today), the shared failure limiter, HTTP Digest checks through the
 * htdigest file and a per-peer lockout, for an HTTP service built on
 * http_srv.h. The RTSP Digest login keeps using its htdigest file
 * (rtsp_auth.h); `openlsc_rtsp_auth.sh set-creds` writes both.
 *
 * File /etc/config/openlsc/credentials (CONFIG partition, mode 0600, directory
 * 0700, owned by root or the running user), text, one `key=value` per line,
 * LF line ends, at most CRED_FILE_MAX bytes:
 *     user=NAME        1..32 of A-Z a-z 0-9 . _ @ + -   (same rule as rtsp_auth)
 *     pass=PASSWORD    1..128 bytes, every byte 0x20..0x7e or >= 0x80, taken
 *                      literally up to the end of the line (spaces, '=' and
 *                      '#' belong to it)
 * Blank lines and lines starting with '#' are ignored. Both keys are required,
 * each once, no other key: anything else makes the file invalid and the plain
 * credentials unavailable (fail closed; the RTSP login is not affected). The file is looked at again when its inode, size or mtime change,
 * checked at most every CRED_RECHECK_US. The password is never logged: this
 * module prints nothing at all.
 *
 * Thread safety: state is process-global, one mutex guards every cred_* entry point (lock order: cred, then
 * rtsp_auth). cred_init is called once from main() before the threads start (lazy init under the lock also works).
 * Nothing here sleeps: a failure returns the limiter delay and the CALLER waits or defers the answer.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rtsp_auth.h"

#ifndef CRED_PATH /* tests point it at a temporary file */
#define CRED_PATH "/etc/config/openlsc/credentials"
#endif
#define CRED_USER_MAX RTSP_AUTH_USER_MAX
#define CRED_PASS_MAX 128
#define CRED_FILE_MAX 512
#define CRED_RECHECK_US (3LL * 1000000)
#define CRED_PEERS 8                     /* addresses tracked by the lockout */
#define CRED_PEER_FREE_FAILS 3           /* failures a peer may make before it is locked out */
#define CRED_PEER_FORGET_US (300LL * 1000000)

typedef enum {
    CRED_ABSENT,      /* no file: no plain credentials */
    CRED_OK,          /* valid */
    CRED_INVALID,     /* present but unusable (format, permissions, size, owner) */
} cred_state_t;

/* Clock, replaceable by tests: microseconds, monotonic. */
extern int64_t (*cred_mono_us)(void);

/* Point the store at a file (NULL = CRED_PATH) and forget everything.
 * Optionally bind the failure limiter: the one of the RTSP server
 * (rtsp_auth_shared_db() in rtsp.c) so that RTSP and another service share one
 * counter and one delay; NULL keeps a private one. */
void cred_init(const char *path, rtsp_auth_db_t *limiter);

/* Look at the file again if it is time (or when force). Returns the state. The
 * accessors below call it themselves, so a caller only needs this for status. */
cred_state_t cred_refresh(bool force);
/* Why CRED_INVALID, a fixed text without any secret ("" otherwise). */
const char *cred_problem(void);

/* Copy the user name into out (cap >= 1); false (out empty) when there are no valid plain credentials. */
bool cred_get_user(char *out, size_t cap);
bool cred_have_plain(void);

/* Parse a file's content (exposed for tests): 0 = valid. user and pass receive
 * NUL-terminated copies (sizes CRED_USER_MAX + 1, CRED_PASS_MAX + 1). */
int cred_parse(const char *text, size_t len, char *user, char *pass);

/* HTTP Digest (RFC 2617, MD5, realm openlsc) for a service over HTTP: the htdigest
 * credentials of rtsp_auth.c, no plain password needed. hdr is the value of
 * the Authorization header (not NUL terminated), method the HTTP method.
 * Verifies user, realm, algorithm and response; on success fills *d so that
 * the caller can check its own nonce (issue them with rtsp_auth_new_nonce),
 * nc and uri. Every failure counts in the shared limiter and sets *delay_ms to
 * the time to wait before answering (the caller sleeps or defers; may be NULL);
 * a success resets the counter. Returns 1
 * = credentials good, 0 = refused (also when the RTSP password is off: then
 * the caller does not ask for authentication at all, see cred_auth_enabled). */
int cred_check_http_digest(const char *method, const char *hdr, size_t hdr_len,
                           rtsp_auth_digest_t *d, unsigned *delay_ms);

/* Count one failed attempt in the shared limiter (for callers that reject a request after the credentials passed,
 * e.g. a replayed Digest nonce count or a wrong URI); *delay_ms as in cred_check_http_digest (may be NULL). */
void cred_note_failure(unsigned *delay_ms);

/* False only when the RTSP password is off (no htdigest file). True for a valid file AND for an
 * invalid one (fail closed: authentication is required and nobody passes). */
bool cred_auth_enabled(void);
/* The mode behind it (the htdigest file, re-read): OFF, ON or BROKEN. */
rtsp_auth_mode_t cred_auth_mode(void);

/* Per-peer lockout for a service over HTTP (ip = sin_addr.s_addr). After CRED_PEER_FREE_FAILS failures from one address
 * (counted with cred_peer_failed by the caller, which also covers failures that cred_check_* cannot see) the address
 * is locked for 1, 2, 4, 8, 16 s (growing with each further failure, forgotten after 5 quiet minutes). While
 * cred_peer_locked is true the caller must answer as for a failed login WITHOUT evaluating the credentials, so a
 * correct password gets no earlier answer than a wrong one and a reconnect does not shorten the wait. Other
 * addresses are unaffected. 8 addresses are tracked (the least recently failing one is replaced); cred_peer_ok
 * forgets the address after a success. retry_ms may be NULL. */
bool cred_peer_locked(uint32_t ip, unsigned *retry_ms);
void cred_peer_failed(uint32_t ip);
void cred_peer_ok(uint32_t ip);
