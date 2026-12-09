# Roadmap: known gaps

Only items that are still open in the code or have never been checked on hardware. Items that were fixed are not listed.
Priorities: **P0** blocks calling a release stable or secure; **P1** important; **P2** nice to have. "HW" means a real
camera is needed to close it.

Status: this file is a list of gaps, not a promise or a schedule.

## 1. Release and trust

| Pri | Gap | Detail |
|---|---|---|
| P0 | No kit signing key | The repository holds no allowed-signers file for kits, so a signed kit cannot be authenticated; `verify_kit.sh` needs `--allow-unsigned` |
| P0 | No published release | Signed official releases, a published installer card image and the browser builder page are planned, not built |
| P1 | No owner keys | Only images signed with the key whose public half is `keys/release-ed25519.pub` pass the camera's signature check; owner keys are planned |
| P1 | Release kit never flashed | No camera has been flashed from a kit built with `make_kit.sh`; installs use images built by `installer/make-card.sh` |
| P2 | Legacy aliases | For Akam installs: the `akam/` SD folder, `/etc/config/akam` (copied to `/etc/config/openlsc` once), `AKAM_MAINTENANCE` and `AKAM_FLASH_I_KNOW` still work, and a migrated camera keeps its MQTT topics and RTSP realm; the aliases are marked for removal at a later release (`tests/openlsc_migrate_test.sh`). The older camyn names are gone |

## 2. Safety and recovery

| Pri | Gap | Detail |
|---|---|---|
| P0 | No bootloader or U-Boot recovery path | Only APP is rewritten. A damaged bootloader, kernel or flash needs an external SPI programmer or UART work; nothing in OpenLSC rebuilds or restores UBOOT, KERNEL, ROOTFS or DTB |
| P0 | A frozen `ak_rtsp` is never restarted | Seen on a 3215672.3 (2026-12-09): frozen for 3 minutes with `SIGSTOP`, no restart. The stock watchdog only restarts a process that exited, and the software stall watchdog (exit 70) runs inside the process, so a deadlock of the whole process leaves the camera without video until a power cycle. A liveness check from outside the process now exists (`openlsc_net.sh` asks 8091, kills after three missed checks, stands aside during a flash), host-tested only: not yet run on a camera. A single wedged thread (the video and RTSP loop on port 554, AE, the control accept loop) or a stalled encoder is the in-process stall watchdog's job (heartbeats, exit 70): host-tested, never triggered on a camera. A process stuck in an uninterruptible kernel wait ignores `SIGKILL`: nothing short of a reboot recovers it, and nothing reboots today. Crash restarts and the respawn backoff passed on the same camera |
| P0 | Restore to stock barely rehearsed | The restore card (the boot loader's card recovery) worked twice on a 3215672.3; not tried on a broken APP or on a 3215672.2. `restore.sh` (indoor, UART) has never run on a camera |
| P1 | A flash from the running camera (network update) that is interrupted half way needs the restore card or UART | The boot loader's card recovery ran twice on a 3215672.3 and never on a broken APP; keep a UART adapter at hand for the first flash |
| P1 | Installer card proven on one camera only | Backup, install and settings-only (on OpenLSC) runs on one 3215672.3; the boot loader's card recovery ran there twice; the solar path and the 3215672.2 are open; see `installer/README.md` |
| P2 | SD firmware update is unsigned | With the maintenance flag on a card, any `*.bin` flashes the camera. Accepted as physical access; no in-camera signature check is planned |
| P2 | Secrets in backups | The CONFIG dump holds the Wi-Fi password, the stream hash and the clear-text copy of the stream password. Backups are private by permissions only |

## 3. Hardware test debt

Never seen on a camera (see `docs/testing-status.md` and `docs/hardware-test-checklists.md`):

| Pri | Item |
|---|---|
| P0 | Wrong Wi-Fi password then corrected; the Wi-Fi supervisor's own repairs (`udhcpc`, `wpa_supplicant` restart) under a real fault. Access point off for 2, 10 and 40 minutes passed on one camera (see testing status) |
| P1 | 72 h soak: RSS, descriptors, threads, `/tmp` size, CPU, with a viewer reconnecting every minute; log caps measured |
| P1 | Day/night over a whole dusk and dawn cycle (only a covered-lens check was done) |
| P1 | Strict `SET` ranges on `ae.*`, `night.*`; debug-mode expiry and the loopback/remote write rule on the final image |
| P1 | Stdout stall: block the console and check that video continues |
| P1 | Two simultaneous RTSP clients with a slow-loris client; a camera on a segment with no route out |
| P1 | Microphone off (`audio.mic_enable=0`) and the capture supervisor |
| P1 | Video bitrate and GOP settings (frame rate is validated) |
| P1 | MQTT end to end with a real broker and Home Assistant (host-tested only), and its RSS |
| P1 | Stack-protector build boot test |
| P2 | Idle wakeups, idle CPU, power draw (the measurement table is empty); Wi-Fi power save experiment |

## 4. Security hardening

| Pri | Gap | Detail |
|---|---|---|
| P1 | No fuzzing of the HTTP parsers | Parsers are bounded and unit-tested, but not fuzzed. Do this before any HTTP service is enabled in a release image |
| P1 | MQTT has no TLS | The broker password travels in clear. A TLS client (for example BearSSL, with a user-provided CA or fingerprint pin) was designed but is not built; it must stay inside the size budget |
| P2 | Hardening flags | Stack protector only on network-facing objects; no PIE (`-static-pie` untried), no static analysis in the test script |
| P2 | RTSP Digest uses MD5 without `qop` | Chosen for client compatibility (VLC/live555, go2rtc). Does not protect against an active attacker on the path |
| P2 | Vendor daemons unaudited | Only `anyka_ipc` is removed from the APP; the stock APP's other binaries and libraries are kept. The process allow-list passed on one camera, but nothing proves the unused ones are inert |

## 5. Features not built

| Pri | Item | Note |
|---|---|---|
| P2 | Sub-stream and extra resolutions | The encoder, ISP crop and DMA pool are sized for 1920x1080 only |
| P2 | Mirror and flip | The ISP flip ioctl number is known; its payload and the sensor register sequence are not |
| P2 | More than one RTSP viewer | One client at a time by design (go2rtc restreams) |
| P1 | Camera web interface | Planned: HTTPS, an admin password, everyday settings, and uploading a signed update. Not built |
| P2 | Snapshot (JPEG) | Planned; no JPEG path yet |
| P2 | Person detection on the indoor camera | The indoor camera has an NPU (`/dev/npu`, the vendor's human-detection model) and person detection on it has worked in a predecessor firmware; OpenLSC has no indoor NPU helper yet (only `firmware/aux/npu-av100`) |
| P2 | Solar power profiles | Planned; today the solar camera reads `autosleep`, `awake_s` and `event_s` from its power settings |
| P2 | On-screen display (timestamp) and time zone | The vendor OSD module is not used; needs a reverse-engineering session and a clock |
| P2 | Hostname change without power cycle | `udhcpc` cannot be restarted live without dropping the address |
| P2 | 30 fps | Tested, refused: the picture is dark and grainy |
| P2 | Image grain against stock | Cause not proven. Candidates: encoder rate-control sub-struct (`venc_rc=stock` untested), sharpening stock re-applies after a switch |

## 6. Platform support

| Pri | Gap |
|---|---|
| P1 | The firmware build runs on Linux; `installer/make-card.sh` runs every step in podman or docker. Used on macOS and in Linux CI only; Windows (WSL2) untested |
| P1 | Only camera model `3215672.3` is validated; the solar `3225730` runs on one unit. The `3215672.2` boards are untested; any other camera is unsupported |
| P2 | Dev-only code in the production daemon: `--grab-then-exit`, the SIGUSR1 frame grab to `/mnt`, the alternate AE (`aec_custom.c`) and Makefile dev variants; the kit ships only `ak_rtsp`, `openlsc-verify`, `camera-relay` and `flash_tool` |
