# Hardware test checklists

Tickable checklists for people who test OpenLSC on real hardware. Tick a box only after you have seen the result on
your own camera. What was already tested, and where: [testing status](testing-status.md).

Send results as an issue or a pull request. Remove Wi-Fi names, passwords, MAC addresses and real IP addresses from
anything you post. **Never attach a backup, a dump or an image.**

## Camera checklist (acceptance)

| # | Criterion | How to check | Done |
|---|---|---|---|
| 1 | Hardware reference confirmed (`3215672.3`, SI `D26228`) | Label; `/proc/mtd`; the hardware verdict of `build_firmware.sh` ([backup guide](manual/backup-uart.md)) | [x]|
| 2 | 8 partitions backed up with SHA-256 | The installer card's backup, or the [backup guide](manual/backup-uart.md) checklist | [x]|
| 3 | Boots without a microSD | Remove the card after provisioning, power cycle: the stream plays; `openlsc_hwcheck.sh` from the UART console | [x]|
| 4 | Wi-Fi connects automatically | Camera appears on the network after power-on; `wpa_supplicant` and `udhcpc` PASS in `openlsc_hwcheck.sh` | [x]|
| 5 | H.264 1080p stream | `ffprobe rtsp://<camera-ip>:554/` and a viewer, 1920x1080 | [x]|
| 6 | Microphone audible (the L16 track exists; listening still to do) | Listen to the stream audio | [ ] |
| 7 | Night mode works | Cover the lens / darken the room: IR-cut switches, image stays usable | [x]|
| 8 | Port 8091 works (read-only from the network) | `openlsc_hwcheck.sh` LIST check and `debug:` line, `nc <camera-ip> 8091` `GET` from the PC works and `SET` is refused, `ak_rtsp ctl SET led.status on` on the camera still works, `openlsc_debug.sh on` then a PC `SET` works and stops after `off` | [x]|
| 9 | No remote shell | With no card, ports 21 to 24 closed from the PC; a root shell only on the UART console, or on telnet 24 with a card carrying `OPENLSC_MAINTENANCE` (community toolkit card only) | [ ] |
| 10 | Persists after a power cut | Cut power, reconnect: same settings, the stream comes back | [x]|
| 11 | FTP off | Port 21 closed (same checks) | [x]|
| 12 | No Internet dependency | Put the camera on a segment with no route out; everything above still works | [ ] |
| 13 | Memory acceptable | Free memory and RSS in `openlsc_hwcheck.sh` (section 4) | [x]|
| 14 | Image fits in APP | `build_report.txt` free bytes, and a successful flash | [x]|
| 15 | Restore documented and (your decision) rehearsed | [Flash and restore](manual/flash-and-restore.md) | [ ] documented; done on a 3215672.3 (the restore card twice, and the UART route on a broken APP) |


### MQTT (optional, needs a camera and a broker)

Not run on a camera yet. Use a test broker (see [MQTT and Home Assistant](mqtt.md#5-try-it-without-a-broker-a-temporary-mosquitto-on-your-computer)) or Home
Assistant with its Mosquitto add-on.

| # | Check | How | Done |
|---|---|---|---|
| M1 | Off by default: no thread, no socket | Fresh image, no MQTT file: `openlsc_hwcheck.sh` says `MQTT is off: ak_rtsp holds no outbound TCP connection`; `for p in $(pidof ak_rtsp); do grep -qa openlsc_klog /proc/$p/cmdline || ls /proc/$p/task; done` (pidof also lists the kernel log filter) has the same number of threads as an image without MQTT (record both) | [ ] |
| M2 | MQTT set with the installer card (or `openlsc_mqtt.sh set` on the camera), then `openlsc_mqtt.sh test` | Wrong password: test says refused; right password: test says ok; `openlsc_mqtt.sh status` shows `connected` | [ ] |
| M3 | Home Assistant entities | One device `openlsc-XXXX` with all entities of [the table](mqtt.md#3-what-home-assistant-gets) | [ ] |
| M4 | Controls work both ways | Each select, number, switch and button in Home Assistant changes the real LED, IR LEDs, night mode, volume (hear it), picture (see it), talk switch, beep; a change made on the camera (`ak_rtsp ctl SET led.status off`) shows up in Home Assistant within about 2 s | [ ] |
| M5 | Sensors plausible | Compare CPU load with `top`, Wi-Fi signal with `iwconfig` or `GET net.wifi_rssi` on 8091, frame rate and bitrate with `GET video.fps_actual` and `GET video.bitrate`; temperature present or absent as the camera reports | [ ] |
| M6 | Availability | Kill `ak_rtsp` on the camera (the wrapper restarts it) or unplug it: the device shows unavailable within about 90 s (last will), then available again | [ ] |
| M7 | Broker restart | Stop and start the broker: the camera reconnects (delay 5 s growing to 60 s) and publishes discovery again | [ ] |
| M8 | One outbound connection, video untouched | `openlsc_hwcheck.sh` says `MQTT is on: ak_rtsp holds one outbound TCP connection`; frame rate (`video.fps_actual`) and bitrate unchanged compared with MQTT off, over a 10 minute stream; free memory and `ak_rtsp` VmRSS recorded with MQTT off and on (budget: the delta must stay under 100 KB) | [ ] |
| M9 | Hostile input | `mosquitto_pub` to `BASE/volume/set` with `101`, `-1`, `5;reboot`, an empty and a 10 KB payload, to `BASE/reboot/set`, `BASE/uptime/set` and a retained `BASE/beep/set PRESS`: nothing changes, the camera stays connected | [ ] |
| M10 | Broker down at boot | Enable MQTT, power cycle with the broker stopped: the stream comes up as usual, MQTT state is `error:connect`, and it connects once the broker is back | [ ] |


## Post-flash check script

`tools/hw_tests/openlsc_hwcheck.sh` is a read-only POSIX `sh` script. It never writes to flash or CONFIG,
never kills or starts anything, and never prints key material. It prints `PASS`, `FAIL`, `WARN`,
`UNKNOWN` and `INFO` lines, then facts, and exits 0 if there is no `FAIL`. It is **not** installed in
the image; it has run on the test cameras. Copy it to the microSD card and run it from the UART console or the
maintenance telnet (port 24, card carrying `OPENLSC_MAINTENANCE`):

```sh
sh /mnt/openlsc_hwcheck.sh | tee /mnt/hwcheck-1.txt
```

It checks, in sections: listening sockets (554 and 8091 expected; 21, 22, 23, 24 and 80 must be closed;
any UDP listener other than the DHCP client on 68 is flagged), processes (`ak_rtsp`, `wpa_supplicant`, `udhcpc` present;
`anyka_ipc`, `telnetd`, `utelnetd`, `tcpsvd`, `ftpd` absent), resident memory, mounts and `/proc/mtd`,
the maintenance flag, a `LIST` to port 8091,
the debug flag of 8091 (`debug:` info line, WARN while it is on), entropy, the OpenLSC logs, and system facts.

Details worth knowing: the `ak_rtsp` CPU use is the delta of
`/proc/PID/stat` over ~2 s (no `top`). The night check reads `night.mode` and samples `night.state` four
times over ~20 s through 8091 (each sample is a short connection; 8091 serves 4 clients at once, so
no other client is disturbed) and WARNs if it changed more than once; `HWCHECK_NIGHT_SAMPLES=0` disables it.

Run order (the first run is expected to WARN about the maintenance flag if you left it in place):

1. Right after the first boot: `openlsc_hwcheck.sh`. Save the output.
2. **Exposure window**: reboot, and start the sampler as early as you have a shell (UART console), with
   the output on the card, not in RAM:
   ```sh
   sh /mnt/openlsc_hwcheck.sh --boot-window 180 > /mnt/bootwindow.log 2>&1 &
   ```
   It samples ports 21, 23 and 24 every second (default 120 s if no number is given) and prints the
   uptime of each sample plus first/last seen per port. A forbidden port open on the first line means
   the window began before you started measuring: the result is then a lower bound.
3. After removing `OPENLSC_MAINTENANCE`: power cycle, run `openlsc_hwcheck.sh` and `--boot-window` again.
   Ports 21, 23 and 24 must be closed.
4. Power-cut test, then repeat step 3 without the card inserted.
5. Reconnect test: restart your router or Wi-Fi and run the port check again to see that nothing reopens.
6. Manual checks the script only reminds you of: microphone, night mode, 8091 `LIST` / `GET` from the PC, `SET` refused from the PC, `SET` after `openlsc_debug.sh on`,
   a stream viewer for 1080p.

Compare the port check from outside too: `nmap -p 21,22,23,24,80,554,8091 <camera-ip>`.
