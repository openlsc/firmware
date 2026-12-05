#pragma once
/* Event clips on the SD card (AV100 build; other boards get stubs).
 *
 * Every motion event (md.state: the PIR window after a PIR wake, or pixel motion) is written to the card as a clip,
 * whether or not the server is recording it live, so that an event survives a lost uplink, relay or server. The
 * server fetches the clips it has no recording of when it can reach the camera again and marks them uploaded; an
 * uploaded clip stays on the card. When the card is short of space the oldest uploaded clips are deleted first,
 * then the oldest ones not yet uploaded. Format, names and rules: rec_logic.h.
 *
 *   /tmp/sdcard/openlsc/rec/YYYYMMDD/HHMMSS-NNN.akc     not uploaded yet
 *   /tmp/sdcard/openlsc/rec/YYYYMMDD/HHMMSS-NNN-u.akc   uploaded
 * (akam/ in place of openlsc/ on a card made for Akam installs that has no openlsc/, as main.sh does)
 *
 * A clip starts with the lead-in buffer (preroll.h), so it begins before the trigger, and ends rec.post_s after the
 * motion, or is split after rec.max_s. The video/audio threads only copy into a RAM queue; one writer thread does the
 * SD writes, so a slow card never holds up the encoder.
 *
 * Clip transfer: an HTTP/1.0 server on 127.0.0.1:8092 (loopback only: reached through the camera relay's "files"
 * service), one request per connection:
 *   GET  /rec/list[?pending=1]   one JSON object per line: name, start_ms, dur_ms (-1: not closed), bytes, clock,
 *                                person, closed, uploaded. The clip being written is not listed.
 *   GET  /rec/file?name=NAME     the clip file
 *   POST /rec/mark?name=NAME     marks it uploaded (renamed to -u)
 *
 * Settings, /etc/config/openlsc/rec (key=value): enabled (1), reserve_mb (0 = 5 % of the card, at least 256 MB),
 * post_s (5, 1..60), max_s (60, 10..600; a minute is ~25 MB at the night bitrate). Control keys: rec.enabled, rec.reserve_mb, rec.post_s, rec.max_s
 * (writable, saved), rec.state (off|no_card|idle|recording|full|error), rec.pending, rec.pending_mb, rec.clips,
 * rec.free_mb, rec.total_mb, rec.dropped, rec.rotated.
 *
 * Card health: rec.card = missing|unmounted|readonly|error|repairing|ok, rec.card_errors, rec.fs, rec.fsck (result of
 * the last check: none|ok|fixed|failed:N|no_tool|formatted). The camera's power is cut without warning (standby,
 * AIC reboots), which has damaged FAT on cards before. A card that fails a write, turns read-only or does not mount
 * is checked with fsck.fat / fsck.exfat (when the image has one) once per run, unmounted while it runs.
 * SET rec.repair 1 runs the check on request; SET rec.format erase-all-clips makes a new FAT32 file system (every
 * clip is lost). None of this touches the video path: the producers only copy into RAM, and a writer stuck in a card
 * call keeps nobody awake after 15 s. */
#include <stddef.h>
#include <stdint.h>

#include "preroll.h"

/* main(), once the stream is up: scans the card, starts the writer and the file server. */
void rec_start(void);

/* A video frame from the encoder (RTSP thread). pr is the lead-in ring (NULL when off); in_ring when this frame was
 * just pr_push()ed into it. Cheap when no clip is open. */
void rec_video(pr_t *pr, const uint8_t *data, size_t len, int64_t pts_us, int key, int in_ring);
/* A period of microphone samples (capture thread); t_end_us = CLOCK_MONOTONIC when it was read. */
void rec_audio(const int16_t *samples, size_t n, int64_t t_end_us);

/* Something needs the camera awake: a clip is open, queued data is not on the card yet, or a clip transfer ran in
 * the last 30 s. */
int  rec_busy(void);
/* Clips not uploaded yet. */
int  rec_pending(void);
/* Before a sleep: closes the open clip (fsync) and starts no new one for 30 s. Waits at most timeout_ms. */
void rec_close_sync(int timeout_ms);

int  rec_ctl_get(const char *key, char *out, size_t cap);
/* 0 with "OK ..." in msg, 1 with "ERR ..." in msg, -1 when key is not a rec key. */
int  rec_ctl_set(const char *key, const char *val, char *msg, size_t cap);
void rec_ctl_list(void (*emit)(void *arg, const char *line), void *arg);
