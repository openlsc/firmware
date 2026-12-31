# Build the Image From Your Own Dump (from source)

OpenLSC has no published release yet, so building from source is the way to get an image today. A static browser page
that builds the image from your backup and a signed kit is **planned**, not built yet.

> **Indoor camera owners:** you do not need this page. [The guide](../guide/indoor-camera.md) builds the image and the
> card with one command (`installer/make-card.sh`). This page is the manual route behind it.

All build steps run on the PC (Arch Linux x86-64 is the reference host) and never touch the camera.
Nothing here ships a vendor image: the indoor APP tree comes from **your own** `mtdblock7.bin`
([backup guide](backup-uart.md)), and the solar image from your own partitions (section 9).

Sections 1 to 8 build the indoor image (LSC 3215672, board av130). Section 9 builds the solar image (LSC 3225730, board
av100), section 10 signs an image, and section 11 builds the installer card.

Status: `tests/build_firmware_test.sh` builds an image from a **synthetic fixture** with stub binaries. Images
built from a real dump (from the kit and from source) were flashed and validated on two cameras
(see the [testing status](../testing-status.md)).

---

## 1. Host tools

```bash
bash tools/build/check_host.sh            # checks the host and prints the exact install command
bash tools/build/check_host.sh --json     # same, machine readable
```

Supported hosts: Arch Linux and Debian/Ubuntu (x86_64; aarch64 Linux builds but is untested). The
script never calls `sudo`; it prints one of

```bash
sudo pacman -S --needed <packages>        # Arch
sudo apt-get install -y <packages>        # Debian 12 / Ubuntu 24.04
```

`--profile kit|build|all` limits the check (kit: prebuilt-kit path; build: from sources; all, the
default, adds `shellcheck`). `gdb` is a hard requirement of the time64 gate
(`tools/build/check_time32.sh`) and must be able to disassemble ARM: `gdb` on Arch,
`gdb-multiarch` on Debian/Ubuntu (their plain `gdb` is native-only). `cmake`, `python3` and `telnet`
are optional. Debian does not put `/usr/sbin` in a user's `PATH`; the SD-card tools are looked up
there too, since the scripts run them through `sudo`. Native macOS builds are not supported: on a Mac, use the
container (`installer/make-card.sh`, or the development container below).

Tested in clean Docker containers (`debian:12`, `ubuntu:24.04`, mawk as `awk`,
shellcheck 0.9.x): the packages `check_host.sh` asks for, then `bootstrap.sh`, `make` in
`firmware/core`, `tools/build/check_time32.sh --require-263` on `ak_rtsp`, and
`tools/ci/local_check.sh` (ends with `LOCAL CHECK: OK`).
Maintainers can repeat it with `tools/ci/distro_check.sh` (docker or podman, no sudo, read-only
source mount, `--rm`). Host scripts use POSIX awk only, so mawk and busybox awk work.

### Development container

`tools/ci/dev.Containerfile` is an Ubuntu 24.04 image with every host tool the build and the tests need. Build it
once, then run the steps below inside it with the checkout mounted at `/src` (podman shown; `docker` takes the same
arguments):

```bash
podman build -t openlsc-dev -f tools/ci/dev.Containerfile tools/ci
podman run --rm -v "$PWD:/src:Z" -w /src openlsc-dev bash -lc \
    'tools/build/bootstrap.sh && . tools/build/env.sh && make -C firmware/core -j4'
podman run --rm -v "$PWD:/src:Z" -w /src openlsc-dev bash -lc 'tools/ci/local_check.sh'
```

The pinned toolchain lands in `tools/.toolchain/` of the checkout, so it survives between runs. `:Z` relabels the
mount for SELinux hosts and is harmless elsewhere.

## 2. Pinned toolchain and sources

```bash
bash tools/build/bootstrap.sh
```

Reads `tools/build/deps.lock` and downloads, with a SHA-256 check on every download (a mismatch aborts):

| Item | Pin | Location |
|---|---|---|
| Zig | 0.14.1 (linux x86_64; aarch64 also pinned) | `tools/.toolchain/` (git-ignored) |
| SmolRTSP | commit `8ae3b5115f7a77c383080b51cb7fdba1046f862f` | `firmware/smolrtsp` |
| slice99 / metalang99 / datatype99 / interface99 | v0.7.8 / v1.13.5 / v1.6.5 / v1.0.2 | `firmware/smolrtsp/build/_deps/` |
| static BusyBox | 1.35.0 (host-side tests only) | `tools/.toolchain/` |

The script is idempotent and refuses to overwrite a locally modified `firmware/smolrtsp`.
`--print-plan` shows what would be fetched for this host without downloading; `--offline` (or
`OPENLSC_OFFLINE=1`) uses `tools/.cache` only and fails clearly if something is missing. Transient
failures (HTTP 5xx/429, network errors) are retried with exponential backoff.

## 3. Build `ak_rtsp` and `flash_tool`

```bash
. tools/build/env.sh                      # exports ZIG, OPENLSC_CC, ... and puts the pinned zig on PATH
make -C firmware/core ak_rtsp flash_tool
file firmware/core/ak_rtsp                  # expect: ELF 32-bit LSB executable, ARM, EABI5, statically linked
readelf -A firmware/core/ak_rtsp            # expect ARM926EJ-S / v5TE and no VFP attributes (soft-float)
```

`env.sh` must be sourced in the same shell as `make` (it is also how `make` finds `zig`). The Makefile
default is `zig cc -target arm-linux-musleabi -mcpu=arm926ej_s` and `make CC=...` still overrides it.
`ak_rtsp` is built with `-g`; `build_firmware.sh` installs a **stripped copy** (the build output is
not modified).

## 4. The other programs in the image

`build_firmware.sh` builds what is missing itself; to build them by hand (same shell, after `. tools/build/env.sh`):

```bash
make -C firmware/verify                     # firmware/verify/openlsc-verify, the signature check on the camera
make -C firmware/verify host                # openlsc-sign and openlsc-verify-host for the PC (signing, tests)
bash firmware/relay/build_camera_relay.sh   # dist/camera-relay/camera-relay, the optional relay client
```

## 5. Extract your APP partition

`build_firmware.sh` does this itself when it gets your dump (`--stock-app` or `--backup-dir`, section 7) and neither
`APP_EXTRACTED` nor `firmware/board/av130/app_extracted/` exists: it unpacks the APP into a fresh
`$FW_DIR/app_extracted`, removed and made again on every run. To unpack it by hand instead:

```bash
mkdir -p ~/openlsc-work
unsquashfs -d ~/openlsc-work/app_extracted ~/openlsc-backup/mtdblock7.bin
```

This is `APP_EXTRACTED`: the tree the camera mounts on `/usr` (`bin/`, `sbin/`, `local/`, `lib/`, ...).
`build_firmware.sh` refuses a tree without `bin/`, `sbin/` and `local/`. Read any `unsquashfs` warning
(for example about special files when you are not root): the image is packed with `-all-root`, but a
tree that failed to extract completely is not a valid input.

Before building, look at how the stock firmware launches network daemons:

```bash
grep -rnE 'telnetd|utelnetd|ftpd|tcpsvd|bftpd|vsftpd|sshd|httpd|lighttpd' ~/openlsc-work/app_extracted/sbin ~/openlsc-work/app_extracted/local
```

The Telnet/FTP patch assumes the daemons are started from `sbin/service.sh` in the APP, and the build gate
(`check_no_remote_shell.sh`) refuses an image in which any other text file starts one. That holds on the
validated units (Telnet and FTP were closed after boot); on another unit read the output above
([test plan](../hardware-test-checklists.md)).

## 6. Compression: xz (default) or gzip

`OPENLSC_SQUASHFS_COMP` selects the SquashFS compressor (`OPENLSC_SQUASH_COMP` is accepted as an alias):

| Value | Notes |
|---|---|
| `xz` (default) | Same format as the stock APP: xz, 128 KiB blocks, **no BCJ filter** (verified with `unsquashfs -s` on a real dump; ROOTFS is xz too and the running kernel mounts it, so xz SquashFS support is certain). Chosen as the default so the flash uses exactly the stock format, and validated on hardware. `OPENLSC_XZ_BCJ=1` adds `-Xbcj arm` (about 45 KB smaller, but the stock image does not use it, so kernel support is unproven). |
| `gzip` | Opt-in. The format the upstream project reports having flashed and booted. Kernel analysis of the real KERNEL dump (Linux 4.4.302, `mtdblock4`) found the SquashFS `zlib`, `lzo`, `xz` and `lz4` decompressor tables and `zlib_inflate`, so gzip is expected to work too, but only xz is proven on this unit. |

Sizes measured against a real APP dump (4,739,612 bytes used in the stock xz image): gzip 3,067,904 bytes
(2,174,976 free of 5,242,880), xz with BCJ 2,449,408 (2,793,472 free), xz without BCJ about 2,494,000.

Check what your own dump uses: `unsquashfs -s ~/openlsc-backup/mtdblock7.bin`. Use the default `xz`
(same format as the stock APP). Building both and comparing sizes in `build_report.txt`
is cheap: `OPENLSC_SQUASHFS_COMP=gzip` with a different `FW_DIR`.

## 7. Build the image

```bash
FW_DIR=~/openlsc-work/out bash firmware/board/av130/build_firmware.sh --backup-dir ~/openlsc-backup
```

`--backup-dir` takes either backup naming: `mtdblock0.bin` ... `mtdblock7.bin` (UART or manual backup) or
`mtd0-UBOOT.bin` ... `mtd7-APP.bin` with `MD5SUMS` (the installer card's `backup/indoor-<mac>/` folder, checked
against its `MD5SUMS`; a folder without it is an incomplete backup and refused). It fingerprints the APP for the
hardware check, reads the kernel name from partition 4 and, without a tree, unpacks the APP (section 5).
`--stock-app FILE` gives only the APP dump. With a tree of your own:

```bash
APP_EXTRACTED=~/openlsc-work/app_extracted \
FW_DIR=~/openlsc-work/out \
    bash firmware/board/av130/build_firmware.sh --stock-app ~/openlsc-backup/mtdblock7.bin
```

(`make -C firmware/core firmware` is the same script, with the default `APP_EXTRACTED=firmware/board/av130/app_extracted`
and `FW_DIR=firmware/board/av130`; prefer setting `FW_DIR` outside the repository.)

Environment variables (all optional), from the script header:

| Variable | Meaning |
|---|---|
| `APP_EXTRACTED` | Your unsquashed APP tree (default `firmware/board/av130/app_extracted`, else unpacked from `--stock-app` / `--backup-dir`) |
| `FW_DIR` | Output directory (default `firmware/board/av130`) |
| `AK_RTSP_BIN` | `ak_rtsp` binary (default `firmware/core/ak_rtsp`) |
| `ZIG_LICENSE`, `MUSL_COPYRIGHT` | Licence texts shipped in the image (default: from the pinned Zig tarball) |
| `OPENLSC_SQUASHFS_COMP` | `xz` (default) or `gzip` |
| `OPENLSC_ALLOW_UNSTRIPPED=1` | Install ELF binaries unstripped when no strip tool is found (default: fatal; the pinned `zig` from `tools/.toolchain/` is found automatically) |
| `OPENLSC_ALLOW_TIGHT=1` | Accept an image within one block (131072 bytes) of the partition size |
| `KEEP_PATCHED=1` | Reuse an existing `app_patched/` instead of copying the tree again |
| `SOURCE_DATE_EPOCH` | Fixed timestamp for the SquashFS (default: now) |

What the script does, in order: copies the tree to `$FW_DIR/app_patched/`; removes `bin/anyka_ipc`;
installs the wrapper and the single-entry `_ht_process.ini`, the stripped `ak_rtsp`, `camera-relay`,
`flash_tool`, `openlsc-verify`, `openlsc-ota` (and, only with `--ota-pub FILE`, that network update public key), the
`openlsc_*.sh` helpers, the licence texts under `/usr/local/openlsc/` (`LICENSE.openlsc`, `.mbedtls`, `.musl`, `.zig`, `.smolrtsp`, its four dependencies, `THIRD_PARTY_NOTICES.md`) and a `MANIFEST.txt`; patches `sbin/service.sh`
([what it removes](no-remote-shell.md#1-what-is-removed-at-build-time)); refuses an image in which any text file
still starts a Telnet/FTP server ([build gate](no-remote-shell.md#2-the-build-gate)); checks modes and refuses any
private-key material in the tree; runs `mksquashfs -b 131072 -all-root -noappend`; unpacks the result
and compares type, mode, symlink target and SHA-256 of every entry with the source tree; applies the
size guard; pads with `0xFF` to the partition size; verifies the padding.

**No private key of any kind is placed in the image** (only the public key given with `--ota-pub`, which the OTA path
checks; without `--ota-pub` the image carries no key and refuses every network update).

### Size guard

The APP partition is 5 242 880 bytes. The check runs on the SquashFS **before** padding:

- larger than 5 242 880: fatal, nothing is padded;
- less than 131 072 bytes (one block) free: fatal unless `OPENLSC_ALLOW_TIGHT=1`.

The padded image is then checked to be exactly 5 242 880 bytes, to start with the SquashFS bytes and to
contain nothing but `0xFF` afterwards. The free space on a real APP is **unknown until you build from
your dump** (the stock `anyka_ipc`, about 5.9 MB uncompressed, is removed; `ak_rtsp` stripped is about
129 KB, see the [resource report](../hardware-test-checklists.md)).

### Outputs in `FW_DIR`

| File | Content |
|---|---|
| `ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs` | The padded image, exactly 5 242 880 bytes. This is what gets flashed. |
| `ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs.sha256` | `sha256sum` line for the image |
| `build_report.txt` | Compression, SquashFS size, free bytes and %, size of each added file, 10 largest files, SHA-256 of image and binaries, warnings |
| `service_sh.diff` | Exact diff the Telnet/FTP patch applied to `sbin/service.sh` |
| `new_app_<comp>.squashfs`, `app_patched/`, `app_extracted/` | Intermediate files (`app_extracted/` only when the build unpacked your APP itself) |

Read `build_report.txt` and `service_sh.diff` completely. In particular check the `warnings:` count and
that the diff shows the telnet/FTP launch lines commented out with `# OPENLSC-DISABLED:`.

### If the build stops on `service.sh`

`patch_service_sh.sh` exits 3 when it finds no telnet/FTP launch line, and 2 when a matching line has a
shape it refuses to guess about. `build_firmware.sh` treats both as fatal; there is no override. A script whose
launch lines are all commented out already (LSC 3215672.3) is accepted with a NOTE as long as the SD hook is found.
Read the real `sbin/service.sh` and extend the patterns of `patch_service_sh.sh`.

If the build stops with "the image would still start a Telnet/FTP server", `check_no_remote_shell.sh` found a live
launch outside the patched lines; the message names the file and line.

## 8. Record the hashes

```bash
cd ~/openlsc-work/out
sha256sum -c ak_rtsp_firmware_*.squashfs.sha256
```

Copy the SHA-256 somewhere safe (it is checked again before flashing). Also keep the first
`md5sum` the flashing script prints (see [flash guide](flash-and-restore.md)). The image
embeds your stock APP tree: **do not publish it.**

The build is reproducible: building the same OpenLSC commit from the same stock APP again gives the same SHA-256
(see [reproducible builds](reproducible-builds.md)).

Next: [No remote shell](no-remote-shell.md), then [flash and restore](flash-and-restore.md).

## 9. The solar image (LSC 3225730)

The solar camera keeps its whole stock flash except two partitions: `compose.py` takes the owner's own partition
backup, swaps the initrd of the stock APP2 for one with OpenLSC's programs and boot script, and writes an empty CONFIG.
It never touches the camera. It needs Python 3.9 or later and the `lz4` command.

```bash
. tools/build/env.sh
make -C firmware/core av100                 # firmware/core/ak_rtsp-av100
make -C firmware/verify                     # firmware/verify/openlsc-verify
bash firmware/relay/build_camera_relay.sh   # dist/camera-relay/camera-relay
bash firmware/aux/build.sh                  # dist/aux/hbfeed, dist/aux/osl
bash firmware/aux/fsck/build-fsck.sh        # dist/aux/fsck/ (optional: --fsck "" leaves fsck out)
python3 firmware/board/av100/compose.py --partitions ~/openlsc-backup/solar-partitions
```

`--partitions` is a directory with one file per partition (`SPL.bin` ... `AK_CONFIG.bin`) read from your camera's
flash; their SHA-256s are checked against the one verified stock firmware, 6.10.33.

**Never change the stock hashes in `compose.py` to get past that check.** Another stock version, for example 6.10.42,
can differ in ways the image does not handle: the camera may boot without a picture, and the only other way back is a
programmer clipped to the flash chip. If your backup is refused, keep it private and unchanged, flash nothing, and
report the version in [issue #15](https://github.com/openlsc/firmware/issues/15).

`compose.py` also makes the way back to stock: it fills your APP2's checksum into the restore script, puts that
script's checksum into the image, and puts the script and your APP2 on both cards. It reads the result back and writes
nothing when they do not agree ([restore](flash-and-restore.md#solar-camera-back-to-the-stock-app2)).

The output goes to
`build/av100/app2-candidate/` (git-ignored): `APP2.bin`, `CONFIG.bin`, `flash-full.bin` for an SPI programmer, card
contents for a one-shot flash (`card-flash/`) and a rehearsal (`card-rehearsal/`), and `MANIFEST.txt`. It holds
proprietary stock files: never publish it. `--npu` adds person detection ([NPU](../av100/npu.md)). The header of
`compose.py` lists every input and option; its tests are in
[firmware/board/av100/TESTING.md](../../firmware/board/av100/TESTING.md). The image format is in
[app2-format](../av100/app2-format.md).

## 10. Sign the image

The network update checks an ed25519 signature trailer against the public key built into the running image. That key
is yours: every owner builds their own image from their own stock APP, so no central key can sign it, and none is put
in an image. Without a key the image refuses every network update and is updated from a card
(`installer/make-card.sh update`). The project signs only the kit you build from ([kit](kit.md)).

To use the network update, make your own key pair once and build with its public half. Keep the secret half out of the
checkout and out of any folder you share or back up without encryption:

```bash
make -C firmware/verify host
firmware/verify/openlsc-sign keygen ~/.config/openlsc/my-ota.key ~/.config/openlsc/my-ota.pub   # once
chmod 600 ~/.config/openlsc/my-ota.key
installer/make-card.sh install BACKUP_DIR --ota-pub ~/.config/openlsc/my-ota.pub                 # or update
#   (build_firmware.sh and assemble_from_kit.sh: --ota-pub FILE; compose.py, solar: --ota-pub FILE)
```

Give the `.pub` file. The two files look the same (64 hex digits each), so the builders refuse a file whose name ends
in `.key` or that only its owner can read, which is how `keygen` makes the secret key: it would otherwise end up in
the image and in the build report.

`make-card.sh`, `build_firmware.sh` and `sign_image.sh` also read the public key's path from `OPENLSC_OTA_PUB`. Set it
in your shell profile, and an update card built later cannot leave the key out by mistake.

Then sign each image you send over the network with the same key. Signing is a separate step: the build never reads
the secret key, so you can sign on another computer:

```bash
export OPENLSC_OTA_PUB=~/.config/openlsc/my-ota.pub OPENLSC_OTA_KEY=~/.config/openlsc/my-ota.key
tools/release/sign_image.sh --board av130 --version 0.1.0 --counter 1 ~/openlsc-work/out/ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs
tools/release/sign_image.sh --board av100 --version 0.1.0 --counter 1 build/av100/app2-candidate/APP2.bin
```

The output is the input name with `.signed` before the extension. `--counter` must go up with every image of a board:
cameras refuse a lower one. How the camera is told to fetch a signed image:
[reflashing from the running camera](flash-and-restore.md#reflashing-from-the-running-camera-without-uart). The defaults
of `sign_image.sh` (`keys/release-ed25519.pub`, the Keychain item) are the maintainer's own key
([keys/README.md](../../keys/README.md)).

**Changing your key.**

- **With a card (the simple way):** build an update card with `--ota-pub NEW.pub`. A card write is not checked against
  a key, and the image it writes carries only the new key.
- **Over the network only:** build an image with `--ota-pub OLD.pub --ota-next-pub NEW.pub` (`build_firmware.sh`,
  `assemble_from_kit.sh` or `compose.py`; `make-card.sh` has no `--ota-next-pub`). Sign it with the **old** key, the
  only one the camera knows, and send it: the camera then accepts both keys. From the next image on, build with
  `--ota-pub NEW.pub` alone and sign with the new key. The counter keeps going up across the change.

If you lose the secret key, update the camera from a card.

## 11. The installer card

The installer card puts the image on a stock camera, with a backup first. `installer/make-card.sh install BACKUP_DIR`
does everything below (and sections 2 to 8) in containers with one command. By hand, it is built from the outputs above
and your own stock APP partition:

```bash
sh installer/dev/container-build.sh      # podman or docker: tests + static ARM setupd in installer/out/
sh installer/hostapd/build.sh            # podman or docker: static hostapd for the indoor camera
python3 -I installer/build-card.py --image --indoor-stock ~/openlsc-backup/mtdblock7.bin
```

The result is `installer/out/camera-installer.img.xz` (`--dir /media/card` writes onto a mounted, empty FAT32 card
instead). Details, inputs and what is proven on hardware: [installer/README.md](../../installer/README.md).
