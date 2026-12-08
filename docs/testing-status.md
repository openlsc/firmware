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
| Installer card (backup, settings, flash, stock written back on a failed verify) | `installer_setupd_test.sh`, `installer/dev/test_scripts.sh`, `installer/dev/smoke.sh` | The indoor access point on a stock `3215672.2`; on one `3215672.3` the backup card, the install card (three installs) and the restore card (the boot loader's card recovery, twice; the second time as built). The solar path: not yet | [installer card](../installer/README.md#not-proven-on-hardware-yet) |
| Update OpenLSC to OpenLSC (signed network update, `openlsc-ota`) | `ota_test.sh`, `openlsc_ota_indoor_test.sh`, `flash_diff_test.sh`, `flash_guard_test.sh` | Not recorded here | The earlier update over SSH (removed) was validated on two cameras |
| Telnet and FTP off | `patch_service_test.sh`, `no_remote_shell_test.sh` | Yes, two cameras (ports closed; that build also had a runtime watchdog, since removed) | Not re-run on hardware without the watchdog |
| Restore card (the boot loader's card recovery writes the original APP) | `installer_card_test.sh` (the two files on the card), `installer/dev/test_scripts.sh` (the check after the write), `make_card_test.sh` | Twice on a `3215672.3` (2026-12-07 files by hand, 2026-12-08 as built): original firmware back, APP md5 equal to the backup | Not on a broken APP, not on a `3215672.2`. [Details](manual/flash-and-restore.md#card-recovery-by-the-boot-loader) |
| Restore to stock over UART (`restore.sh`) | `flash_guard_test.sh` | **Never rehearsed** | No guarantee |
| Encoder-stall self-exit, Wi-Fi supervisor | `swdog_test.sh`, `openlsc_net_test.sh` | In the image; never triggered | |
| Wrapper respawn backoff | `wrapper_backoff_test.sh` | Not yet | |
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
