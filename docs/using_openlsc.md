# Using OpenLSC

This page is for a camera that already runs OpenLSC: the ports that are open, how to watch the stream, how to change
settings, how to update, and the security notes. It describes the indoor camera (LSC 3215672); the solar camera
(LSC 3225730) differs in places, see [its documentation](av100/README.md). Not installed yet? Start with the
[README](../README.md) and the [compatible cameras](compatible-cameras.md) page.

## What OpenLSC offers

The complete list of features, ports, defaults and test status is on the [features](features.md) page. In short: RTSP
video and microphone (one client at a time), two-way audio over the RTSP backchannel, day/night and LED settings, a
read-only control port on 8091, optional MQTT with Home Assistant discovery, opt-in NTP, signed network updates, an
optional relay client, and no remote shell. For several viewers, put [go2rtc](https://github.com/AlexxIT/go2rtc) or
MediaMTX in front of the camera.

## Open ports

| Port | Service | When |
|---|---|---|
| 554/tcp (indoor), 8554/tcp (solar) | RTSP video, audio and the talk backchannel | always |
| 8091/tcp | metrics and control, read-only from the network | always |

Telnet (23, 24) and FTP (21) are closed. UDP 123 is used outgoing only, and only if you set an NTP server. MQTT and the
relay client connect out only, and only when configured. Never expose any of these ports to the Internet.

## Watching the stream

```bash
ffplay -rtsp_transport tcp rtsp://<camera-ip>:554/
```

Any path works. The camera serves **one RTSP client at a time** (port 8091 is separate and takes up to 4, see below):
to serve several viewers or to record and watch together, put [go2rtc](https://github.com/AlexxIT/go2rtc) or
[MediaMTX](https://github.com/bluenviron/mediamtx) in front of it. In VLC, if hardware decoding fails,
use `vlc --rtsp-tcp --avcodec-hw=none rtsp://<camera-ip>:554/`; a VLC window on a hidden Wayland
workspace pauses the stream ([why and what to do](troubleshooting.md#vlc-goes-black-or-stops-when-its-window-is-on-another-workspace)).

With the video password on, put it in the address: `rtsp://<user>:<password>@<camera-ip>:554/`, with special
characters URL-encoded ([401 errors](troubleshooting.md#401-unauthorized-or-a-password-prompt-on-the-stream)). The
password is a Digest login (works with VLC, ffmpeg, go2rtc and Frigate); it does not encrypt the video.

**Two-way audio:** the RTSP port also accepts the standard RTSP audio backchannel, so go2rtc, Frigate and Home
Assistant's WebRTC card can talk through the camera speaker. It is offered only when the video password is on. See
[two-way audio](two_way_audio.md).

## The control port (8091)

Port 8091 (`LIST`, `GET`: exposure, day/night, image, LEDs, state, system and stream metrics) is a plain text
protocol with no password. It accepts up to **4 clients at once**, one of them reserved for the camera itself (a LAN
peer can use 3 and is dropped after 2 minutes of silence), and is **read-only from the network**: anyone on your LAN can
read the state, nobody can change it. Changes (`SET`) are accepted from the camera itself (loopback) or, for a limited
time, after `openlsc_debug.sh on` in a root shell on the camera. A `SET` from the camera itself is saved; a `SET` from
the network in debug mode changes the running value only ([details](../specs/control-port.md)).

```bash
printf 'LIST\n' | nc -w 2 <camera-ip> 8091
printf 'GET night.state\n' | nc -w 2 <camera-ip> 8091
```

## Changing settings

There is no program on the PC for this. The camera's own web interface (HTTPS, with an admin password) is
**planned**, not built yet. Today there are three ways:

| Way | What it can change |
|---|---|
| [The installer card](../installer/README.md) | Indoor: on a camera that already runs OpenLSC the card only writes settings: Wi-Fi, host name, NTP servers, MQTT, the RTSP user and password, motion detection. Solar: the card's `openlsc/` files (`wifi.env`, `mqtt.env`, `ntp.conf`, `power.conf`, `relay/`) are imported at boot; a settings page on a running solar camera is not in the image yet |
| [MQTT](mqtt.md) | Status LED, IR LEDs, day/night mode, speaker volume, picture sliders, the talk switch, the beep |
| A root shell on the camera | Everything below. A root shell is only on the UART console, or from code on a card carrying `OPENLSC_MAINTENANCE` ([details](manual/no-remote-shell.md)) |

In a root shell on the indoor camera, the helpers in `/usr/sbin` document themselves in their headers:

| I want to... | Command on the camera |
|---|---|
| ask for a user and password on the stream (off by default) | `openlsc_rtsp_auth.sh set USER` (asks for the password twice; also `status`, `disable`) |
| change the camera's network name | `openlsc_hostname.sh set NAME` (also `show`, `status`, `reset`), applied at the next power cycle |
| give the camera the right time (no default server, no traffic unless you ask) | `openlsc_ntp.sh set ntp.example.org` (1 to 3 servers; also `status`, `off`) |
| connect to an MQTT broker | `openlsc_mqtt.sh set HOST PORT USER` with the password on standard input (also `status`, `test`, `disable`, `forget`, `option`) |
| let the network write on port 8091 for a while | `openlsc_debug.sh on [MINUTES]` (also `off`, `status`) |
| change the LEDs, the speaker, the picture or the encoder | `ak_rtsp ctl SET KEY VALUE`, for example `ak_rtsp ctl SET led.status auto`, `ak_rtsp ctl SET audio.out_volume 30`, `ak_rtsp ctl SET video.bitrate_cfg 900` ([keys](../specs/control-port.md#6-keys)) |

`led.status auto` makes the LED blink while the camera starts or has no Wi-Fi, blink slowly while someone watches the
video, and stay solid otherwise; the default `on` leaves the LED as it always was. `night.ir_led off` still switches the
image to night mode but never lights the infrared LEDs. The video keys (`video.bitrate_cfg`, `video.fps_cfg`,
`video.gop_cfg`) apply at the next start of `ak_rtsp` ([details](troubleshooting.md#video-settings-bitrate-frame-rate-key-frames)).

`openlsc_rtsp_auth.sh set USER` stores the password on the camera twice: as a hash for the Digest login, and in clear text
in a file only root can read (`/etc/config/openlsc/credentials`), which no service in the image reads today.

## Updates

- **Signed network update** (`openlsc-ota`): `ak_rtsp` starts it for a `SET ota.start URL SIZE SHA512` sent from the
  camera itself, so from a root shell or through the camera relay by a management server you run (that server is not
  part of this repository). The camera downloads the image into RAM, checks its signature against the update keys
  built into the running image, writes it with read-back verification and reboots
  ([details](manual/flash-and-restore.md#reflashing-from-the-running-camera-without-uart)). An image only has a key
  when it was built with your own public key (`--ota-pub FILE`, [build](manual/build.md#10-sign-the-image)); without
  one it refuses every network update and is updated from a card. Images are signed with
  `tools/release/sign_image.sh`.
- **Uploading an update through the camera's web interface** is **planned**.
- **Manually:** the indoor camera can be reflashed over UART
  ([flash and restore](manual/flash-and-restore.md)). The installer card does not reflash a camera that already runs
  OpenLSC: it only writes settings.

## Back to the stock firmware

- Indoor, from a card ([step by step](guide/indoor-camera.md#going-back-to-the-original-firmware)): `installer/make-card.sh restore` with the backup folder the installer or backup card made of
  this camera. The card carries the original firmware (APP) only. Power the camera on with it: the boot loader writes
  the APP back, before anything else starts. The settings (CONFIG) are not restored
  ([how it works](manual/flash-and-restore.md#card-recovery-by-the-boot-loader)). Worked twice on a 3215672.3; not
  tried on a 3215672.2.
- Indoor, over UART: `restore.sh` writes your stock APP back from the UART console
  ([restore](manual/flash-and-restore.md#5-restore)). It has never been rehearsed on a camera: no guarantee, see
  [risks](../README.md#risks).
- Solar: the restore script of the build you flashed, copied to the card as `openlsc/rescue.sh` with your stock APP2
  ([steps](manual/flash-and-restore.md#solar-camera-back-to-the-stock-app2)).

## Remote access

The image carries an optional relay client (`camera-relay`). It is off by default and has no default address: nothing
starts until the camera has a certificate, a key and the address of a relay you run yourself in
`/etc/config/openlsc/relay/` (the solar camera imports them from the card's `openlsc/relay/`). See
[the relay client](../firmware/relay/README.md). Do not use port forwarding instead.

## Security notes

- **Never expose ports 554, 8554 or 8091 to the Internet:** no port forwarding, UPnP or DMZ. Use a VPN into
  your LAN ([network hardening](#network-hardening)), or the relay client.
- The stream is open unless you set a password, and anyone on your network can occupy its single RTSP client
  slot (a second client gets `503 Service Unavailable` at once; several viewers: restream with go2rtc, see
  [troubleshooting](troubleshooting.md#only-one-viewer-works-at-a-time)): keep untrusted devices (guest
  Wi-Fi, IoT) off the camera's network.
- Port 8091 is read-only for the network. Its log stream (`LOG` lines: client addresses, auth failures) is sent
  only to the camera itself or while debug mode is on, and the Wi-Fi name and MAC address read as `hidden` for other
  machines (the IP address stays readable).
- A card with a file named `OPENLSC_MAINTENANCE` is root access to the indoor camera
  ([details](manual/no-remote-shell.md#3-maintenance-flag)). The installer card carries that file. Never publish your
  backup, images or keys.
- **Firmware updates from a card are not signed.** With the `OPENLSC_MAINTENANCE` flag on the card, the stock
  `tf_update.sh` flashes any `*.bin` it finds, with no signature or hash check; without the flag it never runs
  (checked by `tests/patch_service_test.sh`). Treat the flag as physical access. The network update is signed.
- **A backup holds secrets:** the CONFIG partition has your Wi-Fi password and the video password in clear text.
  Keep backups private (`chmod 700` on the folder, `600` on the files) and never upload them
  ([details](manual/backup-uart.md#never-publish-the-dump)).

## Network hardening

- **No port forwarding** from your router to the camera, for any port. Reach it remotely, if you must, through a VPN
  into your LAN.
- **DHCP reservation** so that the camera keeps its address for your recorder.
- **IoT VLAN or isolated Wi-Fi network** if your equipment supports it: let your recorder or viewer reach the RTSP port,
  your admin PC reach 8091, and nothing else.
- **Block outbound traffic** from the camera at the router. It needs only DHCP, and NTP (UDP 123 to your server), MQTT
  or the relay if you enabled them. It has no cloud code and should not talk to any cloud.

## Licences

OpenLSC is MIT ([LICENSE](../LICENSE), [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)). The image carries the
licence texts of the third-party code it contains. Your built images contain your camera's stock files, so they are
**not distributable**: never publish them, your backups or any key. See [legal](legal.md).
