#pragma once
/* The wall clock of a camera without an RTC of its own (the LSC 3225730 battery camera, AV100 build).
 *
 * Stock took the time from its cloud and kept it in the AIC8800 supervisor, whose clock survives deep sleep and SoC
 * reboots and is lost only with the power (docs/av100/oslink.md: GET_TIME 0x23, SET_TIME 0x33).
 * This module does the same with NTP in the cloud's place:
 *   timesync_boot()     right after the AIC link is up: the AIC's time, when it has one, becomes the system clock;
 *   timesync_network()  once the network is up: asks the NTP servers in TIMESYNC_NTP_FILE ("server=NAME" lines, the
 *                       file openlsc_ntp.sh writes on the mains cameras; at most 3), sets the system clock and writes
 *                       the time back to the AIC when the AIC's differs by more than 2 s.
 * Without the file no packet is sent. The SNTP reply is not authenticated: it must echo the random transmit
 * timestamp of the request (an off-path sender cannot guess it), come from a synchronised server and carry a time
 * from 2024 to 2099. Anything on the path to the server can still lie about the time. */
#include <stddef.h>
#include <stdint.h>

#ifndef TIMESYNC_NTP_FILE
#define TIMESYNC_NTP_FILE "/etc/config/openlsc/ntp"
#endif
#define TIMESYNC_MIN_EPOCH 1704067200LL   /* 2024-01-01 UTC: the same "believable" line as sys.time_set */
#define TIMESYNC_MAX_EPOCH 4102444800LL   /* 2100-01-01 UTC */
#define TIMESYNC_SERVERS   3
#define TIMESYNC_NAME_MAX  64

typedef struct {
    int     (*aic_get)(uint32_t *epoch);                 /* NULL: no supervisor clock */
    int     (*aic_set)(uint32_t epoch, uint32_t offset_s);
    int     (*set_clock)(int64_t sec, long usec);        /* 0 or -1 */
    int64_t (*now)(void);                                /* wall clock, seconds */
    int     ntp_port;                                    /* 123; tests use another */
    int     ntp_timeout_ms;                              /* per query */
} timesync_ops_t;
extern timesync_ops_t timesync_ops;

/* 48-byte client request; nonce (8 bytes) goes out as the transmit timestamp. */
void sntp_request(uint8_t pkt[48], const uint8_t nonce[8]);
/* Checks a reply to the request with that nonce. 0 and the server's transmit time (Unix seconds, microseconds), or
 * -1. */
int  sntp_parse(const uint8_t *pkt, size_t len, const uint8_t nonce[8], int64_t *sec, long *usec);
/* One exchange with an IPv4 address or a name. 0 and the time, corrected by half the round trip, or -1. */
int  sntp_query(const char *server, int port, int timeout_ms, int64_t *sec, long *usec);
/* "server=NAME" lines of path into names; returns how many (0 when the file is absent). Names are checked:
 * letters, digits, '.', '-', at most TIMESYNC_NAME_MAX - 1 characters. */
int  timesync_servers(const char *path, char names[TIMESYNC_SERVERS][TIMESYNC_NAME_MAX]);

/* Replaces the servers in path with those of list ("a,b,c", at most TIMESYNC_SERVERS, the same name rules); an empty
 * list or "off" removes the file, which turns NTP off. Returns the number written, or -1 (nothing changed). */
int  timesync_write_servers(const char *path, const char *list);

void timesync_boot(void);
void timesync_network(void);
/* Where the clock came from in this run: "none", "aic" or "ntp". */
const char *timesync_source(void);
