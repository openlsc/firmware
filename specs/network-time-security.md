# Network, time and security

This file covers how the camera stays on the network (Wi-Fi supervisor, DHCP host name), how it learns the time (opt-in
NTP), how it is administered (no remote shell: a root shell only on the UART console; debug flag), how Telnet and FTP are kept off, and which
ports are open by default.

Status: **hardware-validated** on two cameras (on an image that still had an SSH server): clean boot, Telnet and FTP
closed, ports 554 and 8091 with no UDP listener, opt-in NTP, DHCP host name. **host-tested only**: the Wi-Fi supervisor
under injected faults (it runs in the flashed image but no fault was injected), port 22 closed (the SSH server was
removed after that validation), Telnet staying off after a Wi-Fi reconnect (never tested on a camera).

## 1. Open ports by default

| Port | Protocol | Service | Default |
|---|---|---|---|
| 22 | TCP | none (the image has no SSH server) | **closed** (not listened on) |
| 554 | TCP | RTSP | open |
| 8091 | TCP | Control port | open (read-only from the network) |
| 68 | UDP | DHCP client (`udhcpc`) | open (client) |
| 21, 23, 24 | TCP | FTP, Telnet, Telnet of a toolkit card's own hook | **closed** (never opened in normal operation) |
| 80 | TCP | none (no HTTP service) | **closed** (not listened on) |
| 3702 | UDP | none (no device discovery) | **closed** (not bound) |
| 123 | UDP | NTP client | outbound only, only when NTP is enabled; no listener |
| MQTT broker port | TCP | MQTT client | outbound only, only when MQTT is enabled |

`tools/hw_tests/openlsc_hwcheck.sh` (run on the camera from the UART console, read-only) checks TCP listeners, UDP sockets
(`/proc/net/udp` and `udp6`: only port 68; ephemeral client ports 32768 to 60999 are listed as
information) and a process allow-list: `init syslogd klogd wpa_supplicant udhcpc watchdog ak_rtsp_wrapper ak_rtsp openlsc_*
sh ash sleep drop_caches`, plus the short-lived tools OpenLSC's own scripts call (`ntpd timeout nice ps grep logger
kill cat date wc tail sync mv`). `msgserver` and `cmdserver` are a warning ("vendor daemon, review"); `anyka_ipc`, Telnet
and FTP are failures.

## 2. Wi-Fi supervisor (`openlsc_net.sh`)

Started detached by the wrapper. It must never delay or break `ak_rtsp`.

- Does nothing at all when `/etc/config/wpa_supplicant.conf` is absent (wired or unconfigured camera).
- Every 30 s checks that `wpa_supplicant` for `wlan0` and `udhcpc` for `wlan0` run and that `wlan0` has an IPv4 address.
- Healthy: it resets its failure state. Otherwise it repairs, escalating:
  - a daemon missing: start it (`wpa_supplicant` first, then `udhcpc` with the host name from `openlsc_hostname.sh show`);
  - both run but no IPv4 address: the first attempt only waits (the supplicant may be roaming); then it restarts
    `udhcpc`; from the 4th attempt (about 7 minutes) it restarts `wpa_supplicant` too.
- Between two attempts it waits 1, 2, 4, 8, then 10 checks (30 s up to 5 min), so a router that is off for an hour
  costs one cheap check every 5 minutes, not a restart storm.
- BusyBox applets only (no `pgrep`, `tr`, `mktemp`). Log `/tmp/openlsc_net.log` (100 lines, trimmed to 50) and syslog.
- Wi-Fi power save is not changed (the default of the vendor driver stays).
- Liveness of the video process, also on a wired camera: at every check it asks the control port on 127.0.0.1
  (`ak_rtsp ctl GET sys.uptime`, cut off after 8 s); any answer, even `ERR busy`, counts. Three checks in a row without an
  answer from the same process (the `ak_rtsp` whose parent is the wrapper): `SIGKILL`, and the wrapper starts it again
  (counted as a crash, so the respawn backoff applies). The stock watchdog only restarts a process that exited and the
  software stall watchdog runs inside the process, so without this a deadlock of the whole process left the camera
  without video until a power cycle. It stands aside while `/tmp/ota.lock` exists or `flash_tool` runs, while no video
  process runs, and while `/tmp/openlsc_live.off` exists (a RAM switch for debugging).
  The split with the software stall watchdog inside `ak_rtsp` (`swdog.h`): one thread that wedges while the rest of the
  process runs (the video and RTSP loop, which serves port 554, the AE thread, the control accept loop) or an encoder that
  stops producing frames is its job (exit 70 after 60 s, or 30 s without a frame); this check covers what it cannot see,
  the whole process frozen. A process stuck in an uninterruptible kernel wait (state D) ignores `SIGKILL` too: neither
  recovers from that, only a reboot does.

## 3. Host name and DHCP

- `/usr/sbin/openlsc_hostname.sh`: `set NAME`, `show`, `status` (`effective`, `configured`, `default`, `kernel`), `reset`,
  `apply`. Stored in `/etc/config/openlsc/hostname` (mode 0644, written atomically, then `sync`).
- Rules: RFC 1123 single label, 1 to 32 characters of `A-Za-z0-9-`, no leading or trailing `-`, not all digits, stored
  lowercase. A stored name that fails the rules is ignored.
- Default: `openlsc-XXXX`, where `XXXX` is the last 4 hex digits of the `wlan0` MAC (lowercase); `openlsc` when the MAC is
  unreadable.
- The wrapper runs `apply` at every start (`hostname <effective>`) and passes the name to `udhcpc -x hostname:<name>`.
  The patched stock `ethernet.sh` does the same through `show`.
- DHCP is **not** restarted when the name changes: `udhcpc` removes the address when it starts, which would cut the
  stream. The router sees the new name at the next boot. The installer card restarts the camera after writing.
- The name is also the MQTT default base topic and client id, and `sys.hostname`.
- The control port cannot set the host name (read-only key).

## 4. Time (`openlsc_ntp.sh`)

The camera has no RTC and boots in the past. NTP is **off by default**: no file, no helper, no network traffic.

| Command (root shell on the camera) | Effect |
|---|---|
| `set SERVER [SERVER [SERVER]]` | Save 1 to 3 servers (host names or dotted IPv4 addresses) in `/etc/config/openlsc/ntp` and start |
| `off` | Remove the setting and stop the helper |
| `status` | Servers, the camera clock, whether the helper runs, last log line |
| `run` | The loop; started by the wrapper at boot only when the file exists |

- File: one `server=NAME` line per server, at most 3, LF only, mode 0600. A name is letters, digits, hyphens and dots and
  cannot start with a hyphen (it can never be taken as an option by `ntpd`). Anything else is refused (exit 2).
- `run` uses BusyBox `ntpd -n -q -p S ...` in one-shot mode, killed after 60 s by `timeout` when that applet exists, at
  `nice -n 10`. It is not a daemon: no resident process, no UDP socket kept open, no listener for the port audit. The
  camera crystal drifts about a second in 6 hours, enough for time stamps.
- Until the clock is 2024 or later it retries after 15, 30, 60, 120, 300 and then 600 s (the network may still be coming
  up); once set it syncs again every 6 hours.
- The clock is stepped by `ntpd`; a step during a viewing session shifts the RTCP wall clock once (the stream itself uses
  the monotonic clock).
- Log `/tmp/openlsc_ntp.log` (100 lines). Exit codes: 0 ok, 1 failure, 2 usage or invalid server.

## 5. No Telnet or FTP server

The image starts no Telnet or FTP server, and nothing on the camera has to close one. On the known stock indoor firmwares
(LSC 3215672.2 and .3) the only launches are `tcpsvd 0 21 ftpd ...` and `telnetd` in the APP's `sbin/service.sh` (already
commented out on .3); ROOTFS starts neither (no `inetd`, `rcS` only runs `rc.local`).

**Build-time patch of `sbin/service.sh`** (`patch_service_sh.sh`, host tool; deterministic and idempotent):

1. Every non-comment line that mentions `telnetd`, `utelnetd`, `ftpd`, `bftpd` or `vsftpd` (also `tcpsvd ... ftpd`) is
   replaced by `: # OPENLSC-DISABLED: <original text>` (the no-op keeps the shell syntax valid).
2. Every non-comment line that runs an SD hook (mentions `_ht_ap_mode.conf`, `hack.sh`, `/mnt/.../hostapd`,
   `/mnt/telnet.sh`, or runs `tf_update.sh`) gets the guard `[ -f $OPENLSC_MAINT_FLAG ] &&` (inside the condition for an
   `if` line, a prefix otherwise). `tf_update.sh` runs the stock `system_upgrade` on every `/mnt/*.bin` at each boot, so
   without the guard any inserted card could reflash the camera.
3. Before the first guarded hook one line records the flag in RAM: `[ -f <flag> ] && : > /tmp/openlsc_maintenance`
   (stock `service.sh` unmounts the card right after its hooks; `openlsc_hwcheck.sh` reads the marker).
4. No other line changes. Exit codes: 0 patched or already patched (also a script whose launches are all commented out,
   with a NOTE, when the SD hook is found); 1 usage or I/O; 2 a matching line has a shape the script refuses to guess
   (continuation, compound command, `elif`/`while`/`case`) or the result fails `sh -n`, nothing written; 3 no Telnet/FTP
   launch line found. The build treats 2 and 3 as fatal, with no override.

**Build gate** (`check_no_remote_shell.sh`, host tool, run on the final tree): every regular text file is read; a live
line that names `telnetd`, `utelnetd`, `ftpd`, `bftpd`, `vsftpd`, `tcpsvd` or `inetd` as a word (also `busybox telnetd`,
an assignment, an `.ini` value) fails the build with `file:line`, unless the command only looks for or stops a process
(`kill`, `killall`, `pkill`, `pidof`, `pgrep`, `grep`, `test`). Comments and `OPENLSC-DISABLED` lines are skipped. No
override.

**Maintenance flag.** The file `OPENLSC_MAINTENANCE` at the root of the microSD card (the stock firmware mounts the card on
`/mnt`) enables the SD hooks for install and recovery (the SD installer's access point, toolkit hooks, `tf_update.sh`).
They run as root: the flag is physical access, documented as such. With it any `*.bin` on the card can reflash the camera
and nothing is signed. The Akam flag name `AKAM_MAINTENANCE` is a deprecated alias still honoured, for Akam installs.

The hardware check verifies that ports 21 to 24 are closed and no `telnetd`, `utelnetd`, `tcpsvd` or `ftpd` runs (FAIL;
WARN while the maintenance flag or marker is present); `openlsc_hwcheck.sh --boot-window [N]` samples the listening ports
every second from boot.

## 6. Debug flag (`openlsc_debug.sh`)

`openlsc_debug.sh on [MINUTES]` (1 to 1440, default 60), `off`, `status` talks to the control port through
`ak_rtsp ctl`. It sets the RAM-only debug flag described in [control-port.md](control-port.md): remote peers may write,
read `LOG` lines and see `net.ssid` and `net.mac`. Off at every start, off by itself after the delay.

## 7. Secrets

| Secret | Where | Protection |
|---|---|---|
| Wi-Fi password | `/etc/config/wpa_supplicant.conf` | Written with `umask 077`, mode 0600 by OpenLSC's tools |
| RTSP Digest hash | `/etc/config/openlsc/rtsp_auth` | 0600 |
| Clear-text stream password | `/etc/config/openlsc/credentials` | 0600; refused by the reader when readable by others; opened with `O_NOFOLLOW` |
| MQTT broker password | `/etc/config/openlsc/mqtt_pass` | 0600; refused when readable by others |

All of these are inside a CONFIG backup. Secrets never appear in `argv`, logs, state files or the control port. There is
no remote login service on the camera (no SSH server; Telnet and FTP closed); the serial console and a maintenance card
remain physical access.
