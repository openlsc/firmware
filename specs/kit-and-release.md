# Kit and release

The indoor image can be built from a **kit** of OpenLSC's own files. The kit never contains a camera image or any vendor
content. The user's PC combines the kit with the user's own backup to build the image locally. This file covers the kit,
its checksums and signature, how it is verified, how the image is assembled from it, image signing, and the size
budgets.

Status: **host-tested only**. No release is published and no kit has been signed with the project's kit key yet;
official releases (published, signed kits) and a release process are planned, not built. A kit built from a development
tree is stamped `kit_grade=test`. The firmware version (`kit/firmware_version`) is recorded in every kit `MANIFEST.txt`
and in the image.

## 1. Kit contents

A kit is the tarball `openlsc-kit-<model>-X.Y.Z.tar.xz` for ONE camera model (`<model>` is the model id, see section 4; X.Y.Z is
the firmware version, plain semver, without a prefix). Its top directory is
`openlsc-kit-<model>-X.Y.Z`.

| Path in the kit | Content |
|---|---|
| `bin/ak_rtsp`, `bin/openlsc-verify`, `bin/camera-relay`, `bin/flash_tool` | Stripped ARM binaries (static musl, built with the pinned Zig). Exactly these four |
| `overlay/` | Files copied into the APP tree: `sbin/ak_rtsp_wrapper.sh`, `sbin/openlsc_*.sh`, `local/_ht_process.ini`, `bin/openlsc-ota` (no links; no key: the network update key is the image builder's, `--ota-pub`) |
| `patches/` | `patch_service_sh.sh`, `patch_ethernet_hostname.sh` (host tools run at image build time) |
| `scripts/flash/` | The tracked scripts of `tools/flash_scripts/` (flash and restore helpers) |
| `scripts/hwcheck/openlsc_hwcheck.sh` | The read-only hardware check |
| `licenses/` | `LICENSE.openlsc`, `THIRD_PARTY_NOTICES.md`, Mbed TLS, musl, Zig, SmolRTSP and its four dependencies |
| `supported_hardware.txt` | The registry entry of the kit's model (`kit/models/<model>.txt`): validated, reported and untested stock firmware fingerprints |
| `SOURCES.txt` | Source offer: repository, source commit, pinned third-party inputs with hashes |
| `MANIFEST.txt` | Build record (below) |
| `SHA256SUMS` | Inner list: every file except `MANIFEST.txt` |

Which OpenLSC files go into the image is listed once, in `kit/image_files.txt` (`file <mode> <kit path> <image
path> <source>` and `link <target> <kit path> <image path>`). `tests/kit_test.sh` builds an image with
`build_firmware.sh` and fails if it disagrees with the list.

The kit build refuses forbidden content: any private key, `*_host_key*`, `id_rsa*`, `id_ed25519*`, `*.pem`, `*.squashfs`,
`*.img`, `*.ko`, or a squashfs magic (`hsqs`) in the scripts, overlay, patches or licences.

### MANIFEST.txt

`key=value` lines: `kit_format` (1), `kit_grade` (`release` or `test`), `openlsc_version` (the firmware version), `model` (the
camera model id), `source_commit`, `built_utc`, `deps_lock_sha256`, `zig_version`, `target` (`arm-linux-musleabi`),
`time64_gate=pass`, the gate tool hash and disassembler, `supported_hardware_sha256`, `supported_hardware` (counts per
status). `model` is required, appears exactly once, follows the model id rule of section 4, must equal the `model=` header of
`supported_hardware.txt` and gives the top directory name (`openlsc-kit-<model>-<openlsc_version>`).

`kit_format` stays 1: `model=` was added before the first public release, so no kit without it was ever published, and the
verifier simply requires it. Bump `KIT_FORMAT` in `make_kit.sh` and `SUPPORTED_KIT_FORMATS` in `verify_kit.sh` together
when the layout changes incompatibly. `kit_format` is the compatibility contract between a verifier and a kit; the model
decides which camera a kit is for.

### Build gates

- `ak_rtsp`, `flash_tool` and `openlsc-verify` are rebuilt from clean; `camera-relay` is rebuilt with
  `firmware/relay/build_camera_relay.sh`.
- **time64 gate** (blocking): `tools/build/check_time32.sh --require-263` on `ak_rtsp` and `camera-relay`. If it fails no
  kit is written. See [architecture.md](architecture.md) section 8.
- The tree MUST be clean (no uncommitted and no untracked file) and on the commit to release. Anything else
  (`OPENLSC_KIT_ALLOW_DIRTY`, `--no-build`, a gate override) yields `kit_grade=test`.
- The tarball is reproducible for identical inputs: sorted names, fixed mtime from `SOURCE_DATE_EPOCH`, owner 0/0,
  `xz -9e -T1`. Two builds of the same commit are byte-identical (`tools/ci/repro_check.sh`,
  [reproducible builds](../docs/manual/reproducible-builds.md)).

## 2. Checksums and signature

`make_kit.sh` writes the kit's `SHA256SUMS` (sorted, `sha256sum` format) next to the tarball.
`tools/release/sign_kit.sh [DIR]` signs it with the project's kit key (`ssh-keygen -Y sign -n openlsc-release`; an
Ed25519 or Ed25519-SK key kept outside the repository, `OPENLSC_KIT_KEY`, default `~/.config/openlsc/kit-signing`). It
writes `SHA256SUMS.sig`, never overwrites one, refuses a `kit_grade=test` kit unless `--allow-test-kit` is given,
then runs `verify_kit.sh` on every listed tarball and removes the signature if a check fails. The trust list is the
`ssh-keygen` allowed-signers file `keys/allowed_signers` (principal and namespace both `openlsc-release`: the kit key,
then an offline standby key). `verify_kit.sh` uses it when no `--allowed-signers FILE` is given
([keys/README.md](../keys/README.md)).

## 3. Verification (`verify_kit.sh`)

`verify_kit.sh` (bash 3.2 compatible; nothing from the kit is executed) checks, for a tarball:

1. The tarball's sha256 matches its line in `SHA256SUMS`.
2. `SHA256SUMS.sig` verifies against the allowed signers (`--allowed-signers FILE`, else `keys/allowed_signers` next
   to the script). An **invalid** signature always fails. No signature fails too unless `--allow-unsigned` is given (a
   loud warning is printed either way); a signature with no trust file at all always fails.
3. The archive is listed first (only regular files and directories, no symlinks at all; names limited to
   `A-Z a-z 0-9 . _ + - /`; no absolute or `..` paths; no duplicates; sane modes and total size), then extracted into a
   private temporary directory, and checked as in directory mode. The tarball is copied there first, so what is hashed,
   listed and extracted is one and the same file.

Directory mode: the kit's own `SHA256SUMS` and `MANIFEST.txt` must agree with every file (content, mode, link target), with
nothing missing or extra; `kit_format` supported; one valid `model`, matching the archive directory and the `model=` header
of `supported_hardware.txt`; `time64_gate=pass`; `kit_grade=release` (`--allow-test-kit` otherwise);
`supported_hardware.txt` present. A directory cannot be authenticated, so it needs `--allow-unsigned`.

Options: `--allowed-signers FILE`, `--sums FILE`, `--sig FILE`, `--allow-unsigned`, `--expect-sha256 HEX` (at least 8 hex
digits, cross-checked against another channel), `--expect-model ID` (the kit must be for that camera model),
`--allow-test-kit`, `--extract-to DIR`. Exit: 0 verified, 1 failed, 2 usage or missing tool, 3 unsigned without
`--allow-unsigned` (everything else fine).

After the kit is verified, image assembly runs: `tools/image/assemble_from_kit.sh`
calls `build_firmware.sh --kit`, which verifies the kit again, fingerprints the user's stock APP against
`supported_hardware.txt`, and installs the files of `image_files.txt`. In kit mode the machine-code time64 check is
replayed on the installed binaries when `gdb` exists (`--recheck-time64`); otherwise the MANIFEST and the hashes are
trusted.

## 4. Camera models and the supported hardware list

Each camera model has a file `kit/models/<model-id>.txt` (the registry; the old single file
`supported_hardware.txt` is now the entry of the kit's model, shipped inside the kit under that name). The **model id** is
the file name: lowercase `a-z`, `0-9` and single `-`, 3 to 40 characters, of the shape `<brand>-<form>-<resolution>-<soc>`
(today `lsc-indoor-1080p-ak3918`: LSC Smart Indoor 1080p, article `3215672.3`, and `lsc-outdoor-2k-ak3918`: LSC Smart
Connect Outdoor 2K, article `3225728`, both Anyka AK3918AV130). It is stable for ever (it
is in the asset names and in every kit); a different board, SoC, partition table or stock firmware family gets a new id, the
same hardware under another article number keeps its id.

A model file has header lines `key=value` (`supported_hardware_format=2`, `model`, `name`, `articles`, `soc`, `flash`,
`layout`, `sensor`; a tool ignores keys it does not know), then one record per line, fields separated by `|`:

`status|device|soc|kernel|mtd_layout|app_squashfs|app_sha256|busybox|app_md5|stock_version`

Format 2 added `app_md5` (the camera scripts compare the flash with it: BusyBox has `md5sum` only) and
`stock_version` (the stock firmware version the installer card shows). Every reader of stock APP digests takes them from
these files: `build_firmware.sh` (the verdict), `installer/make-card.sh` (which backup it accepts, and whether it asks for
`--i-understand-untested`) and `installer/build-card.py` (the stock APPs a card may write over: those of the backup's own
model only).

| Status | Meaning |
|---|---|
| `validated` | An image built for this exact fingerprint was flashed and ran on real hardware (boot, RTSP, Telnet off) |
| `reported` | Someone else reported it working; not reproduced |
| `untested` | May or may not work; `build_firmware.sh` refuses it without `--i-understand-untested` |

Anything not listed is unknown and treated as `untested`. Today: one `validated` record (LSC Smart Indoor 1080p
`3215672.3`, kernel `4.4.302-cip94`, 8 partitions with `mtd7=APP 00500000`, squashfs xz block 131072 no BCJ, a recorded
stock APP sha256, BusyBox 1.30.1), one `untested` for the `3215672.2` boards (its stock APP digests are recorded), and a
catch-all `untested` line.
The verdict is decided by the stock APP sha256; the kernel line only warns; the partition table must always match.
The solar camera has no model file yet: `firmware/board/av100/compose.py` checks the owner's partitions against the
SHA-256s of the one verified stock firmware.

## 5. Image signing and releases

`tools/release/sign_image.sh --board av130|av100 --version V --counter N IN [OUT]` appends the ed25519 signature trailer
(`firmware/verify/trailer.h`) to a padded indoor image or a solar `APP2.bin`, then checks the result with `openlsc-verify`
against `OPENLSC_OTA_PUB` (default `keys/release-ed25519.pub`, the maintainer's key; the secret half: `OPENLSC_OTA_KEY`;
`OPENLSC_RELEASE_PUB` and `OPENLSC_RELEASE_KEY` are the older names). A camera carries only the key
its image was built with (`--ota-pub` of `build_firmware.sh`, `assemble_from_kit.sh`, `installer/make-card.sh` and
`compose.py`): the owner's. Neither the kit nor a default build carries a key, and such an image refuses every network
update. The builders refuse an `--ota-pub` file named `.key` or readable by its owner only (the secret key, which has
the same 64-hex format). The secret key is piped to `openlsc-sign` on stdin and is
never in the repository, on a command line or in a log ([keys/README.md](../keys/README.md)). The release counter must go up
with every release of a board; cameras refuse a lower one unless a downgrade is allowed for that update.

There is no release pipeline in the repository: nothing builds, tags, signs or publishes a release. Signed official
releases are planned. A published release must never carry a firmware image or a dump.

### Pinned toolchain

`tools/build/deps.lock` pins, with URL and SHA-256: Zig 0.14.1 (linux x86-64 and aarch64), SmolRTSP (commit
`8ae3b5115f7a`) and its four dependencies (Slice99, Metalang99, Datatype99, Interface99), Mbed TLS 3.6.8 (for the
camera relay client), and BusyBox for host-side camera-script tests. `tools/build/bootstrap.sh` installs them into
`tools/.toolchain/` (git-ignored).

## 6. Size budgets

| Artifact | Budget | Notes |
|---|---|---|
| APP image | Exactly 5,242,880 bytes | The squashfs content is about 2.6 MB; the build fails when the image comes within one block of the limit (unless `OPENLSC_ALLOW_TIGHT=1`) |
| `ak_rtsp` stripped | About 0.33 MB | Features are measured: MQTT about +39 KB (+23 KB without DNS), backchannel about +13 KB. A feature that costs more than twice its estimate, or 200 KB of RAM, stops for a decision |
| Stack protector | Costs +3.1 % on every object (+10.2 KB), over the 2 % budget; applied only to the objects that parse untrusted input (HTTP, `rtsp_auth`, `control`): +1.06 % (measured on an earlier, larger set of parsers) | `_FORTIFY_SOURCE`, RELRO and PIE do not apply to static non-PIE musl |
| RAM | Idle RSS and per-feature deltas are recorded per feature; video frame rate and bitrate must not change beyond measurement noise with all optional features idle | Not yet measured on a camera |


## 7. Tests

`tests/kit_test.sh`, `build_from_kit_test.sh`, `build_firmware_test.sh`, `verify_test.sh`, `bootstrap_test.sh`,
`time32_shim_test.sh`, `readme_links_test.sh`.
