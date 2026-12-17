# No Remote Shell

The image contains no SSH, Telnet or FTP server. The camera is used through its services (RTSP 554, the control port
8091, and the optional MQTT and relay clients). A root shell is only available from the UART console, or from code on a
microSD card that carries the maintenance flag (section 3).

The solar camera's rehearsal card (code on the card, no flash write) can start a root shell on port 24 or an SSH server
when the card holds the files that ask for them; the image itself still has none. See
[the rehearsal card](../av100/rehearsal-card.md#4-optional-shells).

---

## 1. What is removed at build time

On the known stock indoor firmwares (LSC 3215672.2 and 3215672.3) the only Telnet and FTP launches are two lines in the
APP partition's `sbin/service.sh` (`system_run_init`: `tcpsvd 0 21 ftpd -w / -t 1800 &` and `telnetd &`; on .3 they
are already commented out). ROOTFS starts neither: there is no `inetd`, and `rcS` only runs `rc.local`.

`firmware/board/av130/patch_service_sh.sh`, run by `build_firmware.sh`:

- replaces every live line that names `telnetd`, `utelnetd`, `ftpd`, `bftpd` or `vsftpd` (this includes
  `tcpsvd ... ftpd`) by `: # OPENLSC-DISABLED: <original line>`;
- accepts a script whose launches are all commented out already (.3) as long as it finds the SD hook (exit 0 with a NOTE);
- guards the SD card hooks with the maintenance flag (section 3);
- changes nothing else. The exact diff is written to `service_sh.diff` next to the image.

A `service.sh` the patch does not know (exit 2: a line shape it will not guess about; exit 3: no launch line, active or
commented) stops the build. There is no override.

The stock `anyka_ipc` is removed from the image, and with it its factory-test mode that opens Telnet on port 23.

Nothing runs on the camera to kill Telnet or FTP: nothing in the image starts them, which the build gate below checks.

## 2. The build gate

`firmware/board/av130/check_no_remote_shell.sh APP_TREE` runs on the final image tree, after every patch. It
reads every regular text file (scripts, `.ini`, `.conf`, wherever they are; binaries are skipped) and refuses the
image when a live line names `telnetd`, `utelnetd`, `ftpd`, `bftpd`, `vsftpd`, `tcpsvd` or `inetd`, also as
`busybox telnetd`, as a path in a variable or as a process name in an `.ini`. It ignores comments, the
`: # OPENLSC-DISABLED:` lines, and commands that only look for or stop a process (`kill`, `killall`, `pkill`, `pidof`,
`pgrep`, `grep`, `test`): the stock `killall -9 tcpsvd` in `update_tmp.sh` passes.

A hit stops the build with `file:line` of each launch. There is no override. `build_report.txt` records
`remote shell: none`. Host tests: `tests/no_remote_shell_test.sh`, `tests/patch_service_test.sh`.

## 3. Maintenance flag

An **empty file named `OPENLSC_MAINTENANCE` at the root of the microSD card**. The patched `service.sh` runs the stock
SD hooks only when it exists:

- the AP-mode hook: `_ht_ap_mode.conf` and the card's `hostapd`, which `wifi_driver.sh` later runs as root. The SD
  installer uses it for its access point and web page (install, and settings on a camera that runs OpenLSC); `check_card_hook.sh` makes the
  build fail if the patch ever loses this route;
- `hack.sh` and `telnet.sh` of cards prepared with older community toolkits;
- `tf_update.sh`, which flashes every `/mnt/*.bin` with no signature or hash check.

Without the flag none of them runs. With it they run as root: **physical access to a card is root access, by design.**
The image still starts no Telnet with the flag; a toolkit card's own `telnet.sh` opens Telnet on port 24, which is
code from the card. Remove the flag from the card after use, and empty cards that held toolkit files before normal use.

The stock `service.sh` unmounts the card right after its hooks, so the patched one also records the flag in RAM
while the card is mounted: `[ -f /mnt/OPENLSC_MAINTENANCE ] && : > /tmp/openlsc_maintenance`. The marker lasts until the
next reboot; `openlsc_hwcheck.sh` reads it. The flag's Akam name `AKAM_MAINTENANCE` (Akam installs and their cards) is still accepted for one
release (build without it: `OPENLSC_MAINT_FLAG_LEGACY=` when running `patch_service_sh.sh`).

## 4. Checking the camera

`openlsc_hwcheck.sh` ([test plan](../hardware-test-checklists.md)) checks that ports 21, 22, 23 and 24 (and 80) are
closed and that no `telnetd`, `utelnetd`, `tcpsvd` or `ftpd` process runs. Either is a FAIL; with the maintenance
flag or its RAM marker present it is only a WARN. `openlsc_hwcheck.sh --boot-window [N]` samples the listening ports
every second from boot, to catch a port that is open only for a while.

## 5. Test order: keep a way back

1. Wire UART first and keep it attached for the whole first test ([hacking guide](../hacking.md#uart-access)).
   After the flash there is no network shell. Without UART, a camera whose APP does not start is recovered with the
   [restore card](flash-and-restore.md#card-recovery-by-the-boot-loader); read
   [what can and cannot be recovered](flash-and-restore.md#without-uart-what-can-be-recovered).
2. Flash, power cycle, and wait a few minutes for the first boot.
3. Check the stream (`rtsp://<camera-ip>:554/`) and run `openlsc_hwcheck.sh` and `openlsc_hwcheck.sh --boot-window` from
   the UART console. Ports 21, 22, 23 and 24 must be closed.
4. Remove the card, power cycle, and check the stream again.
