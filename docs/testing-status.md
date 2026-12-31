# Testing status: what was tested, and where

This page separates three levels of evidence, so you know what to trust:

- **Host tests:** the `tests/*.sh` scripts, run on a PC with fixtures, fake binaries and stubs. They check logic,
  parsing, limits and file formats. They say nothing about the real hardware, the real kernel or real clients.
- **Validated in RAM:** a development build copied to `/tmp` on one camera and run from there, before the final image.
- **Hardware validated:** the flashed image, running on the cameras of [compatible cameras](compatible-cameras.md).

"Not yet" means **not run on a camera**. Checklists to tick on your own camera:
[hardware test checklists](hardware-test-checklists.md).

## Summary of the hardware results

This page covers the indoor camera. The solar camera's tests are in
[firmware/board/av100/TESTING.md](../firmware/board/av100/TESTING.md) and its pages under [av100/](av100/README.md).

Two cameras (LSC Smart Indoor 1080p `3215672.3`) were flashed with a recent image and ran continuously with a home
server pulling RTSP.

- **Video:** 15 fps measured on both cameras (14.9 to 15 fps, 0 encoder errors); 25 fps measured in daylight on one
  (751 frames in 30 s, about 1.4 Mbit/s, 0 skipped frames); night mode correctly drops to 10 fps. A RAM test delivered
  exactly 15, 20, 25 and 30 fps (30 is not offered).
- **Boot and ports:** clean boot after a power cycle; only ports 554 and 8091 listen by default (plus SSH on 22, since removed
  from the image), no UDP listener;
  settings survive a flash.
- **RTSP:** a second client gets 503 while one streams (100 attempts) and the stream is unaffected.
- **Logs:** the kernel log filter works: syslog about 460 KB a day, about 1.5 days kept in RAM.
- **RAM soak** (one camera, 15 minutes): same process throughout, no encoder-stall exit, load about 0.1.
- **Long runs:** cameras on the private predecessor build of the same video server run for days without a restart (one
  seen at 40 hours of uptime, 27 MB free). No dedicated soak with measurements (RSS, descriptors, threads) was run on an
  OpenLSC image; the maintainer judged the long runs sufficient (2026-12-10).

The outdoor 2K (LSC Smart Connect Outdoor 2K, `3225728`) shares the indoor camera's image. Its sensor profile (SC3332) has
host tests only (`sensor_test.sh`, `video_apply_test.sh`); nothing in the matrix below was run on it.

## Matrix

| Feature | Host tests | Hardware | Notes |
|---|---|---|---|
| RTSP H.264 1080p video and microphone (15 fps) | RTSP, RTP, SDP, jitter, TCP pacing tests | Yes, two cameras (VLC, ffmpeg, go2rtc over TCP) | VLC over UDP can freeze behind a client firewall: use TCP |
| RTSP Digest authentication | auth and credential tests | Yes, two cameras | Off by default |
| One RTSP client, 503 for a second | `rtsp_busy_test.sh` | Yes | Use go2rtc in front for several viewers |
| Talk through the speaker (RTSP audio backchannel, ONVIF Streaming Specification Require header) | backchannel, talk, G.711, VAD tests | Yes, two cameras | Needs the video password |
| Microphone off with the speaker on | `audio_sup_test.sh` | Not yet | |
| Status LED, IR LEDs | `leds_test.sh` | Yes: status on, off, auto; IR auto | |
| Automatic day/night switching | night logic and ISP tests | Yes, including the night probe | Long runs across dusk and dawn: not yet |
| Picture settings (brightness, contrast, saturation, sharpness) | `isp_tune_test.sh`, `imgq_test.sh` | In RAM on one camera | Not yet on the final image |
| Frame rate 10, 15, 20, 25 | `video_cfg_test.sh`, `video_apply_test.sh` | 15 and 25 yes; 20 in RAM only | |
| Bitrate and key-frame interval | same | Not yet exercised | Applied at the next video restart |
| Control port 8091, read-only from the network | `control_test.sh`, `ctl_sys_test.sh` | Yes: reads work, `SET` refused remotely | |
| Strict `SET` ranges (`ae.*`, `night.*`, `isp.*`) | `control_test.sh` | Not yet | |
| Debug mode (`openlsc_debug.sh on`) | `openlsc_debug_test.sh` | Not yet on the final image | |
| MQTT client with Home Assistant discovery | codec (with fuzzing), discovery, fake broker tests | **Not yet.** No camera, no real broker | Off by default |
| Opt-in NTP | `openlsc_ntp_test.sh` | Yes, both cameras | The clock starts in 1970 without it |
| First install from a stock camera: backup, `install_with_flash_tool.sh` from a shell on the running stock firmware | `build_from_kit_test.sh`, `flash_guard_test.sh` | Yes, two cameras: backup, flash from the running firmware, boots without the card | Driven at the time by a PC program and toolkit cards that are no longer part of OpenLSC; the install card runs the same flash step |
| Installer card (backup, settings, flash, stock written back on a failed verify) | `installer_setupd_test.sh`, `installer/dev/test_scripts.sh`, `installer/dev/smoke.sh` | The indoor access point on a stock `3215672.2`; on one `3215672.3` the backup card, the install card (three installs) and the restore card (the boot loader's card recovery, twice; the second time as built); a settings-only run on OpenLSC (2026-12-09). The solar path: not yet | [installer card](../installer/README.md#not-proven-on-hardware-yet) |
| Update OpenLSC to OpenLSC (signed network update, `openlsc-ota`) | `ota_test.sh`, `openlsc_ota_indoor_test.sh`, `flash_diff_test.sh`, `flash_guard_test.sh` | Not recorded here | The earlier update over SSH (removed) was validated on two cameras. It needs an image built with the owner's key (`--ota-pub`: `build_firmware_test.sh`, `make_card_test.sh`, `firmware/board/av100/test_app2.py`); an update signed with an owner's key has not been recorded on a camera |
| Kit signing and verification (`sign_kit.sh`, `verify_kit.sh` with `keys/allowed_signers`) | `kit_test.sh` | Does not apply (runs on the PC) | Tested with throwaway keys; no kit has been signed with the project's kit key yet |
| Telnet and FTP off | `patch_service_test.sh`, `no_remote_shell_test.sh` | Yes, two cameras (ports closed; that build also had a runtime watchdog, since removed). Re-run on one `3215672.3` on 2026-12-09 without a card: ports 21, 22, 23, 24 and 80 closed in all 1,610 samples (one every 1 to 2 s from the PC) over a power cycle and three Wi-Fi outages | Seen from the network only: a port bound before Wi-Fi is up cannot be reached anyway |
| Restore card (the boot loader's card recovery writes the original APP) | `installer_card_test.sh` (the two files on the card), `installer/dev/test_scripts.sh` (the check after the write), `make_card_test.sh` | Three times on a `3215672.3`: twice from a running OpenLSC (2026-12-07 files by hand, 2026-12-08 as built), and once (2026-12-10, as built) on an APP broken on purpose (first block and second half erased; the camera never came back until the card): original firmware back, APP md5 equal to the backup | Not on a `3215672.2`. [Details](manual/flash-and-restore.md#card-recovery-by-the-boot-loader) |
| Update card (the boot loader's card recovery writes an OpenLSC image, `make-card.sh update`) | `installer_card_test.sh`, `make_card_test.sh` | One `3215672.3`, 2026-12-10, cards made by hand with the same two files: written over a running OpenLSC (new version and APP md5 confirmed), and over the original firmware the restore card had just written; settings kept both times; then a card built by `make-card.sh update` (image `b883`): written over a running OpenLSC, new version reported, settings kept, back on Wi-Fi about 60 s after power-on, ports 21 to 24 and 80 closed | [Details](manual/flash-and-restore.md#card-recovery-by-the-boot-loader) |
| Restore to stock over UART (`restore.sh`) | `flash_guard_test.sh` | **Never rehearsed** | No guarantee |
| Encoder-stall self-exit (exit 70) | `swdog_test.sh` | In the image; never triggered | Cannot be caused from outside the process |
| Wi-Fi back after the access point was off | `openlsc_net_test.sh` | One `3215672.3`, 2026-12-09: access point off 2, 10 and 40 minutes; the camera associated 8 to 11 s after it came back, had its DHCP address (the same) 4 s later, no restart, video and 8091 back. Wrong Wi-Fi password for 10 minutes (2026-12-10, a temporary profile on the access point): 8 refused attempts, the gaps growing from 15 s to about 2 minutes; logged in again 60 s after the password was right, the same address 17 s later, no restart | The supervisor's own repairs (restart of `udhcpc` or `wpa_supplicant`) were not observed: no shell during the tests, and the retries look like `wpa_supplicant`'s own backoff |
| Wrapper respawn backoff | `wrapper_backoff_test.sh` | One `3215672.3`, 2026-12-09: a crash (`SIGKILL`) restarted in 4.7 s (the stock watchdog's own delay included); `SIGTERM` restarted in 4.0 s and was not counted as a crash; 5 crashes in a row waited 2, 5, 10, 30 and 30 s as designed; no second `wpa_supplicant`, `udhcpc` or Wi-Fi supervisor | Driven by a one-off test card (the card hook running a script as root) |
| A frozen `ak_rtsp` (whole process hung) | `openlsc_net_test.sh` | One `3215672.3`: before the liveness check (2026-12-09), frozen with `SIGSTOP` for 3 minutes, nothing restarted it. With it (`openlsc_net.sh`, image `b879-2b8f287`, 2026-12-10): three missed checks, killed 112.8 s after the freeze, a new video process ready 0.2 s later, no second supervisor or Wi-Fi daemon | A single wedged thread is the stall watchdog's job (next row) |
| Kernel log filter | `klog_test.sh` | Yes | |
| No internet at all (isolated network) | | Not yet | |

## How to run the host tests

```bash
bash tools/build/bootstrap.sh     # once: pinned toolchain (Zig, SmolRTSP, Mbed TLS, BusyBox)
tools/ci/local_check.sh           # shellcheck, every tests/*_test.sh, tracked-file hygiene
bash tests/readme_links_test.sh   # documentation links only
```

A single test runs on its own, for example `bash tests/swdog_test.sh`. Without the bootstrap, tests that need the
pinned BusyBox or compiler print `skip:` and are counted as skipped, not passed.

Known flaky under load: `rtsp_backchannel_test.sh` can fail on a busy
machine (rerun alone). `control_test.sh` and `http_srv_test.sh` use fixed local ports: **do not run two
`local_check.sh` at once**.
