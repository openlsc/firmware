# Firmware Patch Templates

These files are the patch applied on top of your own stock `app_extracted/`
dump to produce the de-Tuyafied `app_patched/` tree. Used automatically by
`firmware/board/av130/build_firmware.sh` — see `docs/manual/build.md` for the
full walkthrough. Listed here individually so the diff against stock is easy to read.

| File | Installed as | Purpose |
|---|---|---|
| `_ht_process.ini` | `local/_ht_process.ini` | Single process entry launching the wrapper |
| `ak_rtsp_wrapper.sh` | `sbin/ak_rtsp_wrapper.sh` | Starts the Akam helpers in the background, Wi-Fi, then `ak_rtsp` |
| `akam_rtsp_auth.sh` | `sbin/akam_rtsp_auth.sh` | Run in a shell on the camera: turns the optional RTSP Digest login on or off (`status`, `set`, `set-creds`, `disable`; also keeps a clear-text copy in `/etc/config/akam/credentials`); see the README |
| `akam_hostname.sh` | `sbin/akam_hostname.sh` | Network hostname (`set`, `show`, `status`, `reset`, `apply`); default `akam-XXXX` from the wlan0 MAC; stored in `/etc/config/akam/hostname` |
| `akam_debug.sh` | `sbin/akam_debug.sh` | Run in a shell on the camera: debug mode of the control port 8091 (`on [MINUTES]`, `off`, `status`); lets the network write for a while, RAM-only; uses `ak_rtsp ctl` |
| `akam_net.sh` | `sbin/akam_net.sh` | Started detached by the wrapper: every 30 s checks `wpa_supplicant`, `udhcpc` and the IPv4 address of wlan0 and repairs them with growing delays; does nothing without `/etc/config/wpa_supplicant.conf`; log `/tmp/akam_net.log` |
| `akam_ntp.sh` | `sbin/akam_ntp.sh` | Run in a shell on the camera: opt-in time sync (`set SERVER...` up to 3, `off`, `status`); writes `/etc/config/akam/ntp`; the wrapper starts `akam_ntp.sh run` at boot only when that file exists (one-shot BusyBox `ntpd -q`, retried until the clock is 2024 or later, then every 6 h) |
| `akam_mqtt.sh` | `sbin/akam_mqtt.sh` | Run in a shell on the camera: optional MQTT client with Home Assistant discovery (`set HOST PORT USER` with the password on stdin, `option`, `disable`, `forget`, `status`, `test`); writes `/etc/config/akam/mqtt` and the 0600 password file `mqtt_pass`, then `ak_rtsp ctl MQTT reload` |
| `patch_ethernet_hostname.sh` | host tool, not installed | Build-time patch of `sbin/ethernet.sh`: the DHCP hostname comes from `akam_hostname.sh show` (fallback `akam`) |
| `patch_service_sh.sh` | host tool, not installed | Build-time patch of `sbin/service.sh`: removes the stock Telnet/FTP launches, guards the SD hooks with the maintenance flag |
| `check_no_remote_shell.sh` | host tool, not installed | Build gate: refuses an APP tree in which any text file still starts telnetd, utelnetd, ftpd, bftpd, vsftpd, tcpsvd or inetd; see `docs/manual/no-remote-shell.md` |
| `check_card_hook.sh` | host tool, not installed | Build gate: the SD card rescue route (AP-mode hook guarded by `AKAM_MAINTENANCE`) survived the patch |

The build also edits two stock scripts with one-line `sed` patches in `build_firmware.sh`:
`sbin/drop_caches.sh` (`sleep 5` becomes `sleep 60`) and `sbin/main.sh` (`klogd -n &` becomes
a small loop that runs `ak_rtsp klog` (the filtered kernel log), restarts it if a signal kills it (up to 5 crashes in a row; a run over 60 s resets the count, a plain `kill` is not counted), and runs the stock `klogd` only when it cannot start or after that).

The two sections below describe the first two files. The Akam scripts document themselves in their
headers.

## `_ht_process.ini` → `app_patched/local/_ht_process.ini`

Stock's version has three process entries:

```ini
[process_0]
name = anyka_ipc
...
[process_1]
name = rtspserver
...
[process_2]
name = nvtservice
...
```

This template reduces it to a single entry that launches `ak_rtsp_wrapper.sh` instead
of `anyka_ipc`. `rtspserver`/`nvtservice` are dropped entirely — they're already inert
on stock firmware (gated behind `onvif_switch = 0` in `_ht_sw_settings.ini`, which is
never flipped on), so removing their process entries changes nothing at runtime.

**Do NOT** touch `cmdserver`/`msgserver` — they are not process-list entries (they're
started directly from `service.sh`) and are pure local IPC, not Tuya cloud clients.
Removing them causes a boot stall. See `docs/how-it-works.md`.

## `ak_rtsp_wrapper.sh` → `app_patched/sbin/ak_rtsp_wrapper.sh`

`process_0`'s actual entry point. First starts `akam_net.sh`, `akam_relay.sh` and (when configured) `akam_ntp.sh` in the
background (fire and forget, only if present and executable). Then brings up WiFi manually (DHCP) before exec'ing
`/usr/bin/ak_rtsp`, since `ethernet.sh` skips WiFi bring-up whenever
`/tmp/_ak39_factory.ini` is present (its own factory/production-test gate) — relevant
if you keep an `_ak39_factory.ini` on the SD card as a fallback path back to stock
factory-demo RTSP mode.
