#pragma once
/* Pan and tilt of the LSC 3225730 (AV100 build): the arithmetic and parsing behind ptz.c, without the hardware, so
 * that tests/ptz_logic_test.sh runs it on the host.
 *
 * Positions are ak_motor driver steps (4096 per turn of either motor). Measured on the camera
 * (docs/av100/media.md, 2026-11-27):
 *   tilt, /dev/motor0: + is forward/down. MOTOR_RESET homes against the forward stop, calls it 1600 and backs off to
 *         800; the back stop is at about 430. Usable 450..1580 (about 100 degrees).
 *   pan,  /dev/motor1: + turns the view right, as the picture is shown on the AV100 build (checked on the camera
 *         2026-12-03; the earlier note "the scene shifts right" was seen before the 180 degree sensor turn was
 *         fixed). Stock's driver range is
 *         0..3750 (about 330 degrees); the end stops were not measured, so the whole driver range is used, minus a
 *         small margin. */

#define PTZ_TILT_MIN 450
#define PTZ_TILT_MAX 1580
#define PTZ_PAN_MIN  20
#define PTZ_PAN_MAX  3730

/* Parses "a,b" (decimal integers, optional spaces after the comma) with both numbers in lo..hi. 0, or -1. */
int ptz_parse_pair(const char *s, int lo, int hi, int *a, int *b);

int ptz_clamp(int v, int lo, int hi);

/* A move in picture terms (dx > 0: the view turns right, dy > 0: the view turns down) as motor steps, for a picture
 * shown with the given flip and mirror (orient.h). */
void ptz_view_to_motor(int dx, int dy, int flip, int mirror, int *dpan, int *dtilt);

/* The saved position, /etc/config/openlsc/ptz: "pan=N\ntilt=N\n". parse returns 0 when both are present and inside
 * the usable ranges (the camera has been calibrated and the position is believable), -1 otherwise. */
int ptz_state_parse(const char *text, int *pan, int *tilt);
int ptz_state_format(int pan, int tilt, char *out, int cap);
