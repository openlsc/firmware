# Compatible cameras

**Will OpenLSC run on my camera?** Read this page before you flash anything.

OpenLSC has run on real cameras of two models: the LSC Smart Indoor 1080p, article `3215672.3` (two units), and the LSC
solar/battery outdoor PTZ camera, article `3225730` (one unit). Everything else is untested. What OpenLSC does on the
indoor camera: [features](features.md); on the solar camera: [its pages](av100/README.md).

## Is my camera compatible?

1. Find the **article number** and the **SI code**: look at the back of the camera body, under the LSC logo, for two
   codes such as `3215672.3  SI D26228`. Photos: [hacking guide](hacking.md#photos-of-the-board); the photo
   [images/8.jpg](../images/8.jpg) shows a `3215672.2` label.
2. Look for the article number in the table below.
3. Two checks look at the firmware itself:
   - the **installer card** writes only over a stock firmware it knows by its hash; on any other firmware it writes
     nothing and offers a flash backup instead ([installer card](../installer/README.md));
   - the **indoor image build** (`build_firmware.sh --backup-dir`) compares your backup with
     [`kit/models/`](../kit/models/) (one file per camera model). The verdict is decided by the **sha256 of your stock
     APP partition**: a match with a validated line continues; anything else is "untested" and needs
     `--i-understand-untested`. The kernel line is compared and only warns. A different flash layout is always refused.

   These are safety nets, not a guarantee.

If you are not sure, do not flash. Make the backup (it changes nothing on the camera) and report what you found
([Report your camera](#report-your-camera)).

## Cameras

Legend: validated = an OpenLSC image was flashed and ran on real units. Untested = may work, may brick. Not supported =
not expected to work.

| Status | Camera | Article no. and SI code | Notes |
|---|---|---|---|
| validated | LSC Smart Indoor 1080p (sold at Action) | `3215672.3`, SI `D26228` | 2 units tested, see below |
| untested | LSC Smart Indoor 1080p (sold at Action) | `3215672.2`, SI `B26101` / `C26101` | The upstream project ran its `ak_rtsp` on a unit of this model. The installer card knows its stock APP and its access point ran on one; an OpenLSC image was never run on it |
| untested | LSC Smart Connect Outdoor 2K (sold at Action) | `3225728`, SI `F26320` | AK3918AV130 like the indoor camera, with a SmartSens SC3332 (2304x1296). Its owner ran a port of an earlier version on one unit ([#2](https://github.com/openlsc/firmware/issues/2)); this version was never run on it. 10 and 15 fps only |
| runs on one unit | LSC Solar/battery outdoor PTZ | `3225730` | Anyka AK3918AV100 with an AIC8800MC supervisor; see [solar camera](av100/README.md) |
| not supported | Other Anyka or Tuya cameras | any | `ak_rtsp` supports only the two boards above. Older rectangular boards (AK3918EV200, GK7102) use other register maps and layouts. The image build refuses a different flash layout |

**The validated indoor model**

| Item | Value |
|---|---|
| SoC and sensor | Anyka AK3918AV130, GalaxyCore GC20C3 (2 MP) |
| Board | `IPC280KG2-GNA-MAIN-V1.0` (circular PCB) |
| Flash | 8 MiB SPI NOR, 8 partitions ([flash map](how-it-works.md#flash-map)); only the APP partition (`mtd7`, 5 242 880 bytes) is rewritten |
| Stock firmware fingerprint | Linux `4.4.302-cip94 #1 Fri Nov 14 19:06:55 CST 2025`, APP squashfs xz with 128 KiB blocks, BusyBox 1.30.1. The sha256 of the stock APP is in `kit/models/lsc-indoor-1080p-ak3918.txt` |
| Tested | 2 units, on a recent image: RTSP, talk, day/night, NTP and more ([testing status](testing-status.md)) |

## What identifies a model

OpenLSC is built for one hardware design, so "same model" means all of these match:

| What | How to read it |
|---|---|
| Article number and SI code | The label on the back of the camera body |
| SoC | `cat /proc/cpuinfo` on the camera, or the markings on the chip |
| Flash layout | `cat /proc/mtd` must show the same 8 partitions and sizes as the [flash map](how-it-works.md#flash-map) |
| Kernel | `uname -a` (only a warning if different) |
| Stock APP content | The sha256 of the stock APP partition of your backup, compared with the model files of `kit/models/` |

## Model ids

Every camera model has a short, stable **model id**, the name of its file in
[`kit/models/`](../kit/models/) (`<model-id>.txt`). Today there are two:
**`lsc-indoor-1080p-ak3918`** (LSC Smart Indoor 1080p, article `3215672.3`) and **`lsc-outdoor-2k-ak3918`** (LSC Smart
Connect Outdoor 2K, article `3225728`, untested), both Anyka AK3918AV130. The rule: lowercase
`a-z`, `0-9` and `-`, 3 to 40 characters, of the shape `<brand>-<form>-<resolution>-<soc>`. The id never changes once a
release carries it: it is part of the kit file name (`openlsc-kit-<model-id>-X.Y.Z.tar.xz`) and of the kit itself
(`model=<model-id>` in its `MANIFEST.txt`). The same hardware sold under another article number keeps its id; a different
board, SoC, flash layout or stock firmware family gets a new one.

What the model file holds: the display name, the article numbers, the SoC, the flash size, the partition layout the build
requires, the image sensor, and the stock firmware fingerprints (kernel string, sha256 and md5 of the stock APP, squashfs
format, BusyBox, stock firmware version) each with a status: `validated`, `reported` or `untested`.

These files are the only list of known cameras. `build_firmware.sh` reads them to give its verdict on your backup;
`installer/make-card.sh` to accept a backup, and to ask for `--i-understand-untested` unless its record is validated;
the installer card writes only over the stock firmware of the model its backup came from; and
`kit/verify_kit.sh --expect-model ID` refuses a kit made for another model. The solar camera has no model file yet: `compose.py` checks the owner's partitions
against the SHA-256s of the one verified stock firmware.

## Adding a new model

Several LSC cameras are planned; a new model needs real hardware, not only a new line:

1. **Hardware.** Back up the stock camera (see the [backup guide](manual/backup-uart.md)), read the article number and SI
   code on the label, `cat /proc/cpuinfo`, `cat /proc/mtd`, `uname -r` and `uname -v`, and the sha256 and md5 of the
   stock APP partition. The stock APP's `modules/sensor_<name>.ko` names the image sensor.
2. **Sensor.** One `ak_rtsp` serves every camera of a board: it reads at start which sensor module the stock boot loaded.
   A sensor it does not know yet is one entry in `g_sensors` (`firmware/core/sensor.c`) and its module in
   `SENSOR_MODULES` (`sensor.h`): resolution, H.264 level, the frame timings `{fps, VTS, third word}` by day and at
   night as the stock firmware sends them (an `isp_hook` capture), the night trigger just under the day exposure
   ceiling, and whether the sensor is mounted upside down. Defaults stay the stock ones (bitrate, quantiser).
   `tests/sensor_test.sh` checks the entry; `build_firmware.sh` refuses a stock APP whose sensor `ak_rtsp` does not
   know. If the IR or LED wiring or the register maps differ, `ak_rtsp` needs code changes too; a different SoC is a
   new board.
3. **Registry entry.** Add `kit/models/<model-id>.txt` (copy the existing file and read its comment): the header,
   and a record with the fingerprints, status `untested` at first. Nothing else lists models: the image build, the
   installer and the cards read this file.
4. **Validation.** Build an image from a kit of that model, flash a real unit, run `openlsc_hwcheck.sh` on it and the
   checks of the [testing status](testing-status.md). Only then change the record to `validated`.
5. **Release.** `kit/make_kit.sh --model ID` builds the kit of one model ([kit/README.md](../kit/README.md)). Official
   releases (signed kits) are planned; there is no release process yet.

## Report your camera

Whether it works or not, a report helps, especially for a camera that is not in the table. Open an issue with:

- the article number and the code printed on the label (for example `3215672.3`, `SI D26228`);
- the SoC, from the camera: `cat /proc/cpuinfo` (on the UART console or the maintenance shell);
- the partition table: `cat /proc/mtd`, and the kernel line: `uname -a`;
- the hardware verdict printed by `build_firmware.sh`, or what the installer card's page said about the firmware
  (`INFO.txt` in its `backup/` folder holds the facts it gathered);
- on a camera that already runs OpenLSC, the output of the read-only check script, which changes nothing:
  `sh /mnt/openlsc_hwcheck.sh` from the UART console or the maintenance shell, with `tools/hw_tests/openlsc_hwcheck.sh` copied
  to the card;
- what you did and what you saw (redacted).

**Never attach your backup, dumps, images or keys**, and remove Wi-Fi names, passwords, MAC addresses and IP addresses
from anything you post. **Always take a full backup first** and keep it on two media
([backup](manual/backup-uart.md)).
