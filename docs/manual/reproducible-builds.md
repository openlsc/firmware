# Reproducible builds

OpenLSC builds are **reproducible**: the same source code always produces exactly the same files, byte for byte, no
matter who builds them, on which computer, in which folder, at what time or in which time zone.

## Why it matters

- **You can check a release.** When OpenLSC publishes a kit or an official signature, anyone can build the same
  commit and compare. If the files match, the release was built from the published source and nothing was added.
- **Official signatures work for your image.** Your camera image is built on your own computer from your own
  backup. Because the build is reproducible, an image built from the same OpenLSC version and the same stock
  firmware is identical everywhere, so one official signature fits every such image.
- **Bugs are easier to find.** Two builds that differ point to a real change, not to noise.

## What is covered

| Output | Built by | Compared by `repro_check.sh` |
|---|---|---|
| `ak_rtsp`, `flash_tool` (indoor camera programs) | `make -C firmware/core` | always |
| `ak_rtsp-av100` (solar camera program) | `make -C firmware/core av100` | always |
| `openlsc-verify` (signature check on the camera) | `make -C firmware/verify` | always |
| `camera-relay` (optional relay client) | `firmware/relay/build_camera_relay.sh` | always |
| `hbfeed`, `osl`, `aic_ota` (solar helpers) | `firmware/aux/build.sh` | always |
| the indoor release kit `openlsc-kit-*.tar.xz` | `kit/make_kit.sh` | always |
| the indoor camera image `ak_rtsp_firmware_*.squashfs` | `firmware/board/av130/build_firmware.sh` | with `--indoor-stock` |
| the solar camera image `APP2.bin` | `firmware/board/av100/compose.py` | with `--solar-partitions` |

The two camera images also contain files from your camera's stock firmware, so they are only the same for the same
stock firmware: two owners of the same stock version get the same image.

## Check it yourself

You need a computer with the build tools set up as described in [build.md](build.md) (Linux, or the development
container on macOS and Windows). Then, from the top folder of the OpenLSC source:

1. Make sure the toolchain is downloaded (once):

       tools/build/bootstrap.sh

2. Run the check:

       tools/ci/repro_check.sh

   It makes two fresh copies of the current commit in temporary folders, builds everything in each, and compares.
   The second build deliberately runs in a folder with a different name, a few seconds later, with a different time
   zone (UTC+14), language setting and file permission default (`umask`). It takes a few minutes.

3. Read the result. Every line should say `identical`, and the last line:

       repro_check: reproducible (HEAD 1a2b3c4)

   If a line says `DIFFERS`, run it again with `--keep`. The two build folders are then left in place (the path is
   printed) and can be compared, for example with [diffoscope](https://diffoscope.org/). Please report it as a bug.

The check builds the **committed** state of your copy: changes you have not committed are left out (it says so).

### Including your camera images

To check the camera images too, point the script at your own stock firmware backup. These files never leave your
computer and are never added to the repository:

    tools/ci/repro_check.sh --indoor-stock /path/to/backup/mtdblock7.bin
    tools/ci/repro_check.sh --solar-partitions /path/to/backup/partitions

`mtdblock7.bin` is the APP partition from the indoor camera backup; `partitions` is the folder with the solar
camera's stock partition files (`SPL.bin` ... `AK_CONFIG.bin`), the same one `compose.py --partitions` takes.

## How it works (for developers)

Everything that would differ between two builds is fixed:

- **No clock.** Every timestamp comes from `SOURCE_DATE_EPOCH` if it is set, otherwise from the commit time of the
  checked-out commit (`git log -1 --format=%ct`). This covers the build time compiled into `ak_rtsp`, the file
  times inside the squashfs, the cpio archive and the kit, and the date in the indoor image's file name.
- **No counter.** The build number is the number of commits (`git rev-list --count HEAD`), not a counter that grows
  with every `make`. `OPENLSC_BUILD_NUMBER` and `OPENLSC_GIT_DESCRIBE` override it for a build from a copied tree.
- **No paths.** `-ffile-prefix-map` replaces the build folder in debug information; shipped binaries are stripped.
- **No user settings.** The scripts set their own `umask` and sort file lists with `LC_ALL=C`; archives are written
  with fixed owners (root), fixed times and sorted names.
- **Pinned tools.** Zig, Mbed TLS, SmolRTSP and the other inputs are pinned by version and SHA-256 in
  `tools/build/deps.lock`.

Release kits are built on x86_64. Building on another architecture (for example an ARM Mac in the development
container) gives the same **shipped** files: the kit, and the stripped programs that go into the camera images, were
byte-identical between an ARM64 and an x86_64 build of the same commit. Only the unstripped build outputs
(`firmware/core/ak_rtsp`, `ak_rtsp-av100`, `flash_tool` straight from `make`) differ between architectures, in the
debug information that stripping removes; on one architecture they are identical too.

CI runs `tools/ci/repro_check.sh` (without stock firmware) on every change to the firmware or the kit.
