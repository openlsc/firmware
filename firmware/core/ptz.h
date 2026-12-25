#pragma once
#include <stddef.h>
/* Pan and tilt motors of the LSC 3225730 (AV100 build only; other boards get stubs that answer nothing).
 *
 * The host loses power in every standby, and with it ak_motor's idea of where the motors are; they do not move
 * while unpowered. So the position is saved in /etc/config/openlsc/ptz after a move (at most once per 30 s, and always
 * before a sleep) and handed back to the driver (MOTOR_PARM) at start. The file is removed before the motors turn, so
 * it never holds a position the camera has left. Without a saved position the camera is "uncalibrated" and refuses moves until
 * SET ptz.calibrate 1, which homes both motors against their end stops (MOTOR_RESET, about 30 s) and leaves the
 * view in the middle of both ranges. Ranges and directions: ptz_logic.h.
 *
 * Motion detection is paused (md_pause) while the motors run and for 3 s after, so turning the camera is not
 * reported as movement.
 *
 * Control keys (8091; writes only from the camera itself, which includes the camera relay):
 *   ptz.state      none|uncalibrated|idle|moving|calibrating
 *   ptz.pan, ptz.tilt   current position in motor steps
 *   ptz.range      pan_min,pan_max,tilt_min,tilt_max
 *   SET ptz.move dx,dy     turn by dx (right +) and dy (down +) steps as the picture is shown (flip and mirror
 *                          respected), at most 4096 each; clamped to the ranges. During a move or goto it counts from
 *                          where that one ends, so quick nudges add up
 *   SET ptz.goto pan,tilt  go to a position (motor steps), clamped to the ranges
 *   SET ptz.run dx,dy      keep turning in the direction given by the signs (-1, 0, 1 each, picture terms) until
 *                          SET ptz.stop, a range end, or 1.5 s without the same ptz.run again (a held button
 *                          repeats it)
 *   SET ptz.stop 1
 *   SET ptz.calibrate 1 */

/* main(), once the stream is up. Opens the motors, restores the saved position, starts the worker thread. */
void ptz_init(void);

/* Reserve the motors before cutting host power. Automatic sleep retries on
 * the next policy tick if busy. A requested sleep or network recovery drains
 * accepted work while refusing new movement. Release if the host stays up. */
int ptz_prepare_sleep(int drain);
void ptz_cancel_sleep(void);

int  ptz_ctl_get(const char *key, char *out, size_t cap);
/* 0 with "OK ..." in msg, 1 with "ERR ..." in msg, -1 when key is not a ptz key. */
int  ptz_ctl_set(const char *key, const char *val, char *msg, size_t cap);
void ptz_ctl_list(void (*emit)(void *arg, const char *line), void *arg);
