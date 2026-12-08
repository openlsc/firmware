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
> which needs no working APP and no cables (it worked twice from a running APP; the boot loader was seen checking for
> the card on a camera with a broken APP, but a full repair of one has not been done), and a UART
> connection ([hacking guide](../hacking.md#uart-access)); the [no-UART variant](#first-flash-without-uart-from-the-stock-firmware) below exists, but
> read what it can and cannot recover (section 5) before choosing it.
>
> Status: `flash_tool` and `install_with_flash_tool.sh` were run on real cameras through the stock
> telnet and the OpenLSC maintenance telnet, with no chunk retries and a matching read-back md5 each time.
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
touch "$SD/OPENLSC_MAINTENANCE"               # UART route only; the other routes use the first-boot card (see below)
sync
```

Shortcut: on a card already prepared with
`tools/sd/sd_card.sh` (backup or first-boot card), the flash files are added in one go, with the image name, the 5 MiB size of `mtdblock7.bin`, one image only
and no `*.bin` at the root all checked, then verified:

```bash
tools/sd/sd_card.sh prepare --mode flash-files --device /dev/sdX \
    --image ~/openlsc-work/out/ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs --flash-tool firmware/core/flash_tool --backup-dir ~/openlsc-backup
tools/sd/sd_card.sh verify --mode flash-files --device /dev/sdX
```

The manual commands above remain valid. This layout is for the UART route. For the telnet routes use the card described in
[First flash without UART](#first-flash-without-uart-from-the-stock-firmware): do not create
`OPENLSC_MAINTENANCE` by hand, and do not boot OpenLSC for the first time with the toolkit files on the card.

The script uses fixed paths on the camera: `/mnt/flash_tool` and
`/mnt/custom_firmware/ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs` (the lexicographically last match is
used, so keep only one image there). It refuses an image that is not exactly 5 242 880 bytes.

## 4. Flash

Three routes, from the least to the most hardware:

| Route | Needs | Used by | Status |
|---|---|---|---|
| [Installer card](../../installer/README.md) on a stock camera (first install) | the installer card, no UART | the card's own scripts | proven on one 3215672.3 (backup, three installs, Dec 2026); not on a 3215672.2 |
| [Maintenance telnet](#first-flash-without-uart-from-the-stock-firmware) on a stock camera (first install), then [from the OpenLSC maintenance telnet](#reflashing-over-the-maintenance-telnet-validated-on-hardware) | the flash card, no UART | by hand | validated on hardware |
| [Network update](#reflashing-from-the-running-camera-without-uart) (`openlsc-ota`, signed image) | a camera already running OpenLSC, on the network, no card | a root shell, or a management server through the camera relay | residual risk |
| UART `init=/bin/sh` shell (below) | a UART adapter | by hand only | the safety net |

The solar camera (LSC 3225730) is flashed by the installer card, or by the one-shot card that `compose.py` writes to
`build/av100/app2-candidate/card-flash/` (`test_shell/go`: on a stock camera, APP2 written, read back and compared, stock written back on a mismatch); see
[app2-format](../av100/app2-format.md). A camera that runs OpenLSC takes the signed network update.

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

### First flash without UART (from the stock firmware)

This is the variant for a camera that has only been opened through the microSD toolkit shell of the
[SD backup guide](backup-sd.md); it is the route that was used for the first installs, and it was
validated on hardware. The flashing itself is the upstream path (`install_with_flash_tool.sh` run live
over the toolkit's Telnet on **stock** firmware), so the stock `/usr` (APP) is mounted and in use while it
is erased: if the write dies half-way, the APP has to be written from outside the running system: the boot loader's
card recovery (section 5; not yet tried on a broken APP), UART or an SPI programmer.

**1. Card for the flash** (the toolkit card from the backup, with its hook files left as they are, so
that the camera boots stock and opens `telnet CAMERA_IP 24`). Add, on the PC, in these exact places:

| On the card | What |
|---|---|
| `custom_firmware/ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs` | the one image to flash (keep only one) |
| `flash_tool` | `firmware/core/flash_tool` (built by `make -C firmware/core flash_tool`) |
| `install_with_flash_tool.sh`, `flash_guard.sh` | from `tools/flash_scripts/`; `flash_guard.sh` is mandatory, a missing file makes the script refuse |
| `original_firmware/mtdblock7.bin` | your stock APP backup, **in this subdirectory only** (section 3) |
| `restore.sh` | optional, from `tools/flash_scripts/` |
| `preflight_check.sh` | from `tools/flash_scripts/`: read-only Wi-Fi / AP-mode gates (step 3); `--ensure-wifi` creates `/etc/config/wpa_supplicant.conf` from the card's `wifi.conf` when it is missing |

**Never leave any `*.bin` at the top level of the card**: the stock boot runs `system_upgrade` on it
(see the warning in the SD backup guide).

**2. Shell and mount.** Boot the stock camera with this card, wait for the toolkit, then
`telnet CAMERA_IP 24`. The stock boot has already unmounted `/mnt` (lazy `umount`), but every OpenLSC
script reads `/mnt/...`, so mount the card there yourself:

```sh
mount -t vfat /dev/mmcblk0p1 /mnt
ls -l /mnt/custom_firmware /mnt/flash_tool /mnt/flash_guard.sh
```

`flash_guard.sh` passes in this shell: it is not an SSH session, and the scripts and `flash_tool` live under
`/mnt`, not `/usr`. Do not use `OPENLSC_FLASH_I_KNOW=1` here.

**3. Gates before writing** (each one costs nothing and an unmet one strands the camera, because there
is no UART to fix it afterwards):

```sh
sh /mnt/preflight_check.sh      # read-only; prints presence and counts, never the SSID or the key
sh /mnt/preflight_check.sh --ensure-wifi   # no saved Wi-Fi? creates it from the card (see troubleshooting)
ls -l /etc/config/wpa_supplicant.conf /etc/config/passwd
```

Will the camera rejoin your Wi-Fi after the flash? Only if `/etc/config/wpa_supplicant.conf` exists:
`preflight_check.sh --ensure-wifi` creates it when missing, and a boot without a card with Wi-Fi saved was
validated on hardware. What the real dump shows (CONFIG `mtdblock6` and the stock APP scripts, read on the PC): `wpa_supplicant.conf`
exists (223 bytes, one `network` block with an `ssid` and a `psk`, `key_mgmt` list including
`WPA-PSK`); `ethernet.sh` (run by `service.sh`, not by `anyka_ipc`) starts `wpa_supplicant -c
/etc/config/wpa_supplicant.conf` and DHCP (`dhcp=1`) in **station** mode, and goes to AP mode only if
`/tmp/_ht_ap_mode.conf` exists, which `service.sh` copies from `_ht_ap_mode.conf` on the SD card. The
toolkit cards carry that file (it is how their hook runs), so a boot **with** such a card takes the
AP branch and Wi-Fi is then brought up by the toolkit; a boot **without** a card, or with a card
lacking that file, is station mode from `wpa_supplicant.conf`. OpenLSC's patched `service.sh` only
copies it when `OPENLSC_MAINTENANCE` is present. `hostapd.conf` in CONFIG is empty. The only thing that
rewrites or deletes the file is `recover_cfg.sh` (factory reset, run when the settings file is under
512 bytes; it is 3010 bytes here) and Tuya pairing inside `anyka_ipc`, which OpenLSC removes. OpenLSC's flash does
not touch CONFIG. The router must still accept the saved credentials (same SSID, 2.4 GHz).
- `/etc/config/wpa_supplicant.conf` must exist and be non-empty. OpenLSC removes the Tuya agent that
  used to write it, and `ak_rtsp_wrapper.sh` only starts Wi-Fi when this file exists. The SD backup
  route does **not** write it (the toolkit keeps the Wi-Fi settings in RAM). If it is missing, the
  camera will boot OpenLSC without a network. Create it first, from the same shell, with the block
  below (`preflight_check.sh --ensure-wifi` writes the same format, validated on hardware; this is a
  deliberate write to CONFIG).
- `/etc/config/passwd` should exist (the stock `/etc/passwd` is a symlink to it); `preflight_check.sh`
  reports it when it is missing or empty.
- `cat /proc/mtd` must show the `mtd7: 00500000 ... "APP"` line, and the image must be 5 242 880 bytes
  (the script checks).

Block for a missing `wpa_supplicant.conf` (paste with your SSID and passphrase):

```sh
umask 077
cat > /etc/config/wpa_supplicant.conf <<'EOF'
ctrl_interface=/var/run/wpa_supplicant
update_config=1
network={
    ssid="YOUR-SSID"
    psk="YOUR-PASSPHRASE"
    key_mgmt=WPA-PSK
}
EOF
sync
```

**4. Flash and verify** (as in the UART variant, from this shell):

```sh
sh /mnt/install_with_flash_tool.sh
dd if=/dev/mtd7 bs=64k 2>/dev/null | md5sum      # must equal the md5sum printed by the script
```

Read the `FAULT SUMMARY` and the success line in full. On any error, **do not power cycle**: rerun
the script; if it still fails, go to "Without UART: what can be recovered" in section 5.

**5. Prepare the first OpenLSC boot (recommended: the "first-boot" card).** Power off by hand (unplug
USB-C) and swap the card for a **second, dedicated card** prepared on the PC with
`tools/sd/prepare_first_boot_sd.sh`:

```bash
bash tools/sd/prepare_first_boot_sd.sh --device /dev/sdX
```

The same card can be made with the newer, more general tool (same result, plus a read-only check):

```bash
tools/sd/sd_card.sh prepare --mode first-boot --device /dev/sdX
tools/sd/sd_card.sh verify  --mode first-boot --device /dev/sdX
```

The script verifies the pinned `lsc-tuya-toolkit` commit (`396db8a`) and the `sd_card` tree sha256
(`3aa3f698...757747c2f`), refuses any device that is not a whole, removable, USB disk, shows `lsblk`
and needs a typed `YES` before wiping, waits for the reader to come back after `wipefs` (some
readers report "No medium found"), asks for the SSID and password **visibly**, and writes the toolkit
payload configured as for the backup (telnet 24, `OFFLINE=1`, `wifi.conf`, entrypoint lock,
`hack.sh` hook, `dump.done`) **plus** an empty `OPENLSC_MAINTENANCE`, and no key of any kind. It never
writes a `*.bin` to the card root. `--dry-run --stage-dir DIR` builds the tree without touching a
device. The card holds your Wi-Fi password in clear text: keep it private.

Why this works: with the card in, the patched `service.sh` lets the toolkit hook run (flag present) and
records `/tmp/openlsc_maintenance` while the SD is still mounted; nothing in the image kills the toolkit's telnet on
port 24 after the stock script unmounts the card. Power on, wait a few minutes, then:

1. `telnet CAMERA_IP 24` and run `openlsc_hwcheck.sh` (copy `tools/hw_tests/openlsc_hwcheck.sh` to the card;
   it warns about maintenance mode), and play the stream with
   `ffplay -rtsp_transport tcp rtsp://CAMERA_IP:554/`.
2. Once both work, **unplug USB-C, remove the card, and boot again**: maintenance mode lasts
   only until the next boot without the flag, so telnet 24 must be gone (ports 21, 22, 23, 24 closed) and
   the RTSP stream must still play.
3. Keep the first-boot card for emergencies only if you accept that it re-opens an unauthenticated
   telnet whenever it is inserted; erase it otherwise.

If the stream does not come up but telnet 24 does, you have a root shell
to investigate (Wi-Fi, `ps`, `dmesg`) before touching anything else.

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

With UART attached a failed write can be fixed on the spot. Without it, the safety net for a camera whose APP no
longer starts is the [boot loader's card recovery](#card-recovery-by-the-boot-loader). Two no-UART routes are
described below: the reflash over
the **maintenance telnet** (card with `OPENLSC_MAINTENANCE` in the camera, scripts and `flash_tool` on the
card) and the signed **network update** (no card; residual risk). The camera has no remote shell.

**`flash_guard.sh`.** Every script that writes APP sources `flash_guard.sh` from its own directory, so
copy it to the SD card next to the scripts (a missing file makes the script refuse to run):

- `openlsc_flash_guard` (all the install/restore scripts): refuses inside an SSH session
  (`SSH_CONNECTION`/`SSH_CLIENT` set) and when the script or `flash_tool`
  lives under `/usr` while `/usr` is the `mtdblock7` squashfs. It does not block a flash from the stock
  firmware over Telnet, the maintenance telnet, or the `init=/bin/sh` shell, with scripts and
  `flash_tool` on the SD card. `OPENLSC_FLASH_I_KNOW=1` overrides it (prints a warning; the Akam name `AKAM_FLASH_I_KNOW=1`, for Akam installs, is a
  deprecated alias, accepted with an extra warning for one release); use it only on
  **stock firmware**, never on an OpenLSC image.

### Reflashing over the maintenance telnet (validated on hardware)

This is the procedure that was run on real OpenLSC cameras (first from the stock firmware's telnet, then from
the OpenLSC maintenance telnet). Each time `flash_tool` needed **0 retries**,
the read-back md5 of `/dev/mtd7` matched the image, and the running system (including the stock
`/usr/bin/watchdog`, which lives in the APP) survived the write. That is an observation on one unit,
not a guarantee: see the residual risks in
[Reflashing from the running camera, without UART](#reflashing-from-the-running-camera-without-uart), which apply here too.

1. Card: the first-boot card from `tools/sd/prepare_first_boot_sd.sh` (toolkit payload, empty
   `OPENLSC_MAINTENANCE`), see the tips below. Boot with it and
   `telnet CAMERA_IP 24`.
2. The maintenance boot mounts the card on **`/tmp/sd`**, not on `/mnt` (the stock script unmounts
   `/mnt`). Every OpenLSC script reads `/mnt/...`, so bind the card there:
   ```sh
   mount --bind /tmp/sd /mnt
   ls -l /mnt/custom_firmware /mnt/flash_tool /mnt/flash_guard.sh /mnt/install_with_flash_tool.sh
   ```
3. If the image or `flash_tool` on the card are not the ones you want, do not pull the card: **push**
   the new files from the PC. The PC's firewall blocks inbound connections, so the camera cannot
   fetch them; it listens instead and the PC connects. On the camera (one file per run, into the card's
   tree that you just bound on `/mnt`):
   ```sh
   nc -l -p 8765 > /mnt/custom_firmware/ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs
   ```
   and, once it is listening, on the PC (tiny socket client, no netcat needed):
   ```sh
   python3 -c 'import socket,sys; s=socket.create_connection((sys.argv[1],8765)); s.sendall(open(sys.argv[2],"rb").read()); s.close()' CAMERA_IP ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs
   ```
   `nc -l` exits when the PC closes the connection. Check the result on the camera
   (`ls -l`, `md5sum`) against the PC value before continuing; repeat for `flash_tool`
   (`nc -l -p 8765 > /mnt/flash_tool; chmod +x /mnt/flash_tool`) and for any script you changed.
   Keep exactly one `ak_rtsp_firmware_*.squashfs` in `custom_firmware/`, and never a `*.bin` at the root.
4. `sh /mnt/install_with_flash_tool.sh`: compare the printed `md5sum` with the PC, type `YES`, read the
   `FAULT SUMMARY` and the success line in full, then
   `dd if=/dev/mtd7 bs=64k 2>/dev/null | md5sum` must equal the image md5. The guard accepts this: the
   shell is not an SSH session and everything runs from `/mnt`.
5. Power cycle by hand (unplug and replug USB-C), then follow the post-flash checks.

### Reflashing from the running camera, without UART

Any write of the APP partition while the camera runs from it (the maintenance telnet above, or the network
update below) has no safety net. **Read the risks first.** Running the writer from RAM removes its own
dependency on `/usr`, but it cannot make the write itself safe:

- **Residual risk 1, no safety net.** If power fails or the board resets while `/dev/mtd7` is half
  written, the APP does not boot and none of the card's hooks run (section 5, "Without UART"). The boot loader's
  card recovery (it runs without a working APP; a full repair of a broken one not done yet), UART or an SPI programmer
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
  - A few successes prove little: with no failure in two trials of this route the 95 % upper bound on the failure rate
    is still about 78 %. Prefer the card route, and treat this one as a risk you accept deliberately.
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
image at URL). It first copies itself, BusyBox, `openlsc-verify`, `flash_tool` and the release keys to
`/tmp/openlsc_ota` and runs again from there in its own session (`setsid`), so nothing it needs is read
from the partition it writes. Then it downloads the image into RAM, checks its size (5 242 880 bytes)
and its signature trailer with `openlsc-verify` against the release keys (board, a release counter not
below the installed image's, SHA512), writes nothing when the partition already holds that image, and
otherwise runs `flash_tool --diff`: only the 4 KiB blocks that differ are written (block 0 erased first
and written last), every block is read back, then the whole partition is compared with the image. It
reboots only after that read-back matched. Progress is in `/tmp/ota.state` (published by `ak_rtsp` as
`ota.state`) and `/tmp/openlsc_ota.log`. A failed write is reported (`error: write failed`) and the
camera keeps running from RAM: send the update again, **without powering it off**.

### Maintenance-card tips

- The maintenance boot mounts the card on `/tmp/sd`; `mount --bind /tmp/sd /mnt` makes the unmodified
  scripts work. The stock boot unmounts `/mnt` lazily, so do not expect it there.
- The card is the trust anchor: whoever can insert it gets an unauthenticated root telnet on port 24.
  Keep it for flashing days only, and erase or remove `OPENLSC_MAINTENANCE` afterwards.
- Never leave a `*.bin` at the card root (the stock boot would try to flash it). Keep the stock backup in
  `original_firmware/`, and exactly one image in `custom_firmware/`.
- The camera's BusyBox 1.30.1 has `setsid`, `nc`, `timeout`, `sha256sum`, `md5sum`, `stat`, `cmp`,
  `grep -E`, `strings`, `paste`, `cut`, `sed`, `wc`, and **lacks** `tr`, `mktemp`, `nohup`, `flock`,
  `gzip`, `uniq`, `wget`. Do not write procedures that need them.
- Moving files: the PC cannot be reached from the camera (firewall), so the camera listens
  (`nc -l -p 8765 > file`) and the PC pushes; the camera has no `wget`.
- `/tmp` is a tmpfs of ~22 MB free and total free RAM is ~29 MB: do not stage more than one image.
- The software `reboot` is unreliable on this hardware: always unplug and replug USB-C.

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
- Afterwards `ht_recover_fw.conf` was gone from the card (`usr.sqsh4` was still there). Something on the camera
  removes it; we do not know whether the boot loader or the original firmware. So a card works **once**: make it again
  for another try.
- **Seen, not completed:** a camera whose APP was really broken (half-written). Its boot log shows U-Boot looking for
  the card's file before it touched the flash (`** Unable to read file ht_recover_fw.conf **`, then
  `ht_recover_fw.conf not found`, then autoboot), so the recovery check runs without a working APP. The code path
  after that is the one proven above and nothing from the APP runs before the write. That camera was repaired over
  UART instead, so a full repair of a broken camera with the card has not been done yet.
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

`firmware/board/av100/rescue/restore-stock.sh`, copied to the card as `openlsc/rescue.sh` together with your stock
APP2 as `openlsc/app2-stock.bin`, writes the stock APP2 back at the next boot, verifies it and reboots into stock
([SD rescue scripts](../../firmware/board/av100/rescue/README.md)). It works in the image's safe mode and needs no
network.

### Back to full stock

`tools/flash_scripts/restore_full_firmware.sh` rewrites **all 8 partitions**, including UBOOT, from the
backup. It is a last resort: a power loss or error while the bootloader is being rewritten is the most
likely way to hard-brick the camera. OpenLSC never needs it unless something other than APP was damaged.

### Recovery when the APP is bad (no network, no shell)

**Try the card first:** the [card recovery by the boot loader](#card-recovery-by-the-boot-loader) above needs no UART
and runs before anything from the APP. It has not been tried on a broken APP yet; if it does not bring the camera
back, the UART procedure below is the fallback.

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
| The write reported an error, the camera is still running | Rerun `install_with_flash_tool.sh`, or run `restore.sh` (stock APP) from the same shell. Do not power cycle before one of them succeeds. |
| The APP image is corrupt or does not mount (no boot to `service.sh`) | None of these hooks run. **Use the [boot loader's card recovery](#card-recovery-by-the-boot-loader)**: it runs before the APP and writes the original one back from your backup (proven twice from a running APP; on a broken APP the boot loader was seen checking for the card, a full repair not yet done; the 3215672.2 is unknown). If it does not help: UART (U-Boot, [below](#recovery-when-the-app-is-bad-no-network-no-shell)) or an external SPI programmer. |
| The APP boots but there is no network (no Wi-Fi configuration, driver trouble) | **None from the network.** `OPENLSC_MAINTENANCE` re-enables the card's hook in `service.sh`, so a toolkit-style telnet hook runs again (nothing in the image kills it). The hook itself ran on hardware (reflashing over the maintenance telnet); this no-network case was **not tried**, and it needs a working network to be of any use. |
| You need a shell on a running OpenLSC camera (there is no remote shell by design) | Insert a card carrying `OPENLSC_MAINTENANCE` (the first-boot card) and power cycle: the toolkit telnet on port 24 gives a root shell. Needs the camera on the network. |
| `*.bin` OTA-style upgrade from the card | Allowed only with `OPENLSC_MAINTENANCE`; OpenLSC does not provide an OTA-format file, so this is not a recovery path. |

So the no-UART first flash is a bet that the image mounts and the network comes up. The image checks
(`build_firmware.sh` round-trip, padding, exact size) and the pre-flash gates above reduce but do not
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
- [ ] UART attached and a root shell obtained before flashing, **or** the no-UART risks above accepted
      and the pre-flash gates (`wpa_supplicant.conf`, `passwd`, `/proc/mtd`) passed.
- [ ] Image hash checked on PC; same `md5sum` on the camera.
- [ ] Only `/dev/mtd7` written; verification summary read in full.
- [ ] Read-back `md5sum` equals the image.
- [ ] Power cycled by hand; first-boot card inserted for the first OpenLSC boot.
