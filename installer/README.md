# Camera installer card

Owners of the indoor camera: follow [the step-by-step guide](../docs/guide/indoor-camera.md). This page is the
reference behind it.

One SD card for both LSC cameras. In a camera on stock firmware it opens a Wi-Fi access point with a setup page, asks for
the settings that camera supports, backs up the whole flash to the card, writes OpenLSC and restarts. On a
camera that already runs OpenLSC it only writes the settings. On a camera whose firmware it does not know, it
writes nothing and offers a flash backup instead (every partition read twice, plus INFO.txt, in `backup/` on the card).

A **backup card** (`build-card.py --backup-only`) does only that backup, in any indoor camera, and says so on its page:
no image, no stock APP needed to build it, nothing written to the camera. It is for the indoor camera only: the solar
camera's card path needs `hbfeed` and `osl` from a firmware build and its access point is not proven on hardware, so
the backup card carries no solar hook.

**Back to the original firmware (indoor).** On a camera that runs OpenLSC (the card's `OPENLSC_MAINTENANCE` lets the
hook run, as for settings), the page offers "Restore the original firmware" when the card holds a complete backup of
this camera made on its original firmware (`lib.sh` `backup_check`: `MD5SUMS` lists every partition and every file
matches, the MAC in `INFO.txt` or the folder name `indoor-<mac>` is this camera's, model indoor, the APP one of the
stock digests in the payload facts; that list is never empty, so a backup of another stock firmware needs the UART
route). `restore-indoor.sh` writes back only APP (mtd7) and CONFIG (mtd6) with `flash_tool` and a read-back check,
never UBOOT, ENV, ENVBK, DTB, KERNEL or ROOTFS. It keeps the running APP and CONFIG in RAM first: when the original APP
does not verify (3 tries) it writes OpenLSC back, when the original CONFIG does not verify it writes the previous CONFIG
back, and after any failed write it neither disarms the card nor restarts. Once both verify it disarms the hooks and
restarts. The **restore card** (`build-card.py --restore-only BACKUP_DIR`) carries the owner's backup folder and
`flash_tool`, and nothing to install; the install card offers the same restore when its `backup/` holds the backup.
| | Indoor (LSC 3215672.3 and .2, AV130) | Solar (LSC 3225730, AV100) |
|---|---|---|
| Stock hook | `_ht_ap_mode.conf` + `hostapd` (service.sh / wifi_driver.sh ap) | `test_shell/go` (check_test_shell.sh) |
| Settings-only hook | the same, with `OPENLSC_MAINTENANCE` on the card | the image's main.sh (to do) |
| Access point | static hostapd 2.11 from the card (stock wpa_supplicant has no AP support); udhcpd | AIC8800 OSLINK 0x66; setupd's own DHCP |
| Page | http://172.14.10.1/ | http://192.168.66.1/ |
| Firmware | APP (mtd7) with flash_tool | APP2 (cat + raw read-back) |
| Settings | written to CONFIG directly | written to the card's `openlsc/` for main.sh to import |

## Build

Owners build every card with one command, all steps in containers (podman or docker; macOS, Linux, Windows in WSL2):

    installer/make-card.sh backup                 # installer/out/openlsc-backup-card.img.xz (+ .sha256)
    installer/make-card.sh install BACKUP_DIR     # checks the backup, builds the firmware, setupd, hostapd and the card
    installer/make-card.sh restore BACKUP_DIR     # restore card with this backup

It builds the `openlsc-dev` image from `tools/ci/dev.Containerfile` when it is missing, builds the firmware inside the
container (the unpacked stock APP never lands on the host disk), rebuilds setupd and hostapd only when they are missing
or older than their sources, and prints the card file, its SHA-256 and the setup network. Exit status: 2 command line,
3 container engine, 4 backup folder, 5 a build step (log in `installer/out/logs/`). The steps by hand:

    sh installer/dev/container-build.sh      # podman or docker: tests + static ARM setupd in installer/out/
    sh installer/hostapd/build.sh            # podman or docker: static hostapd 2.11 (+ libnl-tiny) in installer/out/
    python3 -I installer/build-card.py --image --indoor-stock INDOOR-APP.bin       # installer/out/camera-installer.img.xz (+ .sha256)
    python3 -I installer/build-card.py --dir /media/card --indoor-stock INDOOR-APP.bin   # or onto a mounted, empty FAT32 card
    python3 -I installer/build-card.py --image --indoor-only --indoor-stock INDOOR-APP.bin   # indoor camera only (no solar build needed)
    python3 -I installer/build-card.py --image --backup-only --out installer/out/backup.img.xz   # backup card
    python3 -I installer/build-card.py --image --restore-only BACKUP_DIR --out installer/out/restore.img.xz   # restore card

`CONTAINER=docker` selects docker for the two container builds. The card build needs mtools for `--image`.

Tests: `installer/dev/container-build.sh` runs them all in a throwaway alpine:3.21 container (BusyBox ash for the
camera scripts, xxd, zig and qemu-arm come from apk; the openlsc-dev image has none of the first three): `dev/test_scripts.sh`
(install-indoor.sh, install-solar.sh, backup-only.sh, restore-indoor.sh, the facts per card kind and the feature
detection against fake flash partitions),
`setupd/test/test_setupd.c` (form parsing, field validation, DHCP), and `dev/smoke.sh` against setupd built for
the host and for ARM (under qemu-arm). It mounts the whole repository, since setupd is built with
`firmware/core/http_srv.c` and `firmware/common/time32_shim.c` and the script tests read the solar image's main.sh.

The build prints the setup network's name and passphrase (also in SETUP.txt on the card). `--out` names the image file.
Every card says what it is in `installer/payload/indoor/facts` (`CARD=install|backup|restore`); `indoor-start.sh` reads it
(`lib.sh` `indoor_facts`), and setupd refuses an install or a restore when the card put no `install.sh` /
`restore.sh` in place.
`--indoor-stock` accepts the .3 and the .2 stock APP (both digests pinned). Inputs default to this
repository's build outputs: the indoor image from `firmware/board/av130/build_firmware.sh`, `firmware/core/flash_tool`,
the solar image from `firmware/board/av100/compose.py` (`build/av100/app2-candidate/`) and `dist/aux/{hbfeed,osl}`
from `firmware/aux/build.sh`. Stock firmware is never part of this repository: `--indoor-stock` is the APP partition
(mtd7) from the owner's own flash backup, and the solar stock APP2 comes from the owner's backup through compose.py.
Every input is checked against pinned digests.

## Layout

- `setupd/` static C web UI (the firmware's `firmware/core/http_srv.c`), form validation (`fields.c`), DHCP server, `ui.html`.
- `scripts/` camera-side shell: `indoor-start.sh`/`solar-start.sh` (facts, AP, setupd) and
  `install-indoor.sh`/`install-solar.sh` (backup, settings, flash, disarm, restart), `backup-only.sh` (flash backup
  for unknown firmware and the backup card, no writes), `restore-indoor.sh` (APP and CONFIG back from the owner's
  backup). indoor-start.sh also leaves Wi-Fi diagnostics in `installer/log/diag/`.
- `hostapd/` static hostapd build (pinned hostapd 2.11 tarball and libnl-tiny commit).
- `card/` the hook files that go to the card root.
- `dev/` container build, script tests with fake flash, setupd smoke test.

## Features shown

On a stock camera the page offers what the image on the card supports (`features` in payload facts). In settings-only
mode it offers only what the running firmware can read: indoor = OpenLSC's helper per setting in /usr/sbin
(openlsc_ntp.sh, openlsc_mqtt.sh, …), md when ak_rtsp reads /etc/config/openlsc/md, person with openlsc_npu; solar = the card
files the image's /bin/main.sh imports. setupd refuses fields outside that list.

Not offered (yet): the camera relay identity (it goes onto the card as `openlsc/relay/` by hand, see
`firmware/board/av100/overlay/bin/main.sh` step 6), and the AIC8800 firmware update (connected standby is deferred).

## Not proven on hardware yet

- Solar AP: the 0x66 payload layout, whether the AIC hands out addresses itself, which inbound port reaches the host.
- Indoor AP: proven on stock LSC 3215672.2 and 3215672.3 with the card's hostapd. Not yet tried on OpenLSC (station mode fighting
  the AP in settings-only mode). The .2 stock APP (6.2802.61.133) is accepted as a second stock image next to the .3
  (6.2802.78.158).
- Solar: battery parsing from `osl` output.
- Indoor backup card and install card: proven on a stock LSC 3215672.3 (6.2802.78.158) on 2026-12-07: backup, second
  backup, settings, APP written and verified on the first try, OpenLSC up on Wi-Fi with the RTSP login.
- Indoor restore: worked once on a 3215672.3 on 2026-12-07 (APP and CONFIG written back and verified, `/etc/config`
  unmounts on OpenLSC); the page froze at step 4 because the killed video service is restarted by the stock watchdog and
  takes the access point down, while the restore carried on. A variant that paused the service instead hung the write on
  the same camera and left its APP broken (UART repair). The restore erases the whole APP before writing it: an
  interrupted restore always needs UART.
