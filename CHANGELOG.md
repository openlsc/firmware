# Changelog

All notable changes to OpenLSC (called Akam before the rename) are listed here, in the style of [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
OpenLSC has not been released yet. The two 0.1.0 sections below are Akam's planned first release (firmware and the PC
assistant, which OpenLSC no longer has), never published; they are kept as history. The development history is in the git log.

## [Unreleased]

### Added

- Kit signing: `tools/release/sign_kit.sh` signs a kit's `SHA256SUMS` with the project's kit key and checks the result.
  `kit/verify_kit.sh` trusts `keys/allowed_signers` when no `--allowed-signers` is given. The kit key is separate from
  the image key ([keys/README.md](keys/README.md)). Its fingerprints are also published outside the repository, at
  <https://stepanek.eu/openlsc/>.
- `--ota-pub FILE` (and `--ota-next-pub FILE`) for `build_firmware.sh`, `assemble_from_kit.sh`, `installer/make-card.sh`
  (install, update) and `compose.py`: the builder's own network update key in the image. The secret key has the same
  format as the public one, so a file named `.key`, or readable by its owner only, is refused. `OPENLSC_OTA_PUB` names
  the same file for `make-card.sh`, `build_firmware.sh` and `sign_image.sh` (with `OPENLSC_OTA_KEY` for the secret
  half; `OPENLSC_RELEASE_PUB` and `OPENLSC_RELEASE_KEY` still work).
- Solar camera: a card can write any APP2 of the owner's choice, at their own risk, when the image on the camera is broken
  but still starts. `firmware/board/av100/own_risk_card.py` makes the card; the camera writes nothing unless the image and
  its own kernel and device tree match. Only images built from now on accept such a card
  ([steps and limits](docs/manual/flash-and-restore.md#solar-camera-flash-another-image-at-your-own-risk)).

### Changed (security)

- Images no longer carry the project's update key (`keys/release-ed25519.pub`), neither from the kit nor by default:
  its holder can no longer update a camera someone else built. An image built without `--ota-pub` refuses every network
  update (`error: no release key`) and is updated from a card. **A camera installed before this change still trusts the
  old key**; give it an update card, or an image with your own key, to drop it.

### Changed

- One `ak_rtsp` for every camera of a board. What differs between image sensors (resolution, H.264 level, the frame
  timings by day and at night, the night-mode trigger, the default bitrate, a sensor mounted upside down) is a table,
  `firmware/core/sensor.h`, and `ak_rtsp` picks its entry at start from the sensor module the stock boot loaded. A sensor
  it does not know gets no video (exit 78), and `build_firmware.sh` refuses a stock APP whose sensor is not in the table.
  The indoor camera is unchanged: the same ISP and encoder payloads, byte for byte (`tests/video_apply_test.sh`).
- The model registry `kit/models/` (format 2: adds the stock APP's md5 and the stock firmware version) is the only list
  of known stock firmware: `installer/make-card.sh` and `installer/build-card.py` read it instead of digests of their own.
  An install card writes only over the stock firmware of the model its backup came from, and `make-card.sh` asks for
  `--i-understand-untested` for any record that is not validated. `build-card.py --indoor2-stock` is gone.
- `kit/make_kit.sh` always needs `--model ID`.
- Builds are reproducible: the same commit gives byte-identical programs, kits and camera images (for the same stock
  firmware), whoever builds it and wherever. The build number is now the commit count and every timestamp is the
  commit time (or `SOURCE_DATE_EPOCH`); `tools/ci/repro_check.sh` proves it and runs in CI
  ([docs/manual/reproducible-builds.md](docs/manual/reproducible-builds.md)). The indoor image's file name carries the
  commit time in UTC instead of the build time.

- The project is renamed from Akam to OpenLSC. Programs, helpers and logs on the camera and on the host take the new
  name: `openlsc-verify`, `openlsc-sign`, `openlsc-ota`, `openlsc_npu`, the `openlsc_*.sh` helpers, the
  `openlsc-kit-*` kits, `openlsc.log`, `/usr/local/openlsc`, and `OPENLSC_*` in place of every `AKAM_*` variable.
  The default hostname of a new install is `openlsc-XXXX`, settings live in `/etc/config/openlsc`, the card
  directory is `openlsc/`, the maintenance flag `OPENLSC_MAINTENANCE`, MQTT topics default to `openlsc/<host>` with
  Home Assistant ids `openlsc_<mac>`, and new RTSP credentials use the Digest realm `openlsc`. The image format (the
  AKSG trailer) and the control commands on port 8091 are unchanged. The older camyn aliases are gone.
- `docs/using_akam.md` is now `docs/using_openlsc.md`.

### Changed (installer)

- The installer card's setup page requires the stream login (RTSP user and password); a camera installed from the card
  never serves an open stream.
- The hostname field follows the camera's own rule (not ending with `-`, not only digits) instead of accepting names the
  camera then replaced.
- The indoor form no longer offers person detection (the indoor image has no NPU helper yet).
- The restore card now uses the camera boot loader's own card recovery: the card carries the original APP
  (`usr.sqsh4`) and `ht_recover_fw.conf`, and U-Boot writes the APP at power-on, before anything in the flash runs
  ([docs/manual/flash-and-restore.md](docs/manual/flash-and-restore.md#card-recovery-by-the-boot-loader)). The card's
  setup page only reads the flash back and says whether it matches the backup. Worked twice on a 3215672.3 (once with
  the files placed by hand, once with the card as built).
- The Linux-side restore is removed: `restore-indoor.sh`, the setup page's "Restore the original firmware" and
  `POST /api/restore` are gone. A write from the running camera had hung once and left an APP half-written. The install
  card no longer offers a way back to stock on its page.
- The restore card no longer restores CONFIG and no longer carries the backup folder (no settings, no Wi-Fi password,
  no keys on the card). After a restore the camera is set up again in its original app.

### Fixed

- The indoor image build stopped with "sbin/service.sh is group/other-writable" on stock firmware that ships
  `service.sh` as mode 775 (LSC 3215672.3), and failed under a user umask of 002. The patched `service.sh` is now
  mode 755 and the build sets its own umask.
- Solar camera: the restore script always expected stock 6.10.33, whatever stock APP2 the image was built from, so an
  image built with changed stock hashes refused its owner's backup (issue #24). `compose.py` now makes the script for
  the APP2 it is given, and stops when the image, the script and the backup on the cards do not belong together or when
  the stock ISP tuning file is not the one `main.sh` uses. The solar installer card carries the script and the APP2 too.
  Nothing changes for 6.10.33: same script, same image. **A camera flashed before this keeps its old allowlist.**

### Added

- Migration from Akam installs, on both cameras and in the SD-card installer:
  - indoor camera: `/etc/config/akam` is copied to `/etc/config/openlsc` once at boot (the old directory is kept; a
    failed copy falls back to the old settings and is retried at the next boot). The camera keeps its hostname
    (`akam-XXXX` when none was set), its MQTT base topic and its Home Assistant ids (new `node_prefix` setting).
  - solar camera: the CONFIG partition is only mounted at the new place; a camera with Akam MQTT settings keeps its Home
    Assistant ids.
  - RTSP credentials keep their realm `akam`: ak_rtsp now challenges with the realm stored in the file.
  - Cards made for Akam installs still work: `akam/` is used when there is no `openlsc/`, `AKAM_MAINTENANCE` and
    `AKAM_FLASH_I_KNOW` are still accepted (deprecated). The installer writes the new names, and the Akam names for
    cameras still running an Akam image.

### Removed

Relative to the 0.1.0 entries below:

- The PC assistant (Go) and the bash wizard. Cards are built with `installer/make-card.sh`.
- SSH (Dropbear) and the SSH key login on port 22. There is no remote shell.
- The runtime Telnet and FTP lockdown (the start lines are removed at build time instead).
- `akam-talk`. Talk uses the standard RTSP audio backchannel.
- The ONVIF server and WS-Discovery. Only the ONVIF Require header of the RTSP backchannel remains.
- The `allowed_signers` file and `FUNDING`.
- The restore from Linux on the installer card (`restore-indoor.sh`, `POST /api/restore`, CONFIG restore). The restore
  card now uses the boot loader's card recovery.
- The manual toolkit-card route: the card scripts `tools/sd/` (`sd_card.sh`, `backend_linux.sh`,
  `prepare_first_boot_sd.sh`), `tools/flash_scripts/preflight_check.sh`, their tests, and the docs that backed up or
  flashed a camera through a community toolkit card (`docs/manual/backup-sd.md`, the first flash without UART, the
  first-boot card and the reflash over its telnet). The installer's backup and install cards replace them; the UART
  route stays.

## [firmware 0.1.0] - unreleased

First public release of the Akam camera firmware: open add-ons for the stock firmware of the **LSC Smart Indoor 1080p**
(article `3215672.3`, Anyka AK3918AV130), the one model validated so far (`lsc-indoor-1080p-ak3918`). Experimental:
keep a verified backup of your stock camera before you flash anything.

### Added

- Video and audio over RTSP (H.264 1080p with microphone, 10, 15, 20 or 25 fps), optional Digest login, two-way audio
  through the ONVIF audio backchannel.
- ONVIF-compatible services and WS-Discovery, and MQTT with Home Assistant discovery, both opt-in and off by default.
- Day/night switching, front and IR LED settings, picture settings, NTP, an encoder-stall watchdog, a Wi-Fi supervisor
  and a kernel log filter.
- Motion detection on the camera (`md.*` keys on port 8091) and a lead-in video buffer for a recorder that connects on
  motion, opt-in and off by default.
- Secure defaults: SSH keys only, Telnet and FTP off, only ports 22, 554 and 8091 listen.
- One kit per camera model (`akam-kit-<model>-X.Y.Z.tar.xz`), signed, with the fingerprints of the stock firmware it was
  validated against. The kit holds Akam's own files only, never a camera image.

All features, with their default and how well each one is tested: [features](docs/features.md).

### Known limits

- Validated on two cameras of one model only. Anything else may not work or may brick the camera; the installer warns
  and a different flash layout is refused ([compatible cameras](docs/compatible-cameras.md)).
- MQTT, the watchdog and several settings are host-tested only, and the image builder built into the assistant was
  never flashed. The evidence, test by test: [testing status](docs/testing-status.md).
- One RTSP client at a time; no recording to microSD.

## [assistant 0.1.0] - unreleased

First public release of `akam`, a single static program that guides you through putting Akam on a supported camera and
managing it afterwards. It downloads the firmware kit of your camera model itself and checks its checksum and signature.

### Added

- A full-screen home screen, a camera chooser (remembered cameras, name lookup, ONVIF discovery, network scan), option
  screens (LED and night, picture, video, audio, network, security), `talk` to the camera speaker.
- Backup and restore (SSH for an Akam camera; telnet and the toolkit card for a stock camera, with a verified stock
  backup required before any flash), first install and update, `akam doctor`, `akam licenses`.
- Camera model detection from the stock firmware of the backup (shown by `akam status`), and a "Which firmware?" chooser
  that lists only the firmware releases that have a kit for your model.
- Six targets (Linux, macOS, Windows; amd64 and arm64), reproducible builds, no runtime dependency.

Details of what it does: assistant guide (removed since).

### Known limits

- The binaries carry no Windows or Apple certificate: SmartScreen, Gatekeeper and the UAC prompt warn. Check the SHA256
  first.
- Only Linux amd64 was partly tested on real cameras; update, restore, telnet backup, flash and the SD writer were never
  run on hardware from this program. The other targets are built, not hardware-tested
  ([testing status](docs/testing-status.md)).
- Building an image on Windows and macOS is not part of the default path: import an image built on Linux.
