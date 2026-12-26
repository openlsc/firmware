# Media on the AV100: video, audio, talk and pan/tilt

The main program was first written for the indoor AK3918AV130 camera (kernel 4.4.302). This document lists what
differs on the AK3918AV100N of the LSC 3225730 (stock kernel 4.4.282), how the encoder is brought up, and the
measured behaviour of audio, talk and the motors. Measurements are from one camera.

The comparison was made by looking up every ioctl number the main program uses in the stock `app_media`, the AV100
kernel image and `ak_pcm.ko`, and by reading struct layouts from the stock `ak_venc_open_ex` and the AV130 SDK.

## Same as the indoor camera

- Device nodes: `/dev/isp-param-0`, `/dev/v4l-subdev0`, `/dev/video-0-{0,1,2}`, `/dev/venc`, `/dev/venc-chn%d`,
  `/dev/pcmC0D0{c,p,l}` (the AV100 also has `-1` nodes for a second sensor, unused).
- The ISP tunnel ioctl `0xc0cc5616` (204 bytes) and all 60 ISP inner commands in use (sensor register access, AE,
  WB, 3D-NR statistics, flip/mirror). Sensor init `0x40085301`.
- V4L2 buffer path (REQBUFS, QUERYBUF, QBUF, DQBUF, STREAMON, STREAMOFF), the VI tunnel, S_FMT and S_CROP.
- VENC QUERY_DMA (84 bytes), CREATE/DELETE_POOL, BIND_VI_CHN (20 bytes), ACTIVATE/DEACTIVATE, GET/RELEASE_STREAM.
- VENC rate control: VBR+ (`rc_mode` 5) with the same qp/kbps fields; the 32-byte RC block and the smart block are
  the same.
- The ISP tuning file format: `216-15fps-mo.conf` (SC431AI) has version 7, a day and a night subfile, and all 24
  module sizes identical to the indoor camera's file, so the same loader and fixed in-module offsets apply. Only
  the sensor register section differs in size; it goes to the sensor subdevice unchanged.
- `ak_pcm`: GET_PARS `0x401c50e0`, SET/GET_RATE `0x800450ea`, the state ioctls and `0x40045030`.

## AV100 differences

| Item | AV100 |
|---|---|
| VENC CREATE_ENC | `0x405c56e0` with a **92-byte** request: the indoor 96-byte layout without its 4-byte gap in the encoder config. `chn_id` +0, encoder config +0x04..+0x2f, smart +0x30, `rc_flag` +0x38, rc +0x3c. The size follows the kernel build. |
| VENC QUERY_CHN | `0x405c56ce` (92 bytes) |
| VI CROPCAP | only the read-write form `0xc02c563a` exists; the write-only form fails (non-fatal) |
| Main stream | 2560 × 1440 at 15 fps, tuning file `/mnt/216-15fps-mo.conf` |
| VI buffers | main channel `block_num` 3 (see below) |
| Kernel patches | none: the indoor build's fixed-address kernel patch through `/dev/mem` must not run on 4.4.282 |
| Kernel modules | ISP, sensor and VENC are built into the kernel; nothing to insert or remove |
| `/dev/watchdog` | never opened (it would arm the 10 s `ak_top_wdt`) |
| Heartbeat | OSLINK 0xb0 every second, or the AIC resets the host ([oslink.md](oslink.md#heartbeat)) |
| Speaker | `ak_pcm` 1.1.20 has no SET_SPEAKER ioctl; the amplifier is a GPIO |
| RTSP port | 8554 (the AIC filters low inbound ports) |

**VI block count.** The driver splits one frame (W × H × 3/2) into `slice_num` slices regardless of the buffer size
setting, so `block_num` must not exceed `slice_num`. With `block_num` 4, VI STREAMON fails with EINVAL and dmesg
reports `camera_calc_block_num chn#0 buf too small`. A larger buffer does not help; `block_num` 3 does.

**Orientation.** The SC431AI powers up rotated 180°, and each day/night ISP reload resets it. The AV100 build sends
flip and mirror at start and after every day/night switch; `flip=0 mirror=0` is upright. `video.flip` and
`video.mirror` on the control port apply at once.

**Bitrate.** VBR+ tracks the setting: on 16 s video-only clips, 2048 kbps gave 2.00 Mbps and 1024 kbps gave
1.18 Mbps. Higher rates in the first seconds come from AE hunting. The default is 2048 kbps; `video.bitrate_cfg`
applies after a restart.

**RTSP queue.** The RTSP/TCP send queue is sized for a full encoder-ring frame plus framing overhead. The indoor
256 KiB queue could not admit AV100 keyframes during the lead-in, which stalled the stream for 30 s. Live admission
uses the queue's own space rather than an estimate of the kernel socket buffer.

**3D noise reduction buffer.** The ISP needs a reference buffer of width × height × 15/8 bytes, rounded up to 4096
(6,914,048). The driver allocates it only when a program calls `mmap()` on `/dev/isp-param-0`, and frees it when the
device is closed. Stock `app_fast` maps it between the ISP parameters and the VI channel setup, and the main program does
the same. Without the buffer the kernel logs `isp_3d_dma_overflow` four times per frame and the picture is grainy. In the
same indoor scene, mapping it stopped the messages and lowered the bitrate from 1890 to 805 kbit/s by day and from 1073
to 557 kbit/s in night mode (one camera, rehearsal card).

**Result.** H.264 Main, 2560 × 1440, level 5.0, 15 fps, plus PCM audio. A 30-minute soak with a client pulling
RTSP the whole time ran without restart, with MemAvailable flat at about 16 MB.

## app_fast and the stale encoder

The kernel starts the stock `/mnt/app_fast` from APP2 before init. It brings up the sensor, ISP and VI early and
starts an encoder channel (H.265) for a fast first frame after a PIR wake (fast AE, `/dev/quick_start`).

That channel outlives `app_fast` in the kernel: after SIGKILL, `/proc/venc/stat` still shows channel 0 as H.265
and Active with no process. A new CREATE_ENC then silently reuses it, and the "H.264" stream carries undecodable
H.265. Tearing it down by hand (DEACTIVATE, UNBIND_VI_CHN `0x400456f4`, CLOSE_ENC `0x400456eb`) makes the next
CREATE_ENC hang in the kernel with a flood of `isp_3d_dma_overflow`, because app_fast's pool and ISP state are
still allocated.

What works: kill `app_fast` (and, on stock, `app_media`) and wait. The kernel drops the channel within about
1 s (line 4 of `/proc/venc/stat` becomes empty). Then the main program starts its own encoder cleanly. OpenLSC's
`main.sh` does exactly this.

## Wake to first frame

Measured after a deep sleep and a PIR wake (0x93), times in host uptime:

| Step | Time |
|---|---|
| boot script running (stock rcS) | about 6.6 s |
| `app_fast` gone, main program started | about 8.3 s |
| first encoded frame (an I-frame, decodable H.264) | about 9.1–9.3 s |
| network up (Wi-Fi connect sent at wake) | about 17.5 s |

The sensor was still warm from `app_fast` in these runs. Time before uptime 0 (AIC power-up, U-Boot, kernel
decompression) is not measured, and dmesg's earliest lines are overwritten by 1 Hz SDIO driver messages. AE
convergence of the first frames is not characterised. Wi-Fi is the slow part, because the AIC is not associated
after a deep sleep (see [oslink.md](oslink.md#wi-fi-and-the-network-path)).

## Lights and night mode

IR-cut, IR LEDs and the white LED are GPIOs (table in [hardware.md](hardware.md#gpio-map)). The main program's
night mode (`night.mode night|day|auto`) pulses the IR-cut A/B lines for 0.2 s and switches IR_EN and LED_PWM. In
night mode the picture is black and white with GPIO 2 and 48 high; in day mode it is colour with all low. Whether
the filter physically moves is not confirmed (black and white hides it).
## Speaker

GPIO 98 is set to 1 once at start and left on. GPIO 37 enables the amplifier: 1 while playing, 0 when idle (stock
writes 1 to enable although the device tree marks the pin active-low). The main program does the same; a test
tone (`audio.out_test 1`) is audible and GPIO 37 returns to 0 within 3 s.

## Talk (two-way audio)

The main program offers the ONVIF backchannel (`Require: www.onvif.org/ver20/backchannel`) for push-to-talk.

- The backchannel needs the RTSP password, except for a client connected from loopback. The relay client in
  `firmware/relay` connects from loopback, so a remote viewer can talk through the relay without the camera
  exposing an unauthenticated backchannel on the LAN. The once-a-second authentication check of a playing client
  uses the same rule.
- When talk is unavailable (`audio.talk_enable=0` or no speaker), the stream is served without the talk track
  instead of answering 551. Some clients (go2rtc) retry a 551 on the same connection, get EOF and keep the dead
  connection; through the relay, which carries one RTSP connection, that left the camera without video.
- A relay consumer should end a relayed RTSP stream after a period with no bytes from the camera (20 s works), so
  that a camera that dropped the stream or fell asleep does not hold the single RTSP slot.

## Pan and tilt

`ak_motor.ko` (loaded by `main.sh`) provides `/dev/motor0` and `/dev/motor1` with the SDK ioctls (magic `'m'`).
Stock sets the motor parameters at run time; the device tree values (512/4096) are not what runs.

| | motor0: tilt | motor1: pan |
|---|---|---|
| Speed (stock) | 300 Hz (about 26°/s) | 600 Hz (about 52°/s) |
| Steps per turn | 4096 | 4096 |
| Driver range | 0–1600, boundary 50 | 0–3750 (about 330°), boundary 0 |
| Direction | + = forward/down, − = up/back | + shifts the scene right in the picture |

**Tilt.** MOTOR_RESET (argument `struct motor_reset_data`) takes about 11 s: it drives into the forward end stop,
calls that 1600, and backs off to 800 (pointing up and back). The back end stop is at about 430. **The usable tilt
range after a reset is about 430–1600 (about 1170 steps, 100°).** Moves into an end stop stall silently while the
driver's position keeps counting, which shifts the coordinate frame; this shows as drift. The driver also refuses
to go below its boundary (50) without an error.

Within the range the tilt is repeatable: three 800 ↔ 1400 cycles at 150 Hz returned to the same view (frame
similarity equal to two grabs without moving). Only the first frame after a reset differs slightly. OpenLSC limits tilt to 450–1580 steps at 150 Hz.

**Pan.** A ±200 round trip returns to exactly the same view. The pan end stops are not measured.

Grab frames at least 5 s after a move; an RTSP grab right after a move can show a frame from before it.

### Position and sleep

A normal boot restores the saved position without moving the motors. If no valid position exists, use
`SET ptz.calibrate 1` before moving. While calibration is queued or running the camera refuses another
calibration and other motor commands. Failed homing or untrustworthy final coordinates leave the camera
uncalibrated. The worker removes stale saved coordinates and logs any filesystem error.

The worker removes the saved position before it turns the motors and saves the new one after the move. To
limit flash wear it saves at most once per 30 s: a position reached sooner stays in RAM until the 30 s are
over or the camera goes to sleep. If `ak_rtsp` crashes, the power fails or `/sbin/reboot` runs before that,
the camera starts uncalibrated instead of with a wrong position. A failed write leaves the current motor
reference usable.

A `ptz.move` sent during another move counts from where that move ends, so quick nudges add up. After a stop
or a held turn (`ptz.run`) it counts from the real position.

Automatic sleep waits for queued moves, calibration and the final write, even without a live viewer.
An explicit sleep request or network recovery blocks new moves while accepted work finishes and is saved. After four
minutes of stalled motor work the camera logs a warning and allows sleep to protect the battery. If
standby fails and the host remains awake, it accepts commands again.

## Open

- Cold sensor start without `app_fast`, and its first-frame time.
- DEACTIVATE of a stale channel returns EFAULT at start (harmless so far).
- A segfault in the VI error path, and a slow-client crash seen once and not reproduced.
- Whether the IR-cut filter moves; automatic day/night in real darkness; a control for the white LED.
- Pan end stops.
