# LSC 3225730 (AV100) documentation

Technical documentation for the LSC 3225730, a battery/solar pan-tilt camera built around an Anyka AK3918AV100N
host SoC and an AICSemi AIC8800MC Wi-Fi/BLE chip that also supervises power. OpenLSC replaces the stock Tuya host
software on the Anyka with open firmware; the AIC keeps its stock firmware and is driven over OSLINK.

The facts here come from static analysis of the stock firmware and from live tests. Values marked "measured" were
measured on one camera; other units or firmware versions may differ.

| Document | Contents |
|---|---|
| [hardware.md](hardware.md) | Board components, pads and consoles, flash layout and partitions, stock software, GPIO map |
| [app2-format.md](app2-format.md) | The APP2 "fast fs" partition format, the boot path, how the OpenLSC image is composed, `main.sh` |
| [oslink.md](oslink.md) | The host ↔ AIC protocol: transport, framing, commands, events, heartbeat, wake reasons, Wi-Fi, time, sleep, AIC OTA |
| [power.md](power.md) | Wake and sleep behaviour, the awake policy, stay-awake, boot-loop protection, experimental connected standby |
| [aic8800mc.md](aic8800mc.md) | AIC firmware: image layout, console, boot ROM recovery, connected standby analysis, the post-wake crash |
| [media.md](media.md) | Video and audio differences from the AV130, encoder bring-up, first-frame timing, talk, lights, pan/tilt measurements |
| [npu.md](npu.md) | Person detection with the NPU by reusing the stock `app_media` from the owner's flash; thresholds |
| [sd-recording.md](sd-recording.md) | Event clips on the SD card, rotation, the loopback clip server, card health |
| [rehearsal-card.md](rehearsal-card.md) | Running a build from the card without writing the flash: card layout, logs, optional debug shells |

## Code map

| Path | Role |
|---|---|
| `firmware/core/oslink.c` | OSLINK transport, heartbeat, requests and events |
| `firmware/core/power.c` | Wi-Fi bring-up, wake handling and the sleep policy |
| `firmware/core/rec.c` | SD clips and the clip server |
| `firmware/core/npu.c` | Person detection client |
| `firmware/board/av100/compose.py` | Builds the APP2 image from the owner's stock dump |
| `firmware/board/av100/overlay/bin/main.sh` | Boot script that replaces the stock one |
| `firmware/aux/osl` | Sends one raw OSLINK frame, prints replies |
| `firmware/aux/hbfeed` | Standalone heartbeat sender used during boot and as fallback |
| `firmware/aux/npu-av100` | NPU helper that runs the stock detector code in place |
| `firmware/relay` | Relay client for remote access |

Settings live in `/etc/config/openlsc/` on the CONFIG partition. The main program is currently installed as
`/usr/bin/ak_rtsp`.

## Quick facts

| | |
|---|---|
| Host | Anyka AK3918AV100N, ARMv5TE, 64 MB RAM, Linux 4.4.282 |
| Flash | 8 MiB SPI NOR |
| Sensor | SC431AI, 2560 × 1440 at 15 fps, H.264 |
| Radio/supervisor | AIC8800MC, stock firmware, OSLINK over SDIO (netlink protocol 30 on the host) |
| Host consoles | `ttySAK0` at 115200 8N1 (pads not identified); AIC console at 921600 8N1 |
| Ports | RTSP 8554, control 8091 (LAN); clip server 8092 (loopback only) |
| Stock AP subnet | 192.168.66.0/24, camera at 192.168.66.1 |
| Sleep | deep sleep with PIR and timer wake; timer fixed at about 5 min, then 15 min |
