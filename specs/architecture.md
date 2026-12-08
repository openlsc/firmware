# Architecture

OpenLSC replaces only the application layer (the APP partition) of the stock firmware. The stock bootloader, kernel and
root file system keep booting the camera; OpenLSC changes what they start. This file covers the hardware, the flash map,
the boot chain, the processes, the persistent configuration and the cross-cutting limits (RAM, watchdogs, logs, time).

Status: **hardware-validated** on two cameras of model `3215672.3` (see [roadmap.md](roadmap.md) for what was never
run). Sections that are host-tested only say so.

## 1. Hardware

| Item | Value |
|---|---|
| Camera | LSC Smart Indoor 1080p, article `3215672.3`, board SI `D26228` (the only validated model) |
| SoC | Anyka AK3918AV130, ARM926EJ-S (ARMv5TE, single core, no FPU, no NEON) |
| RAM | 64 MiB, about 40 MiB usable by user space |
| Flash | 8 MiB SPI NOR (`XM25QH64D` or a Winbond equivalent), 8 MTD partitions |
| Image sensor | GalaxyCore GC20C3, 2 MP, I2C; device nodes `/dev/isp-param-0`, `/dev/v4l-subdev0`, `/dev/video-0-0`, `-0-1`, `-0-2` |
| Video encoder | Vendor VENC (`/dev/venc`, `/dev/venc-chn0`), H.264 |
| Audio | Capture `/dev/pcmC0D0c`, playback `/dev/pcmC0D0p` (vendor `ak_pcm` driver), speaker amplifier switched through the driver |
| Wi-Fi | Altobeam ATBM6012BX / `atbm6x3x` over USB, interface `wlan0`, `wpa_supplicant` with `-Dnl80211` |
| Front LED | Kernel LED class device `/sys/class/leds/state_led` (blue, on/off only) |
| IR LEDs | GPIO 70, active high |
| IR-cut filter | GPIO 65 and 66 (solenoid, pulse driven) |
| Kernel | Linux 4.4.302-cip94 (vendor build), BusyBox 1.30.1, no RTC |
| Toolchain | Zig 0.14.1 (`zig cc`, target `arm-linux-musleabi`, `-mcpu=arm926ej_s`), static musl |

The camera has no real-time clock: it boots with a date in the past (see section 8).

## 2. Flash map

| MTD | Name | Offset | Size (bytes) | Type | OpenLSC |
|---|---|---|---|---|---|
| mtd0 | UBOOT | `0x000000` | 204800 | raw | never written |
| mtd1 | ENV | `0x032000` | 4096 | raw | never written by OpenLSC (the boot loader saves `ht_fw_version` here during a card restore) |
| mtd2 | ENVBK | `0x033000` | 4096 | raw | never written |
| mtd3 | DTB | `0x034000` | 65536 | raw | never written |
| mtd4 | KERNEL | `0x044000` | 1572864 | uImage | never written |
| mtd5 | ROOTFS | `0x1c4000` | 1032192 | squashfs (xz) | never written |
| mtd6 | CONFIG | `0x2c0000` | 262144 | JFFS2, read-write, on `/etc/config` | written at run time by OpenLSC (settings, keys, secrets) |
| mtd7 | APP | `0x300000` | 5242880 | squashfs (xz, 128 KiB blocks), on `/usr` | **replaced by the OpenLSC image** |

- The image written to mtd7 MUST be exactly 5,242,880 bytes (squashfs padded with `0x00`). The installer refuses any
  other size.
- The installer card checks that APP is mtd7 of 5 MiB (`0x500000`) and writes nothing on any other layout.
- The stock APP is squashfs with xz, 128 KiB blocks and no BCJ filter. The OpenLSC image uses the same compressor as the
  stock APP it was built from (xz by default; gzip is selectable). The squashfs content is about 2.6 MB, so roughly
  half of the partition is free.
- CONFIG is small (256 KiB). It holds settings and secrets only, never logs and never large files. Every writer uses
  an atomic replace (temporary file, `fsync`, `rename`) and skips the write when the content did not change, to limit
  JFFS2 wear.

## 3. What OpenLSC replaces in the APP partition

| Stock content | OpenLSC |
|---|---|
| `anyka_ipc` (Tuya application: cloud, video, audio, IR, LED) | Removed. Replaced by `ak_rtsp` |
| `_ht_process.ini` with three process entries (`anyka_ipc`, `rtspserver`, `nvtservice`) | One entry that starts `ak_rtsp_wrapper.sh` |
| `sbin/service.sh` (starts Telnet, FTP, SD hooks) | Patched at build time: Telnet/FTP launch lines disabled, SD hooks guarded by a maintenance flag |
| `sbin/ethernet.sh` | Patched: the DHCP host name comes from `openlsc_hostname.sh show` |
| `sbin/drop_caches.sh` (`sleep 5`) | `sleep 60` (fewer wakeups) |
| `sbin/main.sh` (`klogd -n &`) | A loop that runs `ak_rtsp klog` (filtered kernel log), restarts it after a crash (up to 5 in a row; a run over 60 s resets the count; a plain `kill` is not counted) and falls back to stock `klogd` |
| `cmdserver`, `msgserver` | Kept. They are local IPC started from `service.sh`; removing them stalls the boot |

Files added to the image (the single list is `kit/image_files.txt`):

| Image path | Mode | Source |
|---|---|---|
| `bin/ak_rtsp` | 755 | `firmware/core` (stripped) |
| `sbin/ak_rtsp_wrapper.sh` | 755 | `firmware/board/av130/` |
| `sbin/openlsc_net.sh`, `openlsc_ntp.sh`, `openlsc_hostname.sh` | 755 | same |
| `sbin/openlsc_rtsp_auth.sh`, `openlsc_debug.sh`, `openlsc_mqtt.sh` | 755 | same |
| `sbin/openlsc_relay.sh`, `openlsc_wifi_apply.sh`, `bin/openlsc-ota` | 755 | same |
| `bin/camera-relay` | 755 | `firmware/relay` |
| `bin/flash_tool`, `bin/openlsc-verify` | 755 | `firmware/core`, `firmware/verify` |
| `local/openlsc/keys/release.pub` | 644 | `keys/release-ed25519.pub` |
| `local/_ht_process.ini` | 644 | same |
| `local/openlsc/LICENSE.*`, `MANIFEST.txt` | 644 | licence texts and build record |

No private key of any kind is put in the image, and it ships no SSH server: a root shell is only on the UART console or
the maintenance telnet ([network-time-security.md](network-time-security.md)).

## 4. Boot chain and service start

1. U-Boot loads the kernel and DTB; the kernel mounts ROOTFS (read-only squashfs) and runs stock `init`.
2. Stock scripts mount APP on `/usr` and CONFIG on `/etc/config`, run `sensor_driver.sh` (loads `ak_isp`,
   `sensor_gc20c3`, `ak_venc_adapter`, `ak_venc_bridge`, `ak_pcm`; copies the sensor ISP file to
   `/tmp/sensor_isp.conf`), `main.sh` and `service.sh` (patched).
3. The stock `/usr/bin/watchdog` reads `/usr/local/_ht_process.ini`, starts the single entry, and feeds
   `/dev/watchdog`. The entry is:

```ini
[process_0]
name = ak_rtsp_wrapper.sh
param = ""
delay = 0
onvif = 0
```

4. `ak_rtsp_wrapper.sh` (a direct child of the watchdog) runs in this order:
   1. Respawn backoff (section 6).
   2. `openlsc_hostname.sh apply` (kernel host name), then reads the effective name for DHCP (`openlsc` when the helper
      fails).
   3. Background helpers, each detached with output discarded and its exit status ignored:
      `openlsc_net.sh start`, `openlsc_relay.sh start`, and `openlsc_ntp.sh run` only when `/etc/config/openlsc/ntp` exists.
      A helper can never delay or break `ak_rtsp`; each has an anti-duplicate guard (lock directory in `/tmp`).
   4. Wi-Fi bring-up when `/etc/config/wpa_supplicant.conf` exists and no `wpa_supplicant` runs:
      `wpa_supplicant -Dnl80211 -i wlan0 -c /etc/config/wpa_supplicant.conf -B`, then
      `udhcpc -i wlan0 -x hostname:<name> &`, then `touch /tmp/connect_type_wifi`. Plain DHCP only.
      The wrapper does this itself because stock `ethernet.sh` skips Wi-Fi when `/tmp/_ak39_factory.ini` exists.
   5. Runs `/usr/bin/ak_rtsp` in the foreground and records its exit.
5. `ak_rtsp` start order: stdout tee and control port, status LED, software watchdog arm, then ISP/VI/VENC
   initialisation, AE thread, night thread, audio capture, speaker, the MQTT service (if enabled), and the RTSP
   accept loop on port 554. Failure of audio or MQTT MUST NOT stop video.

## 5. Processes in a normal boot

| Process | Role |
|---|---|
| `init`, `syslogd`, kernel threads | Stock |
| `ak_rtsp klog` | Filtered kernel log forwarder (replaces `klogd`) |
| `watchdog` (`/usr/bin/watchdog`) | Stock. Feeds the hardware watchdog and respawns the wrapper. OpenLSC never touches it |
| `ak_rtsp_wrapper.sh` / `ak_rtsp` | Video, audio, control, optional MQTT |
| `wpa_supplicant`, `udhcpc` | Wi-Fi and DHCP |
| `openlsc_net.sh`, optional `openlsc_ntp.sh` | Background helpers |
| optional `openlsc_relay.sh` / `camera-relay` | Camera relay client; runs only with an identity and an address in `/etc/config/openlsc/relay/` (off by default) |
| `cmdserver`, `msgserver` | Stock local IPC (no network listener) |
| `drop_caches.sh` | Stock loop, period 60 s |

`ak_rtsp` threads: main (RTSP accept loop and client session), AE, night, control accept loop (plus up to 4 short
client threads, 64 KiB stack each), stdout log pump, audio capture, audio playback, status LED, software watchdog,
and, only when enabled, MQTT (one thread, asleep until traffic arrives).

`ak_rtsp` is also a multi-call binary: `ak_rtsp klog` runs the kernel log filter, `ak_rtsp ctl <line>` sends one line
to the control port on `127.0.0.1:8091` and prints the reply (used by the helper scripts, so they do not depend on the
BusyBox `nc`).

## 6. Respawn backoff and exit codes

The stock watchdog restarts the wrapper at once (`delay = 0`). The wrapper therefore keeps a crash counter in RAM
(`/tmp/openlsc_respawn`, one line: `count=N total=N last_rc=N last_run=S up=S`):

| Consecutive short runs (`count`) | Wait before the next start |
|---|---|
| 0, 1 | 0 s (a one-off crash recovers at once) |
| 2 | 2 s |
| 3 | 5 s |
| 4 | 10 s |
| 5 or more | 30 s |

- A run of 10 minutes or more is stable and clears `count`.
- Exit codes 143 (SIGTERM) and 130 (SIGINT) mean "stopped on request" and are not counted (the installer restarts the
  video service with `kill`).
- Exit code 70 means the software stall watchdog fired (section 7).
- One line per exit goes to `/tmp/openlsc_wrapper.log` (trimmed to 50 lines when it passes 100) and to syslog when
  `logger` exists.

Status: host-tested only (`tests/wrapper_backoff_test.sh`).

## 7. Watchdogs

| Watchdog | Behaviour |
|---|---|
| Hardware | Stock `watchdog` feeds `/dev/watchdog`. Unchanged |
| Software stall (`swdog.c`) | A thread checks every 1 s. `ak_rtsp` exits with code 70 (the wrapper then restarts it) when: no video frame was fetched from the encoder for 30 s while one is expected (suspended while a client write is blocked or no session issued PLAY); a heartbeat thread (main loop, AE, control accept) was silent for 60 s; the init sequence took longer than 120 s. The first frame gets 60 s of extra grace after arming |
| Network | `openlsc_net.sh` (see [network-time-security.md](network-time-security.md)) |
| Telnet/FTP | Never started: launches removed at build time, checked by `check_no_remote_shell.sh` (no runtime watchdog) |

A process stopped by SIGSTOP or stuck in an uninterruptible kernel wait cannot run the software watchdog; that case is
left to the hardware watchdog.

Status: stall exit is in the flashed image; no real stall was ever seen. Host-tested (`tests/swdog_test.sh`).

## 8. Time

- No RTC: the clock starts in the past (1970 or 2000) until it is set. `sys.time_set` (control port) is 1 once the
  wall clock is 2024-01-01 or later.
- Opt-in NTP (`openlsc_ntp.sh`) sets the clock. It only steps the clock; the video
  stream timestamps use the monotonic clock.
- **time32 shim.** The vendor kernel has no time64 system calls but answers some of them with success without writing
  the result. musl 1.2 calls `clock_gettime64` (syscall 403) first and never falls back, so monotonic timeouts were
  garbage. `firmware/common/time32_shim.c` redefines `clock_gettime`, `__clock_gettime`, `timerfd_settime/gettime` and
  `timerfd_create` with the 32-bit syscalls (263 for `clock_gettime`). It is linked into every binary OpenLSC ships.
  `tools/build/check_time32.sh` disassembles the `.text` section and fails the build if any of syscalls
  403, 405, 408, 409, 410, 411 or 417 is issued.

## 9. Persistent configuration

All files are under `/etc/config/openlsc/` (directory mode 0700) unless noted. Writers use atomic replace and
mode 0600 unless noted. A missing file means the compiled-in default.

| File | Written by | Format | Meaning |
|---|---|---|---|
| `rtsp_auth` | `openlsc_rtsp_auth.sh` | `USER:openlsc:HA1` (one line, htdigest) | RTSP Digest login. Absent = no password |
| `credentials` | `openlsc_rtsp_auth.sh` | `user=NAME` / `pass=PASSWORD` | Clear-text copy of the same login (no service in the image reads it today) |
| `hostname` | `openlsc_hostname.sh` | one line, mode 0644 | Network host name. Absent = `openlsc-XXXX` |
| `mqtt` | `openlsc_mqtt.sh` | key=value | MQTT client settings. Absent = off |
| `mqtt_pass` | `openlsc_mqtt.sh` | one line | Broker password |
| `ntp` | `openlsc_ntp.sh` | `server=NAME` (max 3) | NTP opt-in. Absent = off |
| `video` | `ak_rtsp` | `bitrate=`, `fps=`, `gop=` | Encoder settings (only keys that differ from the default) |
| `picture` | `ak_rtsp` | `brightness=`, `contrast=`, `saturation=`, `sharpness=` | Picture sliders, -50..50 |
| `night` | `ak_rtsp` | `mode=day\|night` | Forced day/night mode. Absent = auto |
| `leds` | `ak_rtsp` | `status=`, `ir_led=` | Status LED and IR LED policy |
| `audio_out` | `ak_rtsp` | `enable`, `volume`, `gain`, `source`, `talk_enable`, `talk_duplex`, `mic_enable` | Speaker, talk and microphone |
| `audio_out.trying` | `ak_rtsp` | marker | Audio crash guard (see [audio.md](audio.md)) |
| `image` | hand or `ak_rtsp` | key=value, `#` comments | Image-quality switches (`wb`, `venc_rc`, `poll`) |
| `relay/` | the installer card or by hand | `ca.pem`, `cert.pem`, `key.pem`, `address`, optional `server-name`, `time-key` | Camera relay identity and address. Absent = the relay client stays off |

Other persistent paths:

| Path | Content |
|---|---|
| `/etc/config/wpa_supplicant.conf` | Wi-Fi credentials (stock location, shared with the vendor scripts) |

A CONFIG backup therefore contains the Wi-Fi password, the RTSP HA1 and the clear-text copy of the stream password. Backups MUST be
kept private.

## 10. RAM files

| Path | Content | Cap |
|---|---|---|
| `/tmp/openlsc_respawn`, `/tmp/openlsc_wrapper.log` | Respawn state, wrapper log | 100 lines, trimmed to 50 |
| `/tmp/openlsc_net.log`, `/tmp/openlsc_ntp.log` | Wi-Fi supervisor, NTP helper | 100 lines, trimmed to 50 |
| `/tmp/openlsc_image` | RAM-only image-quality switches | hand edited |
| `/tmp/openlsc_maintenance` | Marker: the maintenance flag was seen at boot | empty |
| `/tmp/isp_live/isp_blocks.bin` | ISP dump from `img.dump` | about 110 KiB |
| `/tmp/sensor_isp.conf` | Sensor ISP tuning file, copied at boot | 282 KB |

Syslog (3 x 200 KB rotating files) stays in RAM; the kernel log filter keeps it near 460 KB per day (about 1.5 days of
history).

## 11. Logging

- `ak_rtsp` prints to stdout with a bracketed prefix (`[ak_rtsp]`, `[control]`, `[night]`, ...). Stdout is teed
  through a pipe: the real stdout (serial console) always gets the bytes, and complete lines are forwarded as `LOG`
  lines on the control port (see [control-port.md](control-port.md)).
- The tee never blocks any thread. The pipe write end is non-blocking; the console is written through a private
  non-blocking file description, or a zero-timeout `poll` guard. A line that cannot be written is dropped and counted
  (`log.dropped`).
- Logs never contain passwords, HA1 values, private key material, `Authorization` headers or user names typed by clients.
  Request URIs have any `user:pass@` replaced by `***@`.
- Kernel log filter (`ak_rtsp klog`): drops known noise (the vendor LED driver prints a line per brightness write),
  collapses a message repeated within 60 s into one summary line ("message repeated N times"), compares messages after
  removing counter prefixes and replacing digit runs with `#`, and never collapses priorities `crit`, `alert` and
  `emerg` (oops, panic, BUG). Up to 32 distinct messages are tracked. Status: hardware-validated.

## 12. Idle cost

When no client is connected the camera does only: the AE and night polling (100 ms), the audio capture and silent
playback loops, the control accept poll (5 s), the LED thread (500 ms in `auto`, 2 s in `on`/`off`), the software
watchdog (1 s), and the helper loops (`openlsc_net.sh` 30 s, which also caps the `/tmp/openlsc_*.log` files every 60 s). The encoder ring
is drained every 20 ms while no RTSP client is connected so that the next client starts near a key frame.
MQTT adds nothing while off. Wakeup counts and idle CPU are not yet measured (see [roadmap.md](roadmap.md)).
