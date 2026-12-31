# OpenLSC

Open, local-only firmware for LSC Smart Connect cameras (sold at Action), built on Anyka SoCs.
No cloud, no account, no vendor app: the camera streams, records and is configured on your own network.

> **Status: pre-release.** OpenLSC is being assembled from a working private firmware: there is no release, no
> published card image and no browser builder yet. The indoor camera can be installed with cards you build on your own
> computer ([Install on your camera](#install-on-your-camera)); that flow is proven on one 3215672.3 (backup, install and
> restore cards) and has never run on a 3215672.2. When the
> new firmware does not start at all (a "bricked" camera), the restore card lets the camera's own boot loader write the
> original firmware back from your backup, with no cables ([how](docs/guide/indoor-camera.md#the-camera-is-bricked));
> UART is the fallback. The solar camera is for people who can recover a
> camera over UART or with an SPI programmer.

## Cameras

| Camera | Article | SoC | Status |
|---|---|---|---|
| LSC Smart Indoor 1080p | 3215672.3 | Anyka AK3918AV130 | firmware runs on two units |
| LSC Smart Indoor 1080p | 3215672.2 | Anyka AK3918AV130 | same hardware family, first install pending |
| LSC Smart Connect Outdoor 2K | 3225728 | Anyka AK3918AV130 | supported in the code, not tested with OpenLSC yet |
| LSC Solar/battery outdoor PTZ | 3225730 | Anyka AK3918AV100 + AIC8800MC | firmware runs on one unit |

Other LSC/Anyka models can be added: see [CONTRIBUTING](CONTRIBUTING.md).

## Install on your camera

**LSC Smart Indoor 1080p (3215672.3, 3215672.2):** follow [the step-by-step guide](docs/guide/indoor-camera.md), written
for a Mac, with Linux and Windows (WSL2) notes. Three commands build three microSD cards: one backs up the camera,
one installs OpenLSC, one puts the original firmware back. You need no screwdriver and no cables.

## What it does

- **Video and sound:** RTSP H.264 with audio (indoor 1080p on port 554, solar 1440p on 8554), two-way audio through the
  standard RTSP backchannel.
- **Detection:** motion detection on the camera with a lead-in buffer; person detection on the camera's NPU
  (solar camera; the indoor camera has an NPU too, which OpenLSC does not use yet).
- **Home automation:** optional MQTT with Home Assistant discovery.
- **Battery camera:** deep sleep, PIR and timer wakes, light-sensor day/night with a night light, event clips on the
  SD card, pan/tilt.
- **Signed updates:** the network update (`openlsc-ota`) checks an ed25519 signature against your own key before it
  writes anything, and is off in an image built without one. Card installs check the written image by reading it back,
  not by a signature.
- **No remote shell:** no SSH, Telnet or FTP. The SD card is the rescue route.
- **Optional remote access** through a camera relay you run yourself (off unless configured).

## What exists today and what is planned

Vendor files are never distributed. Every image is built from the owner's own backup.

What exists today: `installer/make-card.sh` builds three cards on your own computer: a backup card, an install card
and a restore card ([the guide](docs/guide/indoor-camera.md), [installer/README.md](installer/README.md)). The images
can also be built by hand from source ([docs/manual/build.md](docs/manual/build.md)).

Planned, not built yet:

- a **browser page** (static, works offline, uploads nothing) that builds the image from your backup and a signed
  OpenLSC kit;
- the camera's own **web interface** (HTTPS) for settings;
- **official releases**: published kits, signed with the project's kit key.

## Repository

| Path | What |
|---|---|
| `firmware/core/` | `ak_rtsp`, the camera program (both boards, `BOARD=av130\|av100`) |
| `firmware/board/` | per-board image recipes, overlays and boot scripts |
| `firmware/verify/` | image signing and verification (`openlsc-sign`, `openlsc-verify`, Monocypher) |
| `firmware/relay/` | optional camera relay client (TLS 1.3, client certificate) |
| `firmware/aux/` | small camera-side helpers (AIC link tools, NPU helper, fsck build) |
| `installer/` | the SD-card installer (access point + setup page) |
| `kit/` | the release kit: OpenLSC files only, combined with your own backup |
| `keys/` | the kit signing keys (`allowed_signers`) and the maintainer's image key ([keys/README.md](keys/README.md)) |
| `docs/`, `specs/` | documentation and specifications |
| `tests/`, `tools/` | host tests, build toolchain, CI |

Building: `tools/build/bootstrap.sh` (pinned Zig toolchain), then `make -C firmware/core` or
`make -C firmware/core av100` (solar); see [docs/manual/build.md](docs/manual/build.md). A container definition for
macOS and other hosts is in `tools/ci/dev.Containerfile`.

Kits are signed with the project's kit key. `kit/verify_kit.sh` checks a kit against `keys/allowed_signers` of your
copy of this repository. The kit key's fingerprint is `SHA256:GjcMBWlkc/JN80YrfLp81AfkNdBm2U4xROULI5xWHS0` (standby
key: `SHA256:6r/HShvtigAlly6/0RvI4iHTa7v12wyKnY6X2/es4vs`). The same fingerprints are published outside this
repository at <https://stepanek.eu/openlsc/>; [keys/README.md](keys/README.md) shows how to print the ones of your
copy, to compare.

## Risks

Flashing replacement firmware can brick a camera, and restoring a backup is not guaranteed. The authors accept no
liability, to the extent the law allows, for damaged hardware, data loss or voided warranties. Always keep a verified
full backup and never publish it: it contains your Wi-Fi password and device keys.

## Credits and licence

OpenLSC continues [Akam](https://github.com/Foohx/akam-fw) by Robin Guinant (Foohx) and contributors, whose history is
kept in this repository up to the Akam 0.1.0 release. See [NOTICE.md](NOTICE.md) and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Licence: [MIT](LICENSE).
