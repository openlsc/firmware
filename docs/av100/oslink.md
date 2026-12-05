# OSLINK: the host ↔ AIC8800MC protocol

On the LSC 3225730 the Anyka AK3918AV100N (the host, running Linux) and the AIC8800MC (Wi-Fi/BLE radio and
always-on supervisor) talk over OSLINK, the protocol of the vendor's `libmooslink`. This document describes the
framing, the commands, the events, and the behaviour of the AIC that the open firmware depends on.

Sources: static analysis of the stock host program `app_boot` and of the stock AIC image (see
[aic8800mc.md](aic8800mc.md)), plus live tests. Behaviour marked "measured" was measured on one camera.
OpenLSC's implementation is `firmware/core/oslink.c`; `firmware/aux/osl` and `firmware/aux/hbfeed` are small
standalone tools that speak the same protocol.

## Roles

The AIC is the always-on part of the camera. The host asks it over OSLINK to join Wi-Fi, run DHCP, report
battery, RSSI and wake reason, keep wall-clock time, and to deep-sleep or power the host off. The AIC decides
when the host gets power: it powers the host on at a PIR or timer wake and resets it when the host stops sending
heartbeats. While asleep, only the AIC (and the PIR circuitry) runs.

Pan/tilt, ADC, LEDs, the speaker amplifier and the SD card are host-local (kernel modules and GPIOs on the Anyka);
they do not go through OSLINK.

## Transport

OSLINK runs over a netlink socket, not a UART. The kernel side is the stock `aic8800_netdrv.ko`, which carries
the frames to the AIC over SDIO.

- Socket: `socket(AF_NETLINK, SOCK_RAW, 30)`, bound with `sockaddr_nl{nl_pid = <port id>, nl_groups = 0}`.
- Send: `sendto()` to `{AF_NETLINK, nl_pid = 0 (kernel), nl_groups = 0}`. The buffer is a 16-byte `nlmsghdr`
  followed by the OSLINK frame. `nlmsg_len` = frame length + 16, padded to at least 48; type, flags and seq are 0;
  `nlmsg_pid` is the sender's own port id.
- Receive: the kernel adds netlink alignment padding after `nlmsg_len` (`__nlmsg_put`). A receiver must accept
  it rather than require the datagram length to equal `nlmsg_len`.
- Port ids: the stock `iot` CLI binds 501. OpenLSC uses **778** for the heartbeat owner (`hbfeed` during boot,
  then the main program) and **779** for one-shot side requests (GET_MAC, the 0x62 network ack, AIC OTA).
  Two processes must not bind the same id.
- Reply routing: the driver keeps one peer port for replies and events, taken from recent senders. Events such
  as EVENT_NET_EX (0x54) arrive at the port that sends most often, which in practice is the heartbeat owner.
  A second sender's replies can therefore be delivered to the heartbeat port. Keep other senders idle while a
  request whose reply matters (OTA in particular) is in flight on a different port.

## Frame

Built by `mo_oslink_cmd_send(cmd, data, len)` in stock `app_boot`:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | magic `0x68` |
| 1 | 2 | total length, little-endian: `len + 5` |
| 3 | 1 | command |
| 4 | 1 | reserved (stock does not write it; send 0) |
| 5 | len | data |

There is no checksum. Stock serialises sends with a mutex and pauses 1 ms after each. (Tuya's `0x55AA` UART
framing, which other Tuya cameras use towards their MCU, does not apply to this link.)

Replies and events use the same layout. Command `0x80` is the ACK: byte 5 is the command acknowledged, bytes
6–9 are a `u32` little-endian result (0 = success).

## Host → AIC commands

Names come from stock log strings. "?" marks commands whose meaning is not confirmed. Payload sizes are the
sizes seen at the stock send sites.

| id | meaning | payload bytes |
|---|---|---|
| 0x10 | heartbeat configuration? ("heart") | 5 |
| 0x11 | Wi-Fi action sleep (connected standby with a TCP keepalive; see [below](#connected-standby-0x11)) | 521 |
| 0x12 | power off (`Mo_Mcu_Poweroff`) | 0 / 5 |
| 0x15 | set event (`mcu set event: %02X`) | 0 |
| 0x16 | restore (`iot restore`) | 5 |
| 0x17 | SoC reset (`iot soc_reset`) | 9 |
| 0x18 | deep sleep: `u16` LE seconds + NUL-padded string (the seconds are ignored; see [Deep sleep](#deep-sleep-0x18)) | 66 |
| 0x1a | sleep related | 5 |
| 0x1d | ? | 0 |
| 0x1f | sleep test (`OSLINK_CMD_ACTION_SLEEP_TEST`) | 0 |
| 0x20 | GET_INFO; reply: hardware `u32` at frame offset 5, software `u32` at 9 | 0 |
| 0x21 | GET_STATUS (`Mo_Mcu_GetStatus`); reply carries the wake reason | 0 |
| 0x22 | GET_DATA: battery and RSSI | 0 |
| 0x23 | GET_TIME; reply: epoch seconds `u32` LE at frame offset 5 | 0 |
| 0x25 | GET_MAC; reply: MAC address as `XX:XX:XX:XX:XX:XX` text | 0 |
| 0x27 / 0x2c | SET_MAC / test MAC | 64 / 3 |
| 0x28 | deep sleep variant | 4 |
| 0x2d | ? (time or uptime) | 4 |
| 0x30 | set event | 1 |
| 0x33 | SET_TIME (`Mo_Mcu_SyncTime`): epoch seconds `u32` LE + time offset in seconds `u32` LE | 8 |
| 0x34 | SET_PIR: enable, sensitivity, delay, 180-byte schedule | 190 |
| 0x35 | ? (time) | 3 |
| 0x38 / 0x39 | PIR configuration, hardware variants 2 and 3 | var |
| 0x3d / 0x3e | battery LED / live LED | 1 |
| 0x40 / 0x4f | test mode / power related | 1 |
| 0x56 | start BLE | var |
| 0x60 | WIFI_CONNECT: `ssid[64]`, `pass[64]`, `u8` at 128 | 129 |
| 0x61 | WIFI_DISCONNECT | 0 |
| 0x62 | WIFI_IF: network-event acknowledgement (stock sends `01` after EVENT_NET) | 1 |
| 0x64 | WIFI_SCAN | 1 |
| 0x66 | WIFI_AP_START (stock then runs `udhcpd` on `iot0` at 192.168.66.1) | 64 / 128 |
| 0x67 | WIFI_AP_STOP | 0 / 4 |
| 0x6a | WIFI_CONNECT with a static address: as 0x60, plus ip/mask/gw `u32` LE at 129/133/137 | 141 |
| 0x70 | AIC MQTT client: connect | var |
| 0x71 | AIC MQTT client: disconnect | var |
| 0x72 | AIC MQTT client: subscribe | var |
| 0x7a / 0x7b | labelled "MQTT sleep" / "MQTT sleep AOV"; both enter the proprietary TCP keepalive setup, not an MQTT handoff | 0 |
| 0x7f | connected standby over the AIC MQTT session; **only in a patched AIC image**, see [aic8800mc.md](aic8800mc.md) | 0 |
| 0x85 | ACTION_EVENT_RSP | 2 |
| 0x90 / 0x91 | BLE start / stop | 142 / 0 |
| 0x92 | START_OTA (AIC firmware update mode) | 0 |
| 0xa0 | OTA init: size, `0x12345678`; erases the upgrade area | |
| 0xa1 | OTA data: 1024 bytes + 8 header bytes | |
| 0xa2 | OTA verify (flash readback against the received bytes) | |
| 0xa3 | OTA finish and restart | |
| 0xb0 | **heartbeat tick**, no payload, once per second | 0 |
| 0xb1 | heartbeat supervision on / off: `01` / `00` | 1 |
| 0xf2 / 0xf3 | power-off / deep-sleep sequence | 1–2 |

## AIC → host messages

| id | meaning |
|---|---|
| 0x20 | GET_INFO reply |
| 0x21 | GET_STATUS reply |
| 0x22 | GET_DATA reply |
| 0x23 | time |
| 0x24 | ? (once labelled "PIR event"; stock has no such name and nothing arrives on PIR while awake) |
| 0x25 | MAC |
| 0x50 | EVENT_WIFI (Wi-Fi state) |
| 0x51 | EVENT_NET: ip/mask/gw/dns `u32` at frame offsets 5/9/13/17 |
| 0x53 | power-off notification (stock label) |
| 0x54 | EVENT_NET_EX: same first 16 data bytes as 0x51, plus 7 more; what arrives after a connect following a deep-sleep wake |
| 0x57–0x59 | ring and key events |
| 0x5c | KEEPALIVE_SUCCESS (stock label); emitted when the 0x11 keepalive setup starts, not proof of a login |
| 0x63 | scan result |
| 0x6c | Wi-Fi password error |
| 0x74 | MQTT_RECV: a message for the AIC's own MQTT session |
| 0x80 | ACK |

## Heartbeat

Stock `app_boot` runs a thread that sends `0xb0` (no payload) every second and a GET_DATA (0x22) every fifth
second while no OTA is running. The AIC log shows `SOC Heart Task Start`.

- **The AIC resets the host about 4–5 s after the last 0xb0** (measured). Other OSLINK traffic does not count.
  Killing stock `app_boot` therefore resets the board within seconds.
- `0xb1 00` / `0xb1 01` turn the supervision off and on. The stock CLI (`iot heart 0|1`) compares only the first
  character of its argument, so `iot heart disable` sends nothing.
- Stock `app_watchdog` is a link to `app_boot`. It only checks with `ps` every 10 s that `/mnt/app_fast` and
  `/bin/app_media` exist and kills `app_boot` if not. It never opens `/dev/watchdog`. The kernel's
  `ak_top_wdt` (10 s timeout in the device tree) exists but nothing on stock arms it; opening `/dev/watchdog`
  would arm it.

OpenLSC starts `hbfeed` on port 778 as the first step of `firmware/board/av100/overlay/bin/main.sh`, then hands
the heartbeat to the main program on the same port. If the main program exits, `hbfeed` takes it back.

## GET_STATUS (0x21) and wake reasons

The wake reason is a `u16` little-endian at data offset 4 of the GET_STATUS reply (the stock CLI prints it as
`BOOT: %04X`). Reading does not clear it.

| Value | Meaning |
|---|---|
| 0x0000 | host restarted without an AIC wake: power-on after power loss, or a host `reboot` |
| 0x01, 0x06 | power-off / reset paths (stock) |
| 0x02 | power-on (stock) |
| 0x11 | link lost (treated as unusual by OpenLSC and kept in the field log) |
| 0x21 | network wake (AIC keepalive or MQTT session); also a Wi-Fi wake in stock |
| 0x22 | standby socket closed (AIC static analysis; a separate wake path from 0x21) |
| 0x81, 0x82, 0x85, 0x86 | "work" wakes, handled by stock like PIR (0x81 PIR, 0x85 ring) |
| 0x92 | deep-sleep timer |
| 0x93 | deep-sleep PIR |

A host reboot and a power loss both report 0x0000. The AIC clock tells them apart: it survives a host reboot and
resets only on power loss.

Data byte 12 of the reply follows SET_PIR: `00` after PIR off, `01` after PIR on, `02` as stock leaves it and
after a PIR wake (possibly "armed/triggered").

## GET_INFO (0x20)

Example reply: `68 0d 00 20 00 | 00 00 07 00 06 10 06 00`: hardware 0x00070000, software 0x10060006. These
agree with the AIC boot log (HWVER 00070000, SWVER 00061006) and with `etc/mcu_hwver` / `etc/mcu_swver` in the
stock host image. OpenLSC uses a GET_INFO reply as a read-only liveness check before an AIC OTA.

## GET_DATA (0x22)

The reply data (after the 5-byte frame header) is at least 19 bytes. Example:
`cc 0d 00 00 00 02 05 ae 22 d1 0f 00 00 00 00 00 00 00 c3`.

| Data offset | Field | Example | Confidence |
|---|---|---|---|
| 6 | battery state (`u8`) | 5 | matches the stock CLI |
| 7–8 | battery percent × 100 (`u16` LE) | 0x22ae = 88.78 % | matches the stock CLI |
| 9–10 | battery voltage, mV (`u16` LE) | 0x0fd1 = 4049 mV | plausible |
| 11–12 | battery current (`u16` LE) | 0 | tentative |
| 18 | RSSI, dBm (`s8`) | 0xc3 = −61 | tentative |

Offsets 0–5 and 13–17 are not mapped. The tentative rows can be confirmed by comparing one raw reply with the
stock CLI's `iot data` taken immediately after, with the battery not charging.

## GET_MAC (0x25) and the iot0 address

`aic8800_netdrv` registers `iot0` with a built-in default MAC, `88:00:33:77:69:FF`, and has no
`ndo_set_mac_address`. The board's MAC reaches `iot0` only through the AIC's reply to GET_MAC: while
forwarding the reply to user space, the driver parses its `XX:XX:XX:XX:XX:XX` text into `iot0`'s `dev_addr`.
Stock `app_boot` asks during its network setup. **Without GET_MAC the AIC drops every frame the host sends**,
so the host has no IP traffic at all although Wi-Fi is up.

OpenLSC sends GET_MAC from port 779 at boot, retries up to three times until `iot0` no longer shows the default
address, and does not take `iot0` down afterwards: the driver's open routine does not restart the TX queues
that its close routine stops.

## Time (0x23, 0x33)

The stock firmware has no NTP. It gets the time from the Tuya cloud (or over BLE during pairing), pushes it to the
AIC with SET_TIME (0x33: epoch seconds and an offset in seconds) and reads it back at every boot with GET_TIME
(0x23, no data). Stock accepts the AIC time when it is later than 2020-01-01 and skips SET_TIME when the AIC is
within 15 s.

The AIC clock survives deep sleep and host reboots. It is lost only when the power is; the AIC then starts
again from 00:00.

OpenLSC does the same without a cloud: the main program reads the AIC time at start, queries the NTP servers in
`/etc/config/openlsc/ntp` (`server=NAME` lines, at most three) once the network is up, and writes the result back to
the AIC when it differs by more than 2 s. `GET power.clock` on the control port reports the source: `none`,
`aic` or `ntp`.

## Wi-Fi and the network path

- **Connect** (0x60): `ssid[64]`, `pass[64]`, one byte at offset 128. The frame carries the credentials in clear;
  OpenLSC wipes the buffer after sending and never logs it. 0x6a is the same with a static address.
- Measured with stock running: association in about 2 s and a DHCP lease in about 6 s after the connect.
- **Split stack.** The AIC runs DHCP itself and reports the result in EVENT_NET (0x51), or EVENT_NET_EX (0x54)
  after a deep-sleep wake. The host mirrors it: `ifconfig iot0 <ip> netmask <mask>`, a default route,
  `resolv.conf`, and `ifconfig iot0 mtu 1480`. Host and AIC share one IP address.
- After EVENT_NET stock sends `0x62 01` (WIFI_IF). It is ACKed with result 0. With stock having run first it is
  not needed for the data path; OpenLSC sends it once the network is up, as stock does.
- **The association survives a host reset** (rejoined within 2 s) **but not a deep sleep.** After a deep-sleep
  wake the AIC reports nothing until the host sends a connect; the address then arrives about 9.5 s later as
  0x54. Network up at about 17.5 s of host uptime after a PIR wake is typical (measured).
- **ICMP echo requests to the camera are answered by the AIC** and never reach the host (`Icmp InEchos` stays 0),
  so a ping reply says nothing about the host.
- `iot0`'s RX/TX counters stay 0 while `dropped` grows: the driver does not count. Use `/proc/net/snmp`.
- **Low inbound ports are filtered.** Inbound TCP to the host works on high ports (8080, 8091, 8554 verified);
  port 23 stayed closed with `telnetd` listening. Port 554 was never tested; OpenLSC serves RTSP on 8554.
- Stock broadcasts Tuya LAN discovery on UDP 6667. OpenLSC removes the program that sends it.
- **AP mode** (0x66/0x67): stock runs `udhcpd` on `iot0` with the camera at 192.168.66.1.

## Deep sleep (0x18)

Payload: `u16` little-endian seconds followed by a NUL-padded string, 66 bytes in total. Stock sends 300 s and a
short label; the label has no observed effect. Before it, stock switches the IR LEDs off, stops its SD test
runner and unmounts its configuration partition. **The host loses power within about 3 s of the command**
(measured), without further notice.

**The AIC ignores the seconds field.** Measured with the camera facing a wall so the PIR stayed quiet:

| Seconds sent | Previous wake | Asleep | Wake reason |
|---|---|---|---|
| 600 | power-on (0x0000) | 302 s | 0x92 |
| 0 | timer | 901 s | 0x92 |
| 2 | timer | 900 s | 0x92 |
| 120 | timer | 901 s | 0x92 |
| 3600 | timer | 901 s | 0x92 |
| 3600 | host `reboot` (0x0000) | 302 s | 0x92 |

The first deep sleep after any non-timer wake (power-on, reboot, PIR) lasts about 300 s; every sleep after a
timer wake lasts about 900 s, without further growth. The schedule is fixed in the AIC firmware. Whether another
command changes it is untested. A PIR trigger wakes the host at any time with 0x93 (seen as early as 14 s into a
sleep). See [power.md](power.md) for how the firmware uses this.

## SET_PIR (0x34)

190 bytes. The stock CLI's `sleeptest` sends it followed by 0x1f.

| Offset | Field |
|---|---|
| 0–1 | header: on = `10 87`, off = `00 86`; enable = `b1 & 1` |
| 2–3 | sensitivity: `(b2 >> 1) \| (b3 & 1) << 7` (stock CLI default 20) |
| 4–5 | delay, `u16` LE (stock 5) |
| 6–185 | schedule, 180 bytes; `0xff` = always |
| 186, 189 | 1 |

0x34 is the variant for this hardware (stock's PIR-version function returns 1; versions 2 and 3 use 0x38 and
0x39). Measured behaviour:

- **The PIR is a deep-sleep wake source only.** While the host is awake no OSLINK frame arrives when someone
  moves in front of the camera, with PIR on or off. Detection while awake is video based.
- **SET_PIR off does not disarm the PIR wake.** It is ACKed and status byte 12 goes to `00`, but after a
  following 0x18 a person still woke the camera with 0x93 and byte 12 was back at `02`. The AIC (or the PIR
  circuit) re-arms at sleep entry. Disabling PIR wake is an open problem.
- Stock never sends SET_PIR alone: its sleep path sends SET_PIR and then 0x11 (connected standby); a separate
  branch sends 0x18.

## Connected standby (0x11)

The stock "Wi-Fi action sleep" hands the AIC a TCP endpoint and a login record. The AIC keeps a TCP keepalive to
that server while the host is powered off, and wakes the host when the server sends a wake message.

| Payload offset | Bytes | Field |
|---|---:|---|
| +0 | 4 | server IPv4 as a little-endian integer |
| +4 | 2 | TCP port, little-endian |
| +6 | 2 | login record length, little-endian |
| +8 | 512 | login record (the AIC sends the given length) |
| +520 | 1 | trailer; not used by the AIC's normal 0x11 branch |

There is no synchronous ACK; the AIC emits 0x5c when setup starts and then enters low power. The login record
is a proprietary, vendor-specific structure. The AIC does not validate the server's reply, does not
authenticate wake messages, and **reboots itself after three failed setup attempts**. An all-zero 0x11 followed
by 0x18 made the host restart within about 7 s with wake reason 0x0000 rather than sleep. OpenLSC does not use
0x11. Details are in [aic8800mc.md](aic8800mc.md#connected-standby-in-the-stock-image).

## AIC MQTT client (0x70–0x74)

The AIC firmware contains its own MQTT 3.1.1 client. 0x70 connects it, 0x71 disconnects it, 0x72 subscribes, and
0x74 delivers received messages to the host. Connect and disconnect were verified on a bench broker with the host
awake; subscribe is identified statically. The client uses plain TCP: no TLS, no CA, no broker identity check.
Three failed connection attempts reset the AIC. The stock deep-sleep command 0x18 tears the MQTT session down;
keeping it across a host power-off needs a patched AIC image (command 0x7f), which is experimental. See
[aic8800mc.md](aic8800mc.md) and [power.md](power.md#connected-standby-experimental).

## AIC firmware update (0x92, 0xa0–0xa3)

The stock host can update the AIC firmware over OSLINK:

1. `0x92` enters OTA mode.
2. `0xa0` with the size and `0x12345678` erases the upgrade area. The AIC ACKs only after the synchronous erase
   returns (378 ms measured; allow up to 60 s).
3. `0xa1` sends the image in 1024-byte chunks with an 8-byte header each.
4. `0xa2` verifies the flash by readback against the received bytes. It does not check whether the bootloader
   will accept the image.
5. `0xa3` finishes and restarts the AIC.

Rules learned on the bench:

- ACKs of 0xa0 and 0xa1 do not report flash errors.
- If the ACK of 0xa3 is lost, the outcome is unknown. Do not resend.
- The erase starts at the OEM upgrade slot (`0x08156000`) and covers the requested size. Send only an
  OEM-format compressed container that fits the OEM slot (at most `0x6b000` bytes), never a raw code image:
  the 724,112-byte raw image would request an erase past the end of the captured flash layout.
- The sender must also own the heartbeat for the duration (the regular heartbeat owner paused and resumed on
  every exit), and no other process may send on any netlink port meanwhile (see reply routing above).
- Check that GET_INFO answers before entering OTA mode. Use one request at a time, a 2 s reply deadline outside
  the erase, and no retries.

## The stock `iot` CLI

`app_boot` is a multi-call binary; `/bin/iot` is a link to it. The CLI binds port 501, sends one command, then
stays alive for 30 s to print replies and handle EVENT_NET. Keywords:

`connect <ssid> <pass> [n]`, `con_nodhcp <ssid> <pass> <ip> <mask> <gw>`, `discon`, `rssi`, `mac get|set`,
`test_mac`, `time get|set`, `heart [1|0]` (no argument = one 0xb0), `htension`, `reset`, `reboot`, `restore` (0x16),
`soc_reset` (0x17), `sleeptest` (0x34 + 0x1f), `sleep` (0x11), `uptime`, `info`, `status`, `data`, `olddata`, `led`,
`testmode`, `poweroff`, `log on|off|out`, `adc`, `deepsleep` (0x18, 300 s), `ap info|start|stop`, `scan` (0x64),
`scan result`.

The CLI exists only in the stock image; OpenLSC removes `app_boot` and uses `osl` instead.

## Tools

- `osl <port> <cmd-hex> [byte-hex…]` sends one raw frame and prints the replies in hex for `$OSL_WAIT` seconds
  (default 3); `osl <port> listen <seconds>` only prints. Never pass credentials through it. OpenLSC's
  `main.sh` uses it for GET_MAC, 0x62 and the fallback deep sleep.
- `hbfeed <port> [interval-ms] [logfile] [log-every-s]` sends 0xb0 at the interval and logs counters. It logs
  the bytes of state events only (0x50–0x55, 0x24, 0x57–0x5a), never MQTT (0x74) or scan results (0x63), and
  writes EVENT_NET/EVENT_NET_EX to `/tmp/hbfeed.net` as `ip mask gw dns`.

## Reference binary

Addresses in these documents refer to the stock `app_boot` with SHA-256
`57a12bcbbd1dbf0a8d62f75075e8db761651e417d403ea7dd0eb2596d427c7b3` (static ARM, stripped; file offset =
virtual address − 0x10000).

| Function | Address |
|---|---|
| netlink socket setup / receive thread | `0x37f70` / `0x37efc` |
| netlink send | `0x380a4` |
| `mo_oslink_cmd_send` | `0x37cd0` |
| receive dispatcher | `0x55350` |
| CLI reply printer / CLI main | `0x23570` / `0x24010` |
| heartbeat thread | `0x570dc` |
| deep sleep (`mo_sys_deepsleep`) / 0x18 builder | `0x11ae8` / `0x5924c` |
| sleep path (SET_PIR, then 0x11) | `0x581f4` |
| wake-reason handling | `0x12228` |
| SET_PIR builder (CLI) | `0x23e5c` |
| connected-standby login record builder | `0x54994` |

## Open questions

- Whether any command changes the fixed 300 s / 900 s timer schedule.
- How to keep the PIR from waking the host.
- The meaning of 0x24 and of GET_DATA offsets 0–5 and 13–17.
- Whether `osl`'s 0x18 is honoured when no main program session ran before it (the main program's identical
  frame works; a reset by heartbeat loss covers a refusal).
