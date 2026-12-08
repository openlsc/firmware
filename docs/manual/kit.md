# The OpenLSC release kit

*Who needs this page: people who build or check a kit for the indoor camera.*

No kit is published yet: signed official releases are **planned**. A kit is built from source with
`kit/make_kit.sh` ([kit/README.md](../../kit/README.md)) and turned into an image with
`tools/image/assemble_from_kit.sh` (below). This page explains what is inside and how the verification works.

The kit lets you build an OpenLSC firmware image without installing a compiler,
Zig, CMake or gdb. You only need `squashfs-tools` and your own dump of the
camera's APP partition (the flash partition that holds the camera's application, the only one OpenLSC rewrites; the
flash is split into numbered MTD partitions, see the [flash map](../how-it-works.md#flash-map)).

## What it is, and what it is not

The kit (`openlsc-kit-<model>-<version>.tar.xz`) holds **only OpenLSC's own files**:

| Path | Content |
|---|---|
| `bin/ak_rtsp`, `bin/openlsc-verify`, `bin/camera-relay`, `bin/flash_tool` | static ARM EABI5 soft-float binaries, stripped |
| `overlay/` | files copied into the image: `ak_rtsp_wrapper.sh`, `openlsc_hostname.sh`, `openlsc_rtsp_auth.sh`, `openlsc_debug.sh`, `openlsc_net.sh`, `openlsc_ntp.sh`, `openlsc_mqtt.sh`, `openlsc_relay.sh`, `openlsc_wifi_apply.sh`, `openlsc-ota`, the release public key, `_ht_process.ini` |
| `patches/` | `patch_service_sh.sh` removes the stock Telnet/FTP launches from `sbin/service.sh`; `patch_ethernet_hostname.sh` makes DHCP announce the camera's name |
| `scripts/flash/`, `scripts/hwcheck/` | flash, restore and hardware check scripts |
| `licenses/` | OpenLSC (MIT), `THIRD_PARTY_NOTICES.md`, Mbed TLS, musl, Zig (compiler-rt), SmolRTSP and its four header-only dependencies |
| `supported_hardware.txt` | which cameras and firmware OpenLSC is validated for (see below) |
| `SOURCES.txt` | source offer: commit, pinned upstream URLs and sha256 |
| `MANIFEST.txt`, `SHA256SUMS` | the checks described below |

It contains **no firmware image, no dump and no vendor file** (Anyka/Tuya
binaries, kernel modules, stock scripts). Your camera's APP partition is
proprietary and cannot be redistributed: you dump it from your own camera, and
the image is assembled on your machine. `flash_tool` is OpenLSC's own MIT-licensed
program (`firmware/core/flash_tool.c`), covered by the repository's `LICENSE`.

Nothing in the kit is executed on your PC: the binaries are for the camera's
ARM CPU, and the scripts are only copied into the image or used on the camera.

## Verify before use

```sh
kit/verify_kit.sh openlsc-kit-<model>-<version>.tar.xz
```

Put `SHA256SUMS` (and `SHA256SUMS.sig`, for a signed kit) in the same folder as the kit. The
script checks, in this order:

1. the kit's sha256 against `SHA256SUMS`;
2. the signature `SHA256SUMS.sig` (`ssh-keygen -Y verify`, identity and namespace
   `openlsc-release`) against the keys of `--allowed-signers FILE` (there is no default file and no project kit key
   yet; without it a signed kit is refused and an unsigned one needs `--allow-unsigned`);
3. the archive layout, checked **before** anything is extracted: regular files and
   directories only (any symlink is refused); no hard link, device, fifo,
   absolute or `..` path, duplicate, odd character in a name, setuid mode or oversized
   content; then every file in `MANIFEST.txt` and the kit's inner `SHA256SUMS`:
   content, mode, nothing missing, nothing extra;
4. `kit_format` is one this version understands, the MANIFEST records
   `time64_gate=pass` and `kit_grade=release`, the MANIFEST names a camera model (`model=`,
   the same as the archive directory `openlsc-kit-<model>-<version>` and as the header of
   `supported_hardware.txt`; `--expect-model ID` also checks it is YOUR model), and
   `supported_hardware.txt` is the one the MANIFEST hashes.

Nothing from the kit is executed. The tarball is copied to a private temporary
directory first, so the file that was hashed is the file that is extracted.

Outcomes:

| Result | Exit |
|---|---|
| everything fine, signature valid | 0 |
| any mismatch, invalid signature, unsupported `kit_format` | 1 |
| fine but **unsigned** (a clear warning is printed) | 3, or 0 with `--allow-unsigned` |

An unsigned kit is only protected against download corruption, not against a
malicious replacement on the same server. Compare the kit's sha256 with the one
in the release notes of the firmware release (another channel):
`--expect-sha256 <first 12 hex digits>` (at least 8). The signature is only worth what the
copy of the repository and public key you hold is worth.

## Supported hardware

OpenLSC is validated for **one** hardware and firmware combination. The machine-readable
list is `supported_hardware.txt` (shipped in the kit, hash recorded in `MANIFEST.txt`;
source: the model file `kit/models/<model>.txt`, one per camera model; see
[compatible cameras](../compatible-cameras.md#model-ids)).

| Status | Device | Fingerprint |
|---|---|---|
| **validated** | LSC Smart Indoor 1080p **3215672.3** (board SI D26228), SoC AK3918AV130 | kernel `4.4.302-cip94 #1 Fri Nov 14 19:06:55 CST 2025`; 8 MTD partitions, mtd7 = APP (`00500000`); stock APP squashfs **xz**, block 128 KiB, no BCJ filter; stock APP sha256 `14a2e43f9169575ff181d4027b78da652fb343714b4045b8b1f129b8a0d85294`; BusyBox 1.30.1 |
| untested | LSC Smart Indoor 1080p **3215672.2** (boards SI B26101 / C26101) | upstream ak_rtsp ran there; OpenLSC never did |
| untested | any other camera, kernel build or stock APP (including a gzip-compressed stock APP) | unknown |

What the words mean:

- **validated**: an OpenLSC image built for this exact fingerprint was flashed and run on a
  real camera by the maintainer (boot, RTSP, low CPU, Telnet off); two units so far.
- **untested**: it may work or brick the camera. OpenLSC promises nothing. The image build
  refuses it unless you add `--i-understand-untested`.
- A different MTD layout is refused outright.

The stock APP sha256 is that of one camera's dump. It is expected to be identical on
other units with the same firmware, which has not been confirmed yet. The image is
built with the same squashfs compression as your stock APP (xz or gzip).

## About the time64 check

The camera's kernel acknowledges musl's 64-bit time syscalls without executing
them, which would break every clock read ([the clock bug](../how-it-works.md#the-clock-bug-time64)).
The maintainer's build refuses to produce a kit unless `ak_rtsp` and
`camera-relay` pass `tools/build/check_time32.sh --require-263`; the verdict is
written in `MANIFEST.txt`. You do not need `gdb` to use the kit.

## Build an image from a kit

```bash
tools/image/assemble_from_kit.sh --backup-dir ~/openlsc-backup --kit openlsc-kit-<model>-<version>.tar.xz --out ~/openlsc-work/out
```

It unpacks your stock APP (`mtdblock7.bin`) as a normal user, then runs `build_firmware.sh --kit`, which verifies the
kit again, compares your backup with the model file, and builds the image with the same squashfs compression as your
stock APP. Options such as `--allow-unsigned`, `--allow-test-kit` and `--i-understand-untested` are passed on; see the
script header. Only `squashfs-tools` and the tools of the kit verifier (`tar`, `xz`, `ssh-keygen`) are needed.

## Build the kit yourself

`kit/make_kit.sh` needs the full toolchain (see
[build guide](build.md)). Two builds of the same commit with the same
`SOURCE_DATE_EPOCH` and the same binaries give a byte-identical tarball. The
binaries themselves embed a build number and timestamp, so recompiling gives
different `ak_rtsp` bytes. Maintainer procedure:
[kit/README.md](../../kit/README.md).

## Status

The kit format and tooling are tested on the build host, and kits were used on two cameras.
The kit tools run on Linux (Arch, Debian 12, Ubuntu 24.04) or in the development container. This is about the kit
tools only: the install cards are built on a Mac, Linux or Windows ([the guide](../guide/indoor-camera.md)).
