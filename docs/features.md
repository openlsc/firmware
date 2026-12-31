# Features and protocols

Everything OpenLSC implements on the validated indoor camera (LSC Smart Indoor 1080p, article `3215672.3`), with its
default, its port and how well it is tested. Technical details of each item are in [`specs/`](../specs/README.md). The
solar camera (LSC 3225730) has its own pages: [solar camera](av100/README.md).

**Status labels**

| Label | Meaning |
|---|---|
| hardware-validated | Ran on a real camera as part of a flashed image or a RAM test, and the result was recorded |
| host-tested only | Covered by tests on a PC (fake cameras, fixtures). Never run on a camera |
| experimental | Opt-in, incomplete or unproven. Do not rely on it |

The evidence, test by test: [testing status](testing-status.md).

## Video and audio

| Feature | Default | Port | Status | Notes |
|---|---|---|---|---|
| RTSP 1.0 server, H.264 Main profile, 1920x1080 | on | TCP 554 | hardware-validated | Any URL path gives the same stream. TCP interleaved and UDP transports. **One client at a time**; a second one gets `503` |
| Frame rate | 15 fps | | hardware-validated (15, 25) | Only 10, 15, 20 or 25 fps. 20 fps was only seen in a RAM test. Night mode always runs at 10 fps. 30 fps is refused (picture too dark) |
| Bitrate and key-frame interval | 1536 kbit/s, 2 s | | host-tested only | Bitrate 500 to 3000 kbit/s, key frames every 1 to 4 s. Applied at the next restart of the video service |
| Microphone track | on | in the RTSP stream | hardware-validated | **L16** (raw 16-bit PCM, 8 kHz, mono), not G.711. Can be turned off (`audio.mic_enable 0` on port 8091 from the camera, host-tested only) |
| RTSP Digest authentication | off (the install card turns it on) | TCP 554 | hardware-validated | One user and password, set with the installer card or `openlsc_rtsp_auth.sh set USER` on the camera |
| Speaker output and two-way audio (G.711 PCMU/PCMA over the RTSP audio backchannel, ONVIF Streaming Specification Require header) | on, needs the video password | in the RTSP session | hardware-validated (talk), host-tested only (speaker volume and beep) | Used by go2rtc, Frigate, Home Assistant. Speaker volume default 100 |
| Picture settings (brightness, contrast, saturation, sharpness) | 0 | via 8091 | checked in RAM on one camera | Not yet checked on the final image |
| Day/night switching with IR-cut filter and IR LEDs | automatic | | hardware-validated | Includes a night probe so the IR LEDs do not fool the exposure reading |
| Status LED (front, blue) | on | | hardware-validated | `on`, `off`, or `auto` (blinks while starting or streaming) |
| Motion detection on the camera, with a lead-in video buffer for a recorder that connects on motion | off | via 8091 (`md.*`) | checked on one camera | Turn on with the installer card, or `ak_rtsp ctl "SET md.enabled 1"` in a root shell on the camera. State and counters only: nothing is recorded or sent by the camera ([keys](../specs/control-port.md#66-motion-detection)) |

Not offered on the indoor camera: other resolutions, a second (sub) stream, mirror or flip, recording to microSD.

**Planned, not built yet:** the camera's own web interface (HTTPS, admin password), JPEG snapshots, solar power
profiles, and uploading updates through the web interface.

## Home automation and discovery

| Feature | Default | Port | Status | Notes |
|---|---|---|---|---|
| MQTT 3.1.1 client | off | outbound TCP to your broker (usually 1883) | host-tested only | One connection, no TLS (the password travels in clear on the LAN). The camera never runs a broker |
| Home Assistant MQTT discovery | on, when MQTT is on | | host-tested only | One device with sensors, switches, numbers and buttons ([MQTT](mqtt.md)) |
| Control port | on, read-only from the network | TCP 8091 | hardware-validated | Text commands (`LIST`, `GET`, `SET`): metrics for monitoring, settings from the camera itself. `openlsc_debug.sh on` on the camera lets the network write for a while |

Recorders and apps reach the camera by its RTSP address: there is no device discovery. ONVIF is a trademark of
ONVIF, Inc.; OpenLSC implements only the RTSP audio backchannel header of its streaming specification and is not an ONVIF
product.

An optional gateway, [tools/onvif-gateway](../tools/onvif-gateway/README.md), runs on another machine of the LAN (a
Home Assistant host, for example) and answers ONVIF discovery, device, media and pan/tilt requests for one camera: it
advertises the camera's RTSP address and turns pan/tilt moves into the camera's MQTT buttons. It is host-tested only and
is not an ONVIF-conformant product either.

## System and security

| Feature | Default | Port | Status | Notes |
|---|---|---|---|---|
| No Telnet or FTP server | none | | hardware-validated (ports closed) | Launch lines removed from the stock start script at build time; a build gate refuses an image in which any script still starts one |
| NTP clock sync | off | outbound UDP 123 | hardware-validated | The camera has no clock chip and boots in the past. Set with the installer card or `openlsc_ntp.sh set ntp.example.org` on the camera (no default server: you choose it, for example your router) |
| DHCP host name | `openlsc-XXXX` | UDP 68 (client) | hardware-validated | `XXXX` = last 4 hex digits of the Wi-Fi MAC. Change with the installer card or `openlsc_hostname.sh set NAME` on the camera |
| Wi-Fi supervisor | on | | in the image, never triggered on hardware | Restarts the Wi-Fi client or DHCP when the camera loses its address |
| Encoder watchdog | on | | in the image, never triggered on hardware | The program exits and restarts if the encoder stalls for 30 s |
| Hardware watchdog | on (stock) | | stock | Unchanged |
| Kernel log filter | on | | hardware-validated | Drops noisy lines so logs stay small in RAM |
| Maintenance flag (microSD) | off | | hardware-validated (install) | A card marked `OPENLSC_MAINTENANCE` lets the card's hooks run as root (installer, recovery): treat the card as physical access |
| Signed network update (`openlsc-ota`) | on request only | outbound HTTP to the image server | host-tested; hardware not recorded here | Started from the camera itself (root shell or relay); the image's signature is checked before anything is written. Only in an image built with the owner's key (`--ota-pub`); without one it refuses every update |
| Camera relay client | off, no default address | outbound TLS to your relay | host-tested; hardware not recorded here | Starts only with an identity and an address in `/etc/config/openlsc/relay/` ([relay client](../firmware/relay/README.md)) |

Open ports after a normal boot: **554, 8091** (TCP) and 68 (UDP client). Nothing else (80 and 3702 stay closed), unless you
enable MQTT or the relay client (outbound only).

## What OpenLSC removes or disables

| Item | What happens |
|---|---|
| Tuya cloud application (`anyka_ipc`) | Removed from the APP partition. This is the program that talks to the Tuya cloud |
| Cloud connection, telemetry | None. The camera contacts no server unless you enable NTP or MQTT |
| Telnet (ports 23 and 24) and FTP (port 21) | Launch lines removed from the stock start script at build time; the build refuses an image in which anything still starts them |
| Remote logins | None: no SSH, Telnet or FTP server. A root shell is only on the UART console or from code on a maintenance card |
| Vendor over-the-air updates | Gone with the application |

The stock firmware's own behaviour is not described here beyond these facts, which come from the firmware files
themselves. Kept stock parts: the boot loader, the kernel and its drivers, the root file system, the Wi-Fi and
network scripts, the hardware watchdog and two local helper programs (`cmdserver`, `msgserver`).

## Tools on the PC

| Tool | What it does | Status |
|---|---|---|
| [The installer cards](../installer/README.md) (`installer/make-card.sh backup\|install\|restore`) | Cards for both cameras: backup, settings, flash with read-back, stock written back when the new image does not verify, restore by the boot loader | proven on one 3215672.3: backup, install (three installs), restore card twice; the setup Wi-Fi also on a stock 3215672.2. The solar path: not yet |
| `firmware/board/av130/build_firmware.sh`, `firmware/board/av100/compose.py` | Build the indoor and the solar image from the owner's own backup ([build guide](manual/build.md)) | used for the images that run on the cameras |
| `tools/release/sign_image.sh` | Sign an image for the network update | host-tested |
| `tools/flash_scripts/` | Flash and restore scripts for the manual UART route ([flash and restore](manual/flash-and-restore.md)) | used for real installs |
| `tools/hw_tests/openlsc_hwcheck.sh` | Read-only post-install check, run on the camera | hardware-validated |

**Planned, not built yet:** a static browser page that builds the image from your backup and a signed kit, and
official releases (published kits, signed with the project's kit key).
