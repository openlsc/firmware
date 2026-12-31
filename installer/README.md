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

**Back to the original firmware (indoor).** The **restore card** (`build-card.py --restore-only BACKUP_DIR`) uses the
camera boot loader's own card recovery
([how it works](../docs/manual/flash-and-restore.md#card-recovery-by-the-boot-loader)). The card root carries
`usr.sqsh4` (the APP from the owner's backup, `mtd7-APP.bin`) and `ht_recover_fw.conf` (an 80-byte header: type 100 =
APP only, the size, a new random version per build). At power-on, before anything in the flash runs, U-Boot reads the
header, erases APP and writes the file. Nothing on the card writes the flash from Linux: there is no restore script,
no `flash_tool` and no `/api/restore`. The card does not carry the backup folder: no CONFIG, no Wi-Fi password, no
keys. `build-card.py` checks the backup folder on the computer first (`MD5SUMS` lists the 8 partitions and every file
matches, the MAC is in `INFO.txt` or the folder name `indoor-<mac>`, model indoor, the APP is one of the pinned stock
digests; a backup of another stock firmware needs the UART route).

The card also has the hook and the setup page. Once the restored firmware runs, `indoor_facts` (`lib.sh`) reads the
APP back and compares it with `RESTORE_MD5` from the card's facts: the page says the original firmware is back and
matches the backup (`restored=1`), warns when the card was made for another camera (`RESTORE_MAC`), or says that the
boot loader did not write (the camera still runs OpenLSC, or another firmware). The page of a restore card has no
button. CONFIG is not restored: the owner sets the camera up again in the original app. The card writes any indoor
camera it is put in at power-on, without asking. The install card no longer offers a way back to stock on its page.

**Updating OpenLSC (indoor).** The **update card** (`build-card.py --update-only --indoor-stock APP.bin`, or
`make-card.sh update BACKUP_DIR`, which builds the firmware from the backup first) uses the same boot loader path for
an OpenLSC image: `usr.sqsh4` is the image, `ht_recover_fw.conf` has a new `u...` version per build. The card carries
nothing else (SETUP.txt and the manifest): no hook, no maintenance flag, no setup page, no `flash_tool`, so the camera
boots straight into the new image with CONFIG untouched. It is for a camera that already runs OpenLSC; it writes any
indoor camera it is put in, like the restore card.

| | AV130 (indoor LSC 3215672.3 and .2; outdoor 2K LSC 3225728, untested) | Solar (LSC 3225730, AV100) |
|---|---|---|
| Stock hook | `_ht_ap_mode.conf` + `hostapd` (service.sh / wifi_driver.sh ap) | `test_shell/go` (check_test_shell.sh) |
| Settings-only hook | the same, with `OPENLSC_MAINTENANCE` on the card | none yet: a running OpenLSC solar camera starts no card page (its main.sh imports the card's `openlsc/` files at boot) |
| Access point | static hostapd 2.11 from the card (stock wpa_supplicant has no AP support); udhcpd | AIC8800 OSLINK 0x66; setupd's own DHCP |
| Page | http://172.14.10.1/ | http://192.168.66.1/ |
| Firmware | APP (mtd7) with flash_tool | APP2 (cat + raw read-back) |
| Settings | written to CONFIG directly | written to the card's `openlsc/` for main.sh to import |

## Build

Owners build every card with one command, all steps in containers (podman or docker; macOS, Linux, Windows in WSL2):

    installer/make-card.sh backup                 # installer/out/openlsc-backup-card.img.xz (+ .sha256)
    installer/make-card.sh install BACKUP_DIR     # checks the backup, builds the firmware, setupd, hostapd and the card
    installer/make-card.sh restore BACKUP_DIR     # restore card: the backup's APP, written back by the boot loader
    installer/make-card.sh update BACKUP_DIR      # update card: OpenLSC built from the backup, written by the boot loader

`install` and `update` take `--ota-pub FILE`: the owner's own network update public key, built into the firmware
([build, section 10](../docs/manual/build.md#10-sign-the-image)); `OPENLSC_OTA_PUB=FILE` in the environment does the
same. Without it the firmware takes no network update, only
update cards, and the command's last line says so (`Network updates: off`).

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
    python3 -I installer/build-card.py --image --update-only --indoor-stock INDOOR-APP.bin --out installer/out/update.img.xz   # update card

`CONTAINER=docker` selects docker for the two container builds. The card build needs mtools for `--image`.

Tests: `installer/dev/container-build.sh` runs them all in a throwaway alpine:3.21 container (BusyBox ash for the
camera scripts, xxd, zig and qemu-arm come from apk; the openlsc-dev image has none of the first three): `dev/test_scripts.sh`
(install-indoor.sh, install-solar.sh, backup-only.sh, the facts per card kind, a restore card's four outcomes, and the
feature detection against fake flash partitions),
`setupd/test/test_setupd.c` (form parsing, field validation, DHCP), and `dev/smoke.sh` against setupd built for
the host and for ARM (under qemu-arm). It mounts the whole repository, since setupd is built with
`firmware/core/http_srv.c` and `firmware/common/time32_shim.c` and the script tests read the solar image's main.sh.

The build prints the setup network's name and passphrase (also in SETUP.txt on the card). `--out` names the image file.
Every card with the setup page says what it is in `installer/payload/indoor/facts` (`CARD=install|backup|restore`); `indoor-start.sh` reads it
(`lib.sh` `indoor_facts`), and setupd refuses an install when the card put no `install.sh` in place. A restore card's
facts also hold `RESTORE_MD5`, `RESTORE_MAC` and `RECOVER_VERSION` (the version in `ht_recover_fw.conf`).
`tests/installer_card_test.sh` checks the restore and update cards' two boot loader files field by field, and that the
update card carries nothing that runs on the camera (no facts, no hook).
`--indoor-stock` accepts the .3 and the .2 stock APP (both digests pinned). Inputs default to this
repository's build outputs: the indoor image from `firmware/board/av130/build_firmware.sh`, `firmware/core/flash_tool`,
the solar image from `firmware/board/av100/compose.py` (`build/av100/app2-candidate/`) and `dist/aux/{hbfeed,osl}`
from `firmware/aux/build.sh`. Stock firmware is never part of this repository: `--indoor-stock` is the APP partition
(mtd7) from the owner's own flash backup, and the solar stock APP2 comes from the owner's backup through compose.py.
Every input is checked against pinned digests. The solar part also carries the way back to stock in `openlsc/`
(`rescue-restore-stock.sh` and `app2-stock.bin`, unused until the script is copied to `openlsc/rescue.sh`), and
`build-card.py` refuses a solar build whose image, restore script and stock APP2 do not belong together
([restore](../docs/manual/flash-and-restore.md#solar-camera-back-to-the-stock-app2)).

## Layout

- `setupd/` static C web UI (the firmware's `firmware/core/http_srv.c`), form validation (`fields.c`), DHCP server, `ui.html`.
- `scripts/` camera-side shell: `indoor-start.sh`/`solar-start.sh` (facts, AP, setupd) and
  `install-indoor.sh`/`install-solar.sh` (backup, settings, flash, disarm, restart), `backup-only.sh` (flash backup
  for unknown firmware and the backup card, no writes). There is no restore script: the boot loader writes a restore
  card's firmware. indoor-start.sh also leaves Wi-Fi diagnostics in `installer/log/diag/`.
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
- Indoor AP: proven on stock LSC 3215672.2 and 3215672.3 with the card's hostapd. On OpenLSC (settings only), proven on a
  3215672.3 on 2026-12-09: OpenLSC's wrapper started its own Wi-Fi after the card's first kill, the first hostapd start
  failed, and the guard (`lib.sh` `ap_guard`) stopped the station side and restarted the access point 6 s later; the
  settings were saved and the camera came back with the new name. Not tried with a wrong home Wi-Fi password. The .2 stock APP (6.2802.61.133) is accepted as a second stock image next to the .3
  (6.2802.78.158).
- Solar: battery parsing from `osl` output.
- Indoor backup card and install card: proven on a stock LSC 3215672.3 (6.2802.78.158) on 2026-12-07: backup, second
  backup, settings, APP written and verified on the first try, OpenLSC up on Wi-Fi with the RTSP login.
- Indoor restore card (boot loader card recovery): worked twice on a 3215672.3 (U-Boot `2019.10.0-V4.0.27`): on
  2026-12-07 with the two files placed by hand, on 2026-12-08 with the card as `make-card.sh restore` builds it (the
  page reported the original firmware verified). The camera ran OpenLSC; after power off and on with the card the original firmware started within about
  a minute, and the card's setup script read the APP back with the backup's md5. Afterwards `ht_recover_fw.conf` was
  gone from the card (the firmware's `service.sh` deletes it at boot, `check_del_recover_file`), so a card works
  once. On 2026-12-10 the same card repaired an APP broken on purpose (the camera did not boot until then). Not tried: the same-version skip,
  and the 3215672.2 (its boot loader is unknown). The boot loader does not read the flash back; only the card's page
  does, after the firmware has started. The UART repair in
  [flash and restore](../docs/manual/flash-and-restore.md#recovery-when-the-app-is-bad-no-network-no-shell) stays the
  fallback.
- Indoor update card: cards with the same two files, made by hand, wrote OpenLSC on a 3215672.3 twice (2026-12-10:
  over OpenLSC, and over the original firmware the restore card had just written); CONFIG was kept both times. A card
  built by `make-card.sh update` then wrote image `b883` over OpenLSC the same way (settings kept, back on Wi-Fi in about
  a minute).
- The earlier restore that wrote APP and CONFIG from the running OpenLSC (removed) worked once and hung once on the same
  camera, leaving its APP half-written. That is why nothing on the cards writes the original firmware from Linux any
  more.
