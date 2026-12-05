# Telnet/FTP Lockdown

Akam closes the stock remote access (Telnet 23, FTP 21, and whatever the stock boot scripts open) and
adds **no remote shell** of its own: the image ships no SSH server. The camera is used through its
services (RTSP 554, the control port 8091, and the optional MQTT and relay clients); a root shell is
only available from the UART console, or from the toolkit telnet that a card with the maintenance flag
keeps alive (section 2).

Status: the Telnet/FTP lockdown was validated on two cameras and is covered on the build host by
`tests/lockdown_test.sh`. Items marked *(assumed)* are hypotheses to verify on your camera; one check
remains: Telnet staying off after a Wi-Fi reconnect.

---

## 1. Telnet and FTP lockdown

Two independent layers; both are needed because the exact place where the stock firmware starts
`telnetd` / `ftpd` on your unit is not known until your dump has been read
*(assumed: `sbin/service.sh` in the APP)*.

### Layer 1: build-time patch of `sbin/service.sh`

`tools/firmware_patch_templates/patch_service_sh.sh`, run by `build_firmware.sh`:

- every non-comment line that launches `telnetd`, `utelnetd`, `ftpd`, `bftpd` or `vsftpd` (this
  includes `tcpsvd ... ftpd`) is replaced by `: # AKAM-DISABLED: <original line>`, so the daemons are
  never started;
- lines that run the microSD hook (`_ht_ap_mode.conf`, `hack.sh`, `hostapd` on the card, `telnet.sh`) get
  a guard so that they run **only if the maintenance flag exists** (section 2);
- no other line changes; the exact diff is written to `service_sh.diff` next to the image.

The build fails (exit 2 or 3) if the file has a shape the patch will not guess at, or no launch line is
found, unless you set `AKAM_ALLOW_UNPATCHED_SERVICE=1`.

On the real stock firmware (audited from a dump) the `service.sh` and `main.sh` launch lines for
`telnetd` and `tcpsvd ... ftpd` are already commented out, and nothing in the stock tree runs
`hack.sh`. The only SD-controlled code path in `service.sh` is the AP-mode marker: if `_ht_ap_mode.conf`
is on the card, the card's `hostapd` is copied to `/tmp` and later run as root by `wifi_driver.sh`. The
patch accepts "commented-only" daemons (exit 0 with a NOTE) as long as it finds this hook, and guards
the `dd` of the marker file and the `cp` of the card's `hostapd` with the maintenance flag. The stock
`tf_update.sh` (a `*.bin` on the card triggers `system_upgrade`) is a separate SD-triggered path that
Akam does not change.

### Layer 2: runtime safety net, `akam_lockdown.sh`

Started in the background by the wrapper (`ak_rtsp_wrapper.sh`), next to `akam_net.sh`. It covers a layer-1 patch that had no
effect, or a late start by another script. It:

- kills processes whose command line has a token named `telnetd`, `utelnetd`, `ftpd`, `bftpd`,
  `vsftpd`, or one of the SD-hook respawn scripts `telnet.sh` and `hack.sh` (respawn scripts first);
- runs every 5 s for 2 minutes after boot, then every 60 s without end, so a restart after a Wi-Fi
  reconnect is also caught;
- never touches `ak_rtsp`, `wpa_supplicant`, `cmdserver`, `msgserver` or `akam_*`;
- uses only `ps` and `kill` (no `pkill`/`killall`), and opens no network socket;
- logs to `/tmp/akam_lockdown.log`.

The stock `anyka_ipc` is removed from the image, which also removes its factory-test mode that opens
Telnet on port 23.

### Exposure window

| Situation | Window in which a telnet/FTP daemon can be reachable |
|---|---|
| Daemons started by APP `service.sh` and layer 1 applied | None: they are never launched |
| Layer 1 had no effect, only layer 2 acts | From the stock launch until the first pass of `akam_lockdown.sh`; on the order of tens of seconds *(estimate, not measured)* |
| Daemons launched from ROOTFS (`rcS`, `inittab`, `rc.local`) | Until the first pass of the safety net after the wrapper starts; ROOTFS is not modified in V1, so this cannot be fixed without a decision to modify ROOTFS |

Measure it on your unit with `akam_hwcheck.sh --boot-window` ([test plan](../hardware-test-checklists.md)).

## 2. Maintenance flag

Create an **empty file named `AKAM_MAINTENANCE` at the root of the microSD card**. The stock
`service.sh` mounts the card on `/mnt`, runs the SD hooks and then unmounts it (`umount -l /mnt`)
long before `akam_lockdown.sh` starts. So the patched `service.sh` records the flag in RAM while
the card is still mounted: right before the first guarded SD hook it runs
`{ [ -f /mnt/AKAM_MAINTENANCE ] || [ -f /mnt/CAMYN_MAINTENANCE ]; } && : > /tmp/akam_maintenance`
(the second test is the deprecated alias, see below). `akam_lockdown.sh` and
`akam_hwcheck.sh` honour that RAM marker (and still the `/mnt/...` file while a card is mounted).

- With the flag present at boot: the patched `service.sh` lets the card's hook scripts run again, and
  `akam_lockdown.sh` logs `maintenance mode`, kills nothing and keeps looping. The flag does **not**
  start Telnet or FTP by itself: it only stops Akam from preventing whatever the card's scripts start.
- **Duration:** maintenance mode lasts **until the next reboot without the flag**. The marker lives in
  RAM (`/tmp`), so removing the card does not end it; a power cycle with the card absent (or without
  the flag file) does. Deleting `/tmp/akam_maintenance` by hand from a shell also resumes the
  lockdown at the next round.
- Without the flag: everything is closed (including Telnet/FTP left running after the card was removed).
- The flag is read once at boot (into the RAM marker); the marker is re-checked every round of the
  safety net. It is never set by the
  watchdog or by a network event; only physical access to the card can enable it. Treat it as exactly
  that: whoever can put a card in the camera can run code as root, as with the stock firmware.
- **No signature on card updates (G15).** Stock `tf_update.sh` runs `system_upgrade` on every `/mnt/*.bin` and
  checks neither a signature nor a hash. `patch_service_sh.sh` guards that call with the maintenance flag
  (`tests/lockdown_test.sh`, section P2b: no flag, nothing is flashed), so a card without the flag cannot reflash
  the camera. With the flag, any `*.bin` flashes it, unsigned. Remove the flag from the card after use.

**Deprecated alias (one release).** The flag was named `CAMYN_MAINTENANCE` in the early-development image
(formerly Camyn). A card that still carries that file keeps working: the patched `service.sh`, the
safety net and `akam_hwcheck.sh` accept it as an alias of `AKAM_MAINTENANCE`, and the last two log or
print a `DEPRECATED` note. Rename the file on your card. The alias is removed in the next release; to
build an image without it, set `AKAM_MAINT_FLAG_LEGACY=` (empty) when running `patch_service_sh.sh`.

If you ever prepared a card with the Action-Smart-Connect-Flasher or the `lsc-tuya-toolkit`, its hook
(`hack.sh`, `telnet.sh`, which opens an unauthenticated telnet on port 24) and its `wifi.conf` stay on
that card. Without the flag the patched `service.sh` does not run them, but **empty the card before
normal use anyway**.

## 3. Test order: keep a way back

1. Wire UART first and keep it attached for the whole first test ([hacking guide](../hacking.md#uart-access)).
   After the flash there is no network shell; UART is the fallback. Without UART, read
   [what can and cannot be recovered](flash-and-restore.md#without-uart-what-can-be-recovered).
2. **First-boot card (recommended, also without UART):** `tools/sd/prepare_first_boot_sd.sh` (or
   `tools/sd/sd_card.sh prepare --mode first-boot`) builds a card with the pinned toolkit payload
   (telnet 24) plus `AKAM_MAINTENANCE`: the first boot then offers telnet 24, kept alive by the RAM
   marker ([flash guide](flash-and-restore.md#first-flash-without-uart-from-the-stock-firmware), step 5).
   Do not put the flag on any other card that holds toolkit/flasher files.
3. Flash, power cycle with the card inserted, and wait a few minutes for the first boot.
4. Check the stream (`rtsp://<camera-ip>:554/`) and run `akam_hwcheck.sh` from the telnet or the UART
   shell (it will WARN about the flag).
5. Only then remove `AKAM_MAINTENANCE`, power cycle, and run `akam_hwcheck.sh` and
   `akam_hwcheck.sh --boot-window` again from the UART console; ports 21, 22, 23 and 24 must be closed.
   Then remove the card and check the stream again (boot without a card).

Details of each check: [test plan](../hardware-test-checklists.md).
