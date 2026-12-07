# Hacking guide: build, test and hack your camera

For developers and tinkerers. The project front page is the [README](../README.md).

## Repository layout

```text
.
├── docs/                         # documentation (index: docs/README.md)
├── images/                       # photos of the camera and its board
├── firmware/
│   ├── core/                     # the camera program (ak_rtsp), flash_tool, Makefile
│   ├── common/                   # code shared by the camera binaries (time32 shim)
│   ├── verify/                   # openlsc-verify / openlsc-sign (signed images), Monocypher
│   ├── relay/                    # camera relay client (Mbed TLS)
│   ├── aux/                      # solar camera helpers (hbfeed, osl, NPU helper, fsck build)
│   ├── smolrtsp/                 # SmolRTSP checkout fetched by bootstrap.sh (not tracked)
│   └── board/
│       ├── av130/                # indoor image: build_firmware.sh, camera-side scripts, build-time patches
│       └── av100/                # solar image: compose.py, boot script, card scripts, rescue scripts
├── installer/                    # the SD-card installer (setupd, camera scripts, card builder)
├── keys/                         # release public key
├── kit/                          # kit build and verification, file list, camera model registry
├── specs/                        # as-built specification of the code
├── tests/                        # host tests (shell and C, fake cameras, synthetic fixtures)
└── tools/
    ├── build/                    # bootstrap.sh (pinned toolchain), check_host.sh, env.sh, deps.lock
    ├── ci/                       # local_check.sh, distro_check.sh, dev.Containerfile
    ├── flash_scripts/            # flash, restore, start_rtsp.sh
    ├── hw_tests/                 # openlsc_hwcheck.sh, stock capture tools
    ├── image/                    # assemble the image from the kit
    ├── release/                  # image signing
    └── sd/                       # microSD preparation (Linux)
```

| Component | What it does | Where |
|---|---|---|
| `ak_rtsp` | RTSP/RTP H.264 and audio server, control port 8091, MQTT | `firmware/core/` |
| Camera scripts | Hostname, password, debug, NTP, MQTT, Wi-Fi supervisor, relay, network update | `firmware/board/av130/` |
| Image builder, indoor | Patches **your own** APP dump, repacks, pads to 5 242 880 bytes | `firmware/board/av130/build_firmware.sh`, `tools/image/` |
| Image builder, solar | Swaps the initrd of **your own** stock APP2 | `firmware/board/av100/compose.py` |
| Image signing | ed25519 signature trailer, checked on the camera | `firmware/verify/`, `tools/release/sign_image.sh` |
| Installer card | Backup, settings, flash, for both cameras | `installer/` ([README](../installer/README.md)) |
| Release kit | Prebuilt OpenLSC binaries and scripts for the indoor image | `kit/` ([kit](manual/kit.md)) |

## Build from source

Everything runs on a PC and never touches the camera. Arch Linux is the reference host; Debian 12 and Ubuntu 24.04 are
checked in containers.

```bash
bash tools/build/check_host.sh      # checks your PC, prints the exact install command if something is missing
bash tools/build/bootstrap.sh       # once: pinned Zig, SmolRTSP, BusyBox
. tools/build/env.sh
make -C firmware/core ak_rtsp flash_tool
```

The result is a static ARM binary (`arm-linux-musleabi`, `-mcpu=arm926ej_s`); `make -C firmware/core av100` builds the
solar camera's. To build a flashable image from your own backup, sign it, and build the installer card:
[build guide](manual/build.md).

## Run a development build in RAM

You can test a new `ak_rtsp` without flashing anything. A power cycle brings back what was flashed.

1. Get a root shell on the UART console or the maintenance telnet, with a microSD card in the camera (mounted on
   `/mnt`).
2. Build, then copy `firmware/core/ak_rtsp` and `tools/flash_scripts/start_rtsp.sh` to the card (on the PC, or pushed
   with `nc` as in the [flash guide](manual/flash-and-restore.md#reflashing-over-the-maintenance-telnet-validated-on-hardware)).
   `start_rtsp.sh` starts the binary from `/mnt/ak_rtsp`, and writes its log and a live `dmesg` copy there too.
3. On the camera run `sh /mnt/start_rtsp.sh`. It stops the stock watchdog, the running `ak_rtsp` (or `anyka_ipc` on a
   stock camera), reloads the encoder modules and starts the new binary.
4. Watch the stream with `ffplay -rtsp_transport tcp rtsp://<camera-ip>:554/`, and the log on the UART or the card.

Because the stock watchdog is stopped, the hardware watchdog may reboot the camera after a while: that is expected.

## Tests

```bash
tools/ci/local_check.sh             # shellcheck, every tests/*_test.sh, file hygiene
bash tests/readme_links_test.sh     # documentation links only
bash tests/swdog_test.sh            # one test alone
```

Do not run two `local_check.sh` at once: some tests use fixed local ports. Without the bootstrap, tests that need the
pinned BusyBox or compiler print `skip:`. What each test covers: [testing status](testing-status.md).

## Hardware access

### Photos of the board

| Front (on stand) | Back (on stand) | Back (capsule removed) |
|:---:|:---:|:---:|
| ![Assembled front](../images/6.jpg) | ![Assembled back](../images/7.jpg) | ![Capsule back](../images/8.jpg) |
| Fully assembled camera. | Speaker grille, USB-C port, reset button, labels. | The labels with the article number and SI code. |

| PCB back | PCB front |
|:---:|:---:|
| ![PCB back](../images/2.jpg) | ![PCB front](../images/3.jpg) |
| SoC (centre), microSD slot, USB-C port, reset switch, UART pads. | Lens, IR-cut connector, status LED, SPI flash. |

![Flash chip](../images/4.jpg)

The 8 MiB SPI flash (`XM25QH64D`). An external SPI programmer (for example a CH341A) can read or rewrite it when
everything else fails.

### Opening the camera

The housing clips together. Do not pry the bezel from outside.

1. Detach the camera body from its mounting base.
2. Drill a 6 mm hole in the bottom of the white outer shell, through the plastic only (it stays hidden once
   remounted).
3. Push a long thin screwdriver through the hole against the back of the front faceplate until the clips release.
4. Unclip the faceplate board, then the speaker connector behind the main board. The main board can then be unscrewed.

| Drill hole | Push faceplate |
|:---:|:---:|
| ![Hole](../images/9.jpg) | ![Screwdriver](../images/10.jpg) |

### UART access

Four unpopulated pads next to the SoC: **TX**, **RX**, **GND** and 3V3 (not needed).

![UART pads](../images/5.jpg)
![UART pads with Kapton tape](../images/11.jpg)

| Parameter | Value |
|---|---|
| Speed | 115200 baud, 8 data bits, no parity, 1 stop bit, no flow control |
| Voltage | **3.3 V only. Never connect a 5 V adapter** |

Use any 3.3 V USB-UART adapter and any terminal (`picocom -b 115200 /dev/ttyUSB0`, PuTTY, minicom). Cross the wires:
adapter RX to camera TX, adapter TX to camera RX, and join the grounds. Use thin enamel or silicone wire and Kapton tape
to avoid tearing the pads.

U-Boot only waits about one second for a key at power-up. Holding Ctrl+C down in the terminal while you power the
camera on (the key repeat floods it) usually catches it. The upstream project built an
ESP32 bridge that floods Ctrl+C when it sees the `U-Boot` banner, and a Windows serial console. Both were removed from
this repository: get them from
[the upstream repository](https://github.com/FluxAlchemist/LSC_AK3918AV130_cam_custom_firmware).

### A root shell from U-Boot (no password needed)

At the U-Boot prompt (`AK3918AV130 #` on older boot loaders, `=>` on U-Boot 2019.10 seen on a 3215672.3):

```sh
setenv bootargs console=ttySAK0,115200n8 root=/dev/mtdblock5 rootfstype=squashfs init=/bin/sh ${mtdparts} ${mem} ${memsize}
run read_kernel
run read_dtb
bootm 0x80008000 - 0x81300000
```

Then, at the `#` prompt:

```sh
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t jffs2 /dev/mtdblock6 /etc/config
```

UART is optional for OpenLSC. For a bad APP flash on the indoor camera, try the
[boot loader's card recovery](manual/flash-and-restore.md#card-recovery-by-the-boot-loader) first (no cables). UART is
the fallback: it works with no network, and OpenLSC never writes the boot loader, kernel or root file system, so it
worked after a half-written APP ([U-Boot repair](manual/flash-and-restore.md#recovery-when-the-app-is-bad-no-network-no-shell)).

## Stock capture and reverse engineering

To learn how the stock application drives the speaker, the ISP or the day/night switch, `tools/hw_tests/stock_capture.sh`
runs the stock program with a recording hook on a camera that is still stock, writing nothing to flash:
[stock capture guide](manual/stock-capture.md). **A capture is vendor data: never publish or commit it**
(`isp_blocks.bin`, `stock_audio.raw` and similar files). Share only your own conclusions in words.

## Manual procedures

The installer card does the backup and the flash by itself. These pages are the manual routes, for the indoor camera: use
them to understand a step, to audit it, or when the card cannot be used. Do them in this order.

1. Back up the camera: [by UART](manual/backup-uart.md) or [by microSD root shell, no UART](manual/backup-sd.md).
2. [Build the image from your dump](manual/build.md).
3. [Flash and restore](manual/flash-and-restore.md).

Other references: [No remote shell, maintenance flag](manual/no-remote-shell.md), [the release kit](manual/kit.md).

## Contributing

See [CONTRIBUTING](../CONTRIBUTING.md): licence, sign-off, what must never be committed.
