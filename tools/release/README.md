# Release tools

What remains here builds and checks the camera kit; the publication process for this project is not written yet.

A kit contains only Akam's own files (ARM binaries built here, overlay scripts, licences). It never contains a camera
image or any vendor content: the user supplies their own APP dump. User-facing description:
[docs/manual/kit.md](../../docs/manual/kit.md).

## Kit (`make_kit.sh`)

`AKAM_KIT_VERSION=X.Y.Z tools/release/make_kit.sh [--model ID]` (output `dist/kit/`). It builds the binaries, runs the
time64 gate, writes `MANIFEST.txt` and `SHA256SUMS`, and packs `akam-kit-<model>-X.Y.Z.tar.xz`. A kit built from a
dirty tree, with `--no-build` or with a gate override is stamped `kit_grade=test` in `MANIFEST.txt`, and
`verify_kit.sh` refuses it unless `--allow-test-kit` is given.

Signing is optional and done by hand with an SSH key kept outside the repository:

```sh
ssh-keygen -Y sign -f ~/.ssh/<release-key> -n akam-release dist/kit/SHA256SUMS     # writes SHA256SUMS.sig
```

`verify_kit.sh --allowed-signers FILE` checks such a signature (principal and namespace `akam-release`). Without
`--allowed-signers` a signed kit cannot be authenticated and is refused; an unsigned kit needs `--allow-unsigned`
(checksum-only trust).

## Camera models (`models/`)

One file per camera model: its stock firmware fingerprints and their status. The kit of a model carries its file as
`supported_hardware.txt` and its id as `model=<id>`. A record becomes `validated` only after an Akam image for that
fingerprint was flashed and run on real hardware. Anything not marked validated may not work or may brick the camera:
the build asks for an explicit flag, and a different MTD layout is refused.

## Files

| File | Role |
|---|---|
| `make_kit.sh` | build, gate, MANIFEST, SHA256SUMS, tarball of ONE model's kit |
| `verify_kit.sh` | user-side verification (checksums, optional signature, MANIFEST, `kit_format`, `--expect-model`) |
| `sign_image.sh` | signs a firmware image for the on-camera update check |
| `image_files.txt` | single list of the Akam files installed into the image |
| `models/<id>.txt` | the camera model registry: stock firmware fingerprints and their status |
| `firmware_version` | the firmware version of the tree |

`kit_format` stays 1. Bump `KIT_FORMAT` in `make_kit.sh` and `SUPPORTED_KIT_FORMATS` in `verify_kit.sh` together when
the kit layout changes incompatibly.
