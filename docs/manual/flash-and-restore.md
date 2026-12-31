# Flashing and Restoring (manual procedures)

> **Indoor camera owners:** follow [the guide](../guide/indoor-camera.md) instead: its cards back up, install and
> [go back to the original firmware](../guide/indoor-camera.md#going-back-to-the-original-firmware) without UART.
>
> **Advanced / manual procedure.** On a stock camera, the [installer card](../../installer/README.md) backs up the
> flash, writes the image with read-back verification, and writes the stock firmware back when the new image does not
> verify. This page is for the indoor camera (LSC 3215672): the manual routes behind that, the reflash of a camera that
> already runs OpenLSC, and the restore. The solar camera has its own card scripts (section 4 and 5).

> **RISK.** Writing the SPI NOR can brick the camera. Restoring is **not guaranteed** to work (section
> 5). Do not start without a verified 8-partition backup ([backup guide](backup-uart.md)). The ways back
> from an APP that does not boot (a "bricked" camera) are the [boot loader's card recovery](#card-recovery-by-the-boot-loader),
> which needs no working APP and no cables (on a 3215672.3 it worked twice from a running APP and once on an APP broken
> on purpose), and a UART
> connection ([hacking guide](../hacking.md#uart-access)).
>
> Status: `flash_tool` and `install_with_flash_tool.sh` were run on real cameras from the running firmware (stock and
> OpenLSC), with no chunk retries and a matching read-back md5 each time.
> The restore card ([card recovery by the boot loader](#card-recovery-by-the-boot-loader)) brought one 3215672.3 back
> to its original firmware twice (2026-12-07 and 2026-12-08). A camera with a half-written APP was repaired over UART
from U-Boot (2026-12-07). **`restore.sh` has not been rehearsed on a camera.**

---

## 1. Why OpenLSC's own procedure and not the flasher

The [Action-Smart-Connect-Flasher](https://github.com/4ddict/Action-Smart-Connect-Flasher) (v0.3.2) is
a good tool, but OpenLSC does **not** use it:

- Its repository and commit constants (`FIRMWARE_REPO`, `FIRMWARE_COMMIT`) are hard-coded to the upstream
  project. It builds upstream's `ak_rtsp`, not this tree, and knows nothing about OpenLSC's boot
  scripts or the Telnet/FTP patch.
- It patches `ak_rtsp` sources on the fly. Its fourth patch (the `night.c` day/night override) is
  expected to **fail on this source tree**, where the flasher's fixes are already integrated
  (see [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)).
- It talks to the camera through an unauthenticated Telnet shell on port 24, opened by an SD-card hook,
  which is exactly what OpenLSC closes. A card left over from the flasher keeps that hook.

OpenLSC's procedure is: backup, `build_firmware.sh`, then `install_with_flash_tool.sh` below. The
flasher stays a reference. The image builder still honours the flasher's interface (`APP_EXTRACTED`, `FW_DIR`, output name,
exact size).

## 2. What is written, and what never is

- Only `/dev/mtd7` (APP, 5 242 880 bytes at `0x300000`) is written by the install script.
- **UBOOT, ENV, ENVBK, DTB, KERNEL and ROOTFS are never written by OpenLSC.** CONFIG is only written
  by the camera itself at runtime (its settings, Wi-Fi). One exception that is not OpenLSC's doing: during a
  [card recovery](#card-recovery-by-the-boot-loader) the boot loader saves one variable in its own environment (ENV).
- Do not use `dd` to write `/dev/mtdblock7` on a running system: upstream documents silent corruption
  from SPI-NOR DMA contention ([details](../how-it-works.md#flash-writing-why-flash_tool-exists)).
  `flash_tool` writes 4 KiB blocks to the raw `/dev/mtd7` and reads each back, retrying on mismatch.

## 3. Prepare the SD card

On the PC, check the image, then copy files to a FAT32 card:

```bash
cd ~/openlsc-work/out
sha256sum -c ak_rtsp_firmware_*.squashfs.sha256
md5sum ak_rtsp_firmware_*.squashfs          # note it; the camera prints md5sum too

SD=/run/media/$USER/CARD                    # adapt
mkdir -p "$SD/custom_firmware" "$SD/original_firmware"
cp ak_rtsp_firmware_*.squashfs "$SD/custom_firmware/"
cp ~/openlsc-backup/mtdblock*.bin "$SD/original_firmware/"          # for restore
REPO=~/openlsc-firmware                                          # your checkout of the repository
cp "$REPO/firmware/core/flash_tool" "$SD/"
cp "$REPO/tools/flash_scripts/install_with_flash_tool.sh" \
   "$REPO/tools/flash_scripts/restore.sh" \
   "$REPO/tools/flash_scripts/flash_guard.sh" "$SD/"           # flash_guard.sh is mandatory
touch "$SD/OPENLSC_MAINTENANCE"               # UART route only
sync
```

The script uses fixed paths on the camera: `/mnt/flash_tool` and
`/mnt/custom_firmware/ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs` (the lexicographically last match is
used, so keep only one image there). It refuses an image that is not exactly 5 242 880 bytes.

**Never leave any `*.bin` at the top level of the card**: the stock boot runs `system_upgrade` on every
`/mnt/*.bin` (top level only), and OpenLSC's patched `service.sh` does the same while `OPENLSC_MAINTENANCE` is on
the card. Keep the stock backup in `original_firmware/` and exactly one image in `custom_firmware/`.

## 4. Flash

Three routes, from the least to the most hardware:

| Route | Needs | Used by | Status |
|---|---|---|---|
| [Installer card](../../installer/README.md) on a stock camera (first install) | the installer card, no UART | the card's own scripts | proven on one 3215672.3 (backup, three installs, Dec 2026); not on a 3215672.2 |
| [Network update](#reflashing-from-the-running-camera-without-uart) (`openlsc-ota`, signed image) | a camera already running OpenLSC, on the network, no card | a root shell, or a management server through the camera relay | residual risk |
| UART `init=/bin/sh` shell (below) | a UART adapter | by hand only | the safety net |

The solar camera (LSC 3225730) is flashed by the installer card, or by the one-shot card that `compose.py` writes to
`build/av100/app2-candidate/card-flash/` (`test_shell/go`: on a stock camera, APP2 written, read back and compared, stock written back on a mismatch); see
[app2-format](../av100/app2-format.md). A camera that runs OpenLSC takes the signed network update.

**Solar camera: only stock 6.10.33 can be flashed.** Do not change the stock hashes in `compose.py` or
`installer/build-card.py` to flash another version: the camera can end up without a picture and refuse its own backup
([issue #24](https://github.com/openlsc/firmware/issues/24)). Copy `card-flash/openlsc/` somewhere safe before you
flash: it holds the way back to stock that belongs to this image.

### UART route

Get a root shell over the **UART console** with the `init=/bin/sh` boot
([hacking guide](../hacking.md#uart-access)). Upstream reports
`flash_tool` working live over Telnet with Wi-Fi and ISP active, but OpenLSC recommends the bare shell
for two reasons: it is the state upstream's restore script was always run in, and on a running camera
the APP partition is mounted on `/usr`, so a live flash erases the filesystem that running programs
(including the stock watchdog) are paged from *(a live flash of an OpenLSC camera survived twice, but it remains a risk)*; see
"Reflashing later" below.

```sh
mount -t proc proc /proc
mount -t vfat /dev/mmcblk0p1 /mnt
ls -l /mnt/custom_firmware /mnt/flash_tool
sh /mnt/install_with_flash_tool.sh
```

The script prints the image `md5sum` (compare it with the PC value), asks you to type `YES`, then runs
`flash_tool <image> /dev/mtd7`.

### Verify before you touch the power

The output must end with:

```text
FAULT SUMMARY: 0/1280 chunks needed retry, 0 total failed verify attempts.
Flashing and verification completed successfully!
```

(`flash_tool` prints the exact counts; any "failed" figure other than 0 deserves attention, and any
error line means **do not power cycle**.) As an extra check that OpenLSC adds (not part of the upstream
script), read the partition back and compare with the PC value:

```sh
dd if=/dev/mtd7 bs=64k 2>/dev/null | md5sum
```

The result must equal the image's `md5sum`. If verification fails, re-run the install script; if it
still fails, restore your backup (section 5) **before** powering off.

Then power cycle **by hand**: unplug and replug USB-C. The software `reboot` command is unreliable on
this hardware.

After the boot, continue with the [test plan](../hardware-test-checklists.md) and the
[no-remote-shell guide](no-remote-shell.md#5-test-order-keep-a-way-back).

### Reflashing later: from the card, not from `/usr`

Do **not** re-flash a running OpenLSC camera with a flash script or `flash_tool` read from `/usr`. On a
running OpenLSC camera the APP partition is mounted on `/usr`, and everything OpenLSC starts lives there:
`ak_rtsp`, `ak_rtsp_wrapper.sh`, the `openlsc_*.sh` helpers, and the stock
`/usr/bin/watchdog` that supervises the system. `flash_tool` erases `/dev/mtd7` in place while those
programs are paged in from it. Expected consequences *(reasoned from the layout and from
the fact that killing the watchdog stops the hardware timer from being fed; not tested)*:

- the shell running the flash can die in the middle of the write;
- `watchdog` or another process can fault when its pages are read back from a half-erased partition,
  and the hardware watchdog can then reset the board mid-write.

A partly written APP is recoverable only from the boot loader (its card recovery or UART, section 5), so prefer UART
for every re-flash:

1. Attach UART and boot the `init=/bin/sh` shell as in section 4. APP is expected not to be mounted
   there (`rc.local` does not run), so nothing is executing from the partition being written.
2. Run `sh /mnt/install_with_flash_tool.sh` **from the SD card** (`/mnt`), as above. Both the script and
   `flash_tool` are read from the card, never from `/usr`.

**Without UART, use the update card** (`installer/make-card.sh update`,
[guide](../guide/indoor-camera.md#updating-openlsc)): the boot loader writes the APP from the card before the kernel
starts, so nothing runs from the partition being written, and CONFIG is kept. On a 3215672.3 this worked three times
(2026-12-10): twice with the files made by hand, once with the card as `make-card.sh update` builds it.

With UART attached a failed write can be fixed on the spot. Without it, the safety net for a camera whose APP no
longer starts is the [boot loader's card recovery](#card-recovery-by-the-boot-loader). The no-UART route for a camera
that already runs OpenLSC is the signed **network update** described below (no card; residual risk). The camera has no
remote shell.

**`flash_guard.sh`.** Every script that writes APP sources `flash_guard.sh` from its own directory, so
copy it to the SD card next to the scripts (a missing file makes the script refuse to run):

- `openlsc_flash_guard` (all the install/restore scripts): refuses inside an SSH session
  (`SSH_CONNECTION`/`SSH_CLIENT` set) and when the script or `flash_tool`
  lives under `/usr` while `/usr` is the `mtdblock7` squashfs. It does not block a flash from the stock
  firmware or from the `init=/bin/sh` shell, with scripts and
  `flash_tool` on the SD card. `OPENLSC_FLASH_I_KNOW=1` overrides it (prints a warning; the Akam name `AKAM_FLASH_I_KNOW=1`, for Akam installs, is a
  deprecated alias, accepted with an extra warning for one release); use it only on
  **stock firmware**, never on an OpenLSC image.

### Reflashing from the running camera, without UART

Any write of the APP partition while the camera runs from it (the network update below) has no safety net.
**Read the risks first.** Running the writer from RAM removes its own
dependency on `/usr`, but it cannot make the write itself safe:

- **Residual risk 1, no safety net.** If power fails or the board resets while `/dev/mtd7` is half
  written, the APP does not boot and none of the card's hooks run (section 5, "Without UART"). The boot loader's
  card recovery (it runs without a working APP; it repaired a broken one on a 3215672.3), UART or an SPI programmer
  recovers it.
- **Residual risk 2, `/usr` is still the partition being rewritten, and the stock watchdog runs from
  it.** A plain `flash_tool` run erases the whole range first and writes afterwards (`--diff`, used by the
  network update, rewrites only the 4 KiB blocks that differ), so during the write any `/usr` page of a
  rewritten block that is not already in the page cache reads back as blank flash or as the new image.
  What the stock `/usr/bin/watchdog` does (read from the extracted APP, disassembled, not run under a
  debugger): its main loop wakes about once per second (`CMsgClient::waitMsg`, 1 s limit) and each time
  calls `clearHardwareWatchdog`, an `ioctl(WDIOC_KEEPALIVE)` on `/dev/watchdog`, then
  `respawnProcessList` and `checkWatchdog`. Nothing else on an OpenLSC image feeds the hardware timer
  (`ak_rtsp` and the wrapper never open the device). The kernel driver (`ak_top_wdt`) is a nowayout
  one ("Device closed unexpectedly - timer will not stop"), so if the daemon dies the timer keeps
  counting and the board resets when it expires. The timeout was not read from the kernel; it is longer
  than the 5 s feeding period of `start_rtsp.sh`. What follows:
  - The pages of that loop (the daemon and `libcommon.so`) are touched every second, so they stay in the
    cache unless RAM runs out (about 29 MB free before staging, roughly 10 MB less after). That is the likely
    reason the live flashes survived.
  - If the daemon takes a fault (a page evicted, then re-read from erased flash: SIGBUS) the hardware
    resets the board within the timeout, in the middle of the write, and only the boot loader (card recovery or UART,
    section 5) recovers it.
  - Cold paths also read `/usr`: a respawned child (`/usr/bin/ak_rtsp_wrapper.sh`) and
    `openlsc_net.sh`, which runs every 30 s. They can fail or run garbage; that hurts that child, not
    the write.
  - A few successes prove little: with no failure in two live flashes the 95 % upper bound on the failure rate
    is still about 78 %. Prefer UART, and treat this route as a risk you accept deliberately.
  - **Mitigation evaluated, not implemented:** kill the daemon with `SIGKILL` and feed `/dev/watchdog`
    from a RAM BusyBox (`while :; do printf V; sleep 5; done > /dev/watchdog`, the pattern of
    `start_rtsp.sh`). The device is exclusive-open, so the daemon cannot
    be fed around; it has to die first, and `start_rtsp.sh` documents an `EBUSY` race when the feeder
    opens the device too early. The timer keeps running between the kill and the first feed, with an
    unknown timeout. It also removes the supervisor (nothing would respawn the wrapper). It has never
    run on an OpenLSC image, whereas the unmodified path survived twice, so adding it blind to a path with
    no safety net was judged worse than documenting the risk. Try it first with UART connected.
- **Residual risk 3, RAM.** The image (5 MiB) and the RAM copies of the tools go to tmpfs, with about
  29 MB of RAM free: do not stage anything else in `/tmp` meanwhile.

**The network update (`openlsc-ota`).** `/usr/bin/openlsc-ota` is started by `ak_rtsp` for a loopback
`SET ota.start URL SIZE SHA512` (a management server sends it through the camera relay and serves the
image at URL). It needs an image built with an update key (`--ota-pub`); without one it stops with
`error: no release key`. It first copies itself, BusyBox, `openlsc-verify`, `flash_tool` and the update keys to
`/tmp/openlsc_ota` and runs again from there in its own session (`setsid`), so nothing it needs is read
from the partition it writes. Then it downloads the image into RAM, checks its size (5 242 880 bytes)
and its signature trailer with `openlsc-verify` against the update keys (board, a release counter not
below the installed image's, SHA512), writes nothing when the partition already holds that image, and
otherwise runs `flash_tool --diff`: only the 4 KiB blocks that differ are written (block 0 erased first
and written last), every block is read back, then the whole partition is compared with the image. It
reboots only after that read-back matched. Progress is in `/tmp/ota.state` (published by `ak_rtsp` as
`ota.state`) and `/tmp/openlsc_ota.log`. A failed write is reported (`error: write failed`) and the
camera keeps running from RAM: send the update again, **without powering it off**.

## 5. Restore

### Card recovery by the boot loader

The first route back to the original firmware, and the first repair to try when the APP is bad. It needs no UART and
no working firmware: the camera's boot loader does the write. This is what the installer's **restore card** uses.

How it works (decoded from the boot loader, U-Boot `2019.10.0-V4.0.27` of a 3215672.3):

- At every power-on, before autoboot, U-Boot reads the file `ht_recover_fw.conf` from the root of the FAT card.
- The file is a header of 0x50 bytes (80), little endian:

  | Offset | Type | Meaning |
  |---|---|---|
  | `0x00` | char[8] | magic, must be `HT_FW` (NUL padded) |
  | `0x08` | u32 | type. Its decimal digits choose the parts: ones = kernel (file `uImage`), tens = system (`root.sqsh4`), hundreds = APP (`usr.sqsh4`). `100` = APP only |
  | `0x0c` | u32 | kernel size |
  | `0x10` | u32 | rootfs size |
  | `0x14` | u32 | usrfs (APP) size. The file read from the card must be exactly this long |
  | `0x18` | u32 | check bundle: 0 = skip; non-zero compares the next field with the U-Boot variable `ht_fw_bundle` |
  | `0x1c` | char[36] | bundle |
  | `0x40` | char[16] | version. If the U-Boot variable `ht_fw_version` equals it, nothing is written |

- For each chosen part U-Boot loads the file into RAM, erases the part's whole flash range (APP: `0x300000` to
  `0x7FFFFF`) and writes the file.
- Every refusal (bad magic, missing file, wrong size, same version) happens before any erase.
- The boot loader does **not** read the flash back. The restore card's setup page does that afterwards, from the
  restored firmware.
- After a successful APP write U-Boot saves `ht_fw_version` in its environment, then boots normally. A failed write
  does not save the version, so the next power-on tries again.

**ENV.** Saving `ht_fw_version` writes the ENV partition. It is the only write outside APP, and the boot loader does
it, not OpenLSC. A backup made after a card recovery therefore differs from an earlier one in ENV.

**The card writes any indoor camera it is put in**, at power-on, without asking. The boot loader does not know which
camera the file came from. Use the card only in the camera whose backup it was made from, and take it out afterwards.

Make the card with the installer (it checks the backup folder first; the card gets the APP only, no settings and no
keys):

    installer/make-card.sh restore BACKUP_DIR

Or by hand: two files in the root of a FAT32 card. `usr.sqsh4` is the camera's own original APP (exactly
5 242 880 bytes: `mtd7-APP.bin` of the card's backup, or `mtdblock7.bin` of a UART backup). The header:

```sh
cp mtd7-APP.bin "$SD/usr.sqsh4"
python3 -c "import struct,sys; open(sys.argv[1],'wb').write(struct.pack('<8sIIIII36s16s', b'HT_FW', 100, 0, 0, 5242880, 0, b'', sys.argv[2].encode()))" "$SD/ht_recover_fw.conf" r0000000001
```

The last argument is the version (up to 15 characters). Use a new one for every try: a version the boot loader has
already saved is skipped. `make-card.sh` picks a random one for each card.

Then: power the camera off, insert the card, power it on, keep it powered. The original firmware starts (chime) within
about a minute. The restore card then opens its setup Wi-Fi; its page at `http://172.14.10.1/` reads the APP back from
the flash and says whether it matches the backup. A card made by hand has no such page.

The same card repairs a **bricked** camera (an APP that does not start, for example after a power cut during a write):
the boot loader checks for the card before it loads anything from the APP. Use the camera's own backup; the UART
backup's `mtdblock7.bin` works for a card made by hand.

CONFIG is not written. The original firmware starts with whatever settings are there, OpenLSC's included (harmless
for it). Set the camera up again in its original app; reset it with its button if the app does not find it.

What is proven, and what is not:

- **Proven** on a 3215672.3 (2026-12-07): a card with `ht_recover_fw.conf` (type 100) and `usr.sqsh4` (the camera's
  own original APP), put into the camera while it ran OpenLSC. After power off and on the original firmware started
  within about a minute. The card's setup script read the APP back from the flash: its md5 equalled the backup's.
  Done twice: first with the two files copied by hand, then (2026-12-08) with the card exactly as
  `installer/make-card.sh restore` builds it; its page reported the original firmware verified.
- **Proven** on the same camera (2026-12-10): the same two files with an **OpenLSC** APP as `usr.sqsh4` (built by
  `make-card.sh` from the owner's backup, 5242880 bytes) wrote that image over a running OpenLSC; it started, reported
  the new version, its APP md5 equalled the image's, and the settings in CONFIG (Wi-Fi, host name, stream login) were
  kept. That card was made by hand; the same day a card as `make-card.sh update` builds it did the same.
- Afterwards `ht_recover_fw.conf` was gone from the card (`usr.sqsh4` was still there). The firmware's own
  `service.sh` deletes it at every boot (`check_del_recover_file`, in the stock script and so in OpenLSC's patched
  copy), unless the card also holds `ht_continue_recover.conf`. A camera whose APP does not start never runs it, so the
  boot loader can try again at the next power-on. So a card works **once** on a working camera: make it again
  for another try.
- **Proven** on the same camera (2026-12-10): a camera whose APP was broken. A card with the update file wrote a
  damaged APP on purpose (the first 4 KiB block and the second half erased, as an interrupted write leaves it). The
  camera then never came back on the network, and `ht_recover_fw.conf` was still on that card: no firmware had run.
  The restore card, exactly as `make-card.sh restore` builds it (its files copied onto the card's FAT partition),
  then wrote the original APP at the next power-on; the original firmware started and the card's check reported the
  APP md5 equal to the backup's. Earlier (2026-12) a half-written APP was also seen to reach the card check
  (`** Unable to read file ht_recover_fw.conf **` in its boot log), so the check runs before the APP is needed.
- **Not tried:** the same-version skip.
- **Not tried:** the 3215672.2. Its boot loader is unknown; it may have no card recovery at all.

If the camera still runs OpenLSC after power-on with the card: make the card again (it works once), power the camera
off and on rather than restarting it, and if that changes nothing, this boot loader has no card recovery. If the
camera does not start at all: power it off and on once more with the card in (after a failed write the boot loader
tries again while `ht_recover_fw.conf` is still on the card), then make the card again and retry, then use the
[UART route](#recovery-when-the-app-is-bad-no-network-no-shell).

### Back to the stock APP (UART shell)

Needs `original_firmware/mtdblock7.bin` on the card (section 3). From the UART `init=/bin/sh` shell
(upstream states `restore.sh` has only ever been run that way):

```sh
mount -t proc proc /proc
mount -t vfat /dev/mmcblk0p1 /mnt
sh /mnt/restore.sh
```

It checks the file is exactly 5 242 880 bytes, asks for `YES`, and writes `/dev/mtdblock7` with `dd`
(upstream script; note the DMA warning in section 2: this is acceptable only in the bare shell where
Wi-Fi and ISP drivers are idle). `flash_tool /mnt/original_firmware/mtdblock7.bin /dev/mtd7` is an
alternative that uses the verified-write tool; the repository's restore scripts do not use it, so
treat it as untested. Verify afterwards with `dd if=/dev/mtd7 bs=64k | md5sum` against the hash of
your backup, then power cycle by hand.

Restoring the APP leaves CONFIG alone, so the OpenLSC and Wi-Fi settings stay. That is
harmless for stock.

A return to stock from a card: the installer's restore card (`installer/make-card.sh restore BACKUP_DIR`) carries the
original APP from the backup the card made of this camera, and the boot loader writes it at power-on
([card recovery by the boot loader](#card-recovery-by-the-boot-loader), [installer](../../installer/README.md)). It
writes APP only, not CONFIG. It worked twice on a 3215672.3, the second time as built by `make-card.sh`. The install card also writes the stock APP back by itself
when the new image does not verify during an install.

### Solar camera: back to the stock APP2

Every build has its own restore script, made for the stock APP2 the image was built from. The installer card and
`compose.py`'s two cards carry both files in `openlsc/`:

1. Take `rescue-restore-stock.sh` and `app2-stock.bin` from the `openlsc/` of the card or build you flashed.
2. Put them in `openlsc/` on a FAT32 card, the script renamed to `rescue.sh`. Do not edit it.
3. Insert the card and power the camera on. The script writes the stock APP2 back, reads it back, tries once more if it
   differs, and reboots into stock. The log is `openlsc/restore-stock.log`.

It works in the image's safe mode and needs no network. The camera runs the script only if the installed image lists
its checksum, and the script writes only the APP2 it was made for
([SD rescue scripts](../../firmware/board/av100/rescue/README.md)). The copy in the source tree
(`firmware/board/av100/rescue/restore-stock.sh`) is a template and restores nothing.

**Cameras flashed before this was fixed** ([issue #24](https://github.com/openlsc/firmware/issues/24)):

- Built from stock 6.10.33: nothing changes. The script a build makes today is the same file, so the steps above work.
- Built from another stock version by changing the hashes: the installed image allows only the 6.10.33 script, which
  refuses your backup. A new build cannot change that list from the card. If the camera is on your network and the
  image was built with your own key (`--ota-pub`), a signed network update can replace the image. Otherwise the way back
  is a programmer clipped to the flash chip. Keep your backup, write nothing else, and do not use another camera's APP2
  or the indoor camera's restore card.

### Solar camera: flash another image at your own risk

For a solar camera that runs OpenLSC, still starts, but is broken, for example without a picture: a card can write a
corrected image, or any other APP2. To go back to stock, use the [restore script](#solar-camera-back-to-the-stock-app2)
instead.

**Know the limits first:**

- It works only if the image on the camera was built with `rescue/flash-own-risk.sh`. Older images ignore the card, and
  no card can change that.
- The camera must still start far enough to run a rescue script. That code is part of APP2, so **an image that does not
  boot takes this way back with it**. Then only a programmer clipped to the flash chip helps.
- Not tried on a camera yet, only with simulated flash.

Make the card's contents from your own backup of this camera:

```bash
python3 firmware/board/av100/own_risk_card.py --partitions ~/openlsc-backup/solar-partitions \
    --app2 build/av100/app2-candidate/APP2.bin --build ~/openlsc-builds/on-the-camera --out ~/own-risk-card
```

`--app2` is the image to write. `--build` is the `compose.py` output directory of the image the camera runs **now**; the
tool then checks that this image accepts the card. Leave it out if you no longer have it. The tool refuses a file that is
not a valid APP2, and an image that was not built from your backup unless you add `--i-understand-other-base`. It cannot
tell whether an image boots.

1. Charge the camera.
2. Copy the contents of `~/own-risk-card` to the root of an empty FAT32 card.
3. Insert the card and power the camera on. Leave it on for five minutes.
4. Read `openlsc/flash-own-risk.log` on the card. `verified` means that the image was written and read back;
   `refusing, nothing written` says why the camera was left alone.

The camera compares the image, its own kernel and its own device tree with `openlsc/own-risk.txt` and writes nothing when
one of them differs. The card holds your camera's stock files: never share it.

### Back to full stock

`tools/flash_scripts/restore_full_firmware.sh` rewrites **all 8 partitions**, including UBOOT, from the
backup. It is a last resort: a power loss or error while the bootloader is being rewritten is the most
likely way to hard-brick the camera. OpenLSC never needs it unless something other than APP was damaged.

### Recovery when the APP is bad (no network, no shell)

**Try the card first:** the [card recovery by the boot loader](#card-recovery-by-the-boot-loader) above needs no UART
and runs before anything from the APP. It repaired an APP broken on purpose on a 3215672.3; if it does not bring the
camera back, the UART procedure below is the fallback.

OpenLSC rebuilds only APP, so the bootloader, kernel and ROOTFS are untouched and U-Boot stays reachable over UART.
The UART repair runs entirely in **U-Boot**: you type the commands that read the original APP from the microSD card and
write it to the flash. Done on a 3215672.3 (U-Boot `2019.10.0-V4.0.27`) on 2026-12-07 after an interrupted write from
the running system (an earlier restore card that wrote from Linux, since removed) had left its APP half-written.

Why U-Boot and not the `init=/bin/sh` shell: on that camera the bare shell does not see the microSD card at all (no
`/dev/mmcblk0`; the card reader's driver is a module on the broken APP), so `restore.sh` cannot be reached, and the
shell's BusyBox has no `head` or `tail`. U-Boot has its own SD driver.

You need:

- a 3.3 V USB-UART adapter on the TX, RX and GND pads ([hacking guide](../hacking.md#uart-access)). The contact only has
  to hold while a command is typed and answered, a few seconds each: hand-held needles were enough;
- a FAT32 microSD card with the camera's **original APP** on it, exactly 5 242 880 bytes, for example
  `usr.sqsh4` in the root of a restore card (then use that name in step 3), `backup/indoor-<mac>/mtd7-APP.bin` from the [installer's backup card](../guide/indoor-camera.md) or
  `mtdblock7.bin` from a UART backup; the card is in the camera before power-on;
- the file's CRC32, computed on the computer: `crc32 mtd7-APP.bin` on macOS, or
  `python3 -c "import zlib,sys; print('%08x' % zlib.crc32(open(sys.argv[1],'rb').read()))" mtd7-APP.bin`.

Steps (115200 8N1, for example `picocom -b 115200 /dev/ttyUSB0`):

1. **Stop U-Boot.** It prints `Hit CTRL+C to stop autoboot` and waits about one second. Hold **Ctrl+C** down in the
   terminal (the key repeat floods it) while you power the camera on, until the prompt (`=>` on this U-Boot) appears.
   The RX pad must have contact at that moment: it carries your Ctrl+C.
2. **Check the partition table** (read only): `printenv mtdparts` must list `5120K@0x300000(APP)` (or
   `13312K@0x300000(APP)`, which the kernel truncates to the 8 MiB chip: APP is `0x300000`-`0x7FFFFF`). The kernel's
   boot log shows the same range as `0x000000300000-0x000000800000 : "APP"`. Use your own numbers if they differ.
3. **Load the original APP into RAM** (nothing written yet):

   ```
   fatload mmc 0:1 0x82000000 backup/indoor-<mac>/mtd7-APP.bin
   crc32 0x82000000 0x500000
   ```

   `5242880 bytes read`, and the CRC32 must equal the one from the computer. If not, stop.
4. **Write it** (the only write; APP only, everything below `0x300000` is left alone):

   ```
   sf probe 0
   sf update 0x82000000 0x300000 0x500000
   ```

   `sf update` erases and writes the 4 KiB sectors that differ and prints `Updating, N%`. On the 3215672.3 it took
   about **28 minutes** for a fully changed APP. It needs no UART once it has started: let go of the pads, keep the
   camera powered, and **never press Ctrl+C while it runs**. Check now and then with Enter only: while it writes you see
   `Updating`, when it is done the `=>` prompt.
5. **Verify** (read only):

   ```
   sf read 0x82800000 0x300000 0x500000
   crc32 0x82800000 0x500000
   ```

   The CRC32 must again equal the computer's. If it does not, run step 4 again (the image is still in RAM at
   `0x82000000` until the camera loses power).
6. **Restart**: `reset`. The original firmware plays its start-up chime. Take any armed installer card out of the
   camera first, or it runs its setup again.

CONFIG is not touched: the original firmware starts with whatever settings are there (also OpenLSC's). The route that
the upstream project documents, `restore.sh` from the `init=/bin/sh` shell, still works when that shell sees the
card ([section 6 of the hacking guide](../hacking.md#uart-access)).

### Without UART: what can be recovered

The SD-card hooks (`_ht_ap_mode.conf` + `hostapd`, `OPENLSC_MAINTENANCE`, the `*.bin` upgrade path) are
implemented by `sbin/service.sh` **inside the APP partition**, so they exist only while a readable APP
is in place. Consequences, stated plainly:

| Situation after the flash | Recovery without UART |
|---|---|
| The write reported an error, the camera is still running | Do not power cycle. The install card writes the stock APP back by itself when the new image does not verify; after a failed network update, send the update again (the camera keeps running from RAM). |
| The APP image is corrupt or does not mount (no boot to `service.sh`) | None of these hooks run. **Use the [boot loader's card recovery](#card-recovery-by-the-boot-loader)**: it runs before the APP and writes the original one back from your backup (proven on a 3215672.3 twice from a running APP and once on an APP broken on purpose; the 3215672.2 is unknown). If it does not help: UART (U-Boot, [below](#recovery-when-the-app-is-bad-no-network-no-shell)) or an external SPI programmer. |
| The APP boots but there is no network (no Wi-Fi configuration, driver trouble) | **None from the network.** With `OPENLSC_MAINTENANCE` on the card the patched `service.sh` runs the card's AP-mode hook, which the installer card uses for its settings page ([no remote shell](no-remote-shell.md#3-maintenance-flag)); this no-network case was **not tried**. Otherwise UART, or the restore card to go back to stock. |
| You need a shell on a running OpenLSC camera (there is no remote shell by design) | The UART console ([hacking guide](../hacking.md#uart-access)). A card carrying `OPENLSC_MAINTENANCE` runs the card's own hooks as root, but the image itself starts no shell server. |
| `*.bin` OTA-style upgrade from the card | Allowed only with `OPENLSC_MAINTENANCE`; OpenLSC does not provide an OTA-format file, so this is not a recovery path. |

So a flash without UART is a bet that the image mounts and the network comes up. The image checks
(`build_firmware.sh` round-trip, padding, exact size) and the install card's read-back reduce but do not
remove that risk; the xz SquashFS format is the stock one (the running kernel already mounts xz ROOTFS and APP).

### Caveat: restore is not guaranteed

These procedures reuse upstream scripts that have worked for upstream, but:

- they depend on U-Boot, the SPI NOR and power staying healthy during the write;
- an interrupted or corrupted erase/write of the bootloader area, a failing flash chip, or a flash that
  does not accept writes leaves the camera unbootable;
- in that case the only remaining option is an external SPI programmer clipped or soldered to the
  flash chip (for example a CH341A) written with your backup.

The restore card (card recovery by the boot loader) has brought one 3215672.3 back to its original firmware twice
(2026-12-07 with the files copied by hand, 2026-12-08 as built).
`restore.sh` and `restore_full_firmware.sh` have not been rehearsed on any camera. Whether you rehearse a restore
before relying on it is your decision; a rehearsal is itself a flash write.

## 6. Checklist

- [ ] Backup verified and copied off the SD card ([backup guide](backup-uart.md)).
- [ ] UART attached and a root shell obtained before flashing, **or** the no-UART risks above accepted.
- [ ] Image hash checked on PC; same `md5sum` on the camera.
- [ ] Only `/dev/mtd7` written; verification summary read in full.
- [ ] Read-back `md5sum` equals the image.
- [ ] Power cycled by hand.
