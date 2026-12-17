# Third-party notices

OpenLSC builds on, or ships, the following third-party work. Versions are the
ones pinned in `tools/build/deps.lock`.

## Action-Smart-Connect-Flasher (MIT)

Source: https://github.com/4ddict/Action-Smart-Connect-Flasher
(`install.sh` v0.3.2, commit b99baf2)

Four fixes in `firmware/core/` were ported from the patches that `install.sh`
applies at build time:

- `ae.c`: default AE `exp_max` lowered from 1039 to 2.
- `rtsp.c`: RTSP client socket kept blocking (no `O_NONBLOCK`).
- `night.c`: auto day/night thresholds NIGHT=3000 / DAY=1200.
- `night.c`: mutex-protected tuning and mode-change reset of the debounce/lock
  state (the `night_get_snapshot` / `g_mode_generation` logic).

```
MIT License

Copyright (c) 2026 LSC 3215672.2 Decloud Wizard contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Licence texts in the image

The image carries, in `/usr/local/openlsc/`, the licence texts of the
code linked into `ak_rtsp` and `camera-relay`: `LICENSE.musl` (musl's
`COPYRIGHT`, from the pinned Zig tarball), `LICENSE.smolrtsp`, and
`LICENSE.slice99`, `LICENSE.metalang99`, `LICENSE.datatype99`,
`LICENSE.interface99` (their macros are expanded into `ak_rtsp`), `LICENSE.zig`
(Zig's compiler-rt is linked into every binary) and `LICENSE.openlsc` (the
repository's own MIT licence, covering `ak_rtsp`), plus this file as
`THIRD_PARTY_NOTICES.md` (it carries the flasher's MIT notice above). They are
copied unmodified from the pinned sources by `build_firmware.sh`, which fails
if one is missing, and are listed with their SHA-256 in `MANIFEST.txt`.

## Mbed TLS (Apache-2.0)

The camera relay client built by `firmware/relay/build_camera_relay.sh` links Mbed TLS 3.6.8
(`tools/build/deps.lock`), configured by `firmware/relay/relay_mbedtls_config.h`; the library sources are
unmodified. Copyright The Mbed TLS Contributors, licensed under the Apache License 2.0. The licence text ships in the
image as `local/openlsc/LICENSE.mbedtls` (from the pinned release tarball).

## SmolRTSP and its dependencies (all MIT)

Linked into `ak_rtsp` (SmolRTSP) or used as headers at compile time (the
other four). Each project's own `LICENSE` file carries the full text.

| Project | Version | Copyright | Source |
|---|---|---|---|
| SmolRTSP | commit 8ae3b51 | (c) 2020-2024 OpenIPC | https://github.com/OpenIPC/smolrtsp |
| slice99 | v0.7.8 | (c) 2020-2025 hirrolot | https://github.com/hirrolot/slice99 |
| metalang99 | v1.13.5 | (c) 2020-2025 hirrolot | https://github.com/hirrolot/metalang99 |
| datatype99 | v1.6.5 | (c) 2020-2025 hirrolot | https://github.com/hirrolot/datatype99 |
| interface99 | v1.0.2 | (c) 2021-2025 hirrolot | https://github.com/hirrolot/interface99 |

## Monocypher (BSD-2-Clause or CC0)

Version 4.0.3, https://monocypher.org, copied unmodified to `firmware/verify/monocypher/` (provenance and
checksum in its README.md). Linked into `openlsc-verify` (camera) and `openlsc-sign` (build machine) for ed25519 and
SHA-512. Copyright (c) 2017-2023 Loup Vaillant, (c) 2017-2019 Michael Savage, (c) 2017-2023 Fabio Scotoni; used
under the 2-clause BSD licence, full text in `firmware/verify/monocypher/LICENCE.md`. Images that ship
`openlsc-verify` must also ship that licence file.

## Zig (MIT) - build tool only

Source: https://ziglang.org/ (version 0.14.1)

`zig cc` is used as the cross-compiler (`arm-linux-musleabi`). Zig is
downloaded by `tools/build/bootstrap.sh`, is not part of this repository, and
the compiler itself is not distributed with the firmware. The musl libc and the
compiler-rt that Zig links statically into the binaries are MIT licensed; their
notices ship in the image (`LICENSE.musl`, `LICENSE.zig`).

## lsc-tuya-toolkit (tasarren): not distributed

lsc-tuya-toolkit (tasarren) is not part of OpenLSC and is not distributed by it; OpenLSC's tools no longer use it.
Some docs mention it as one way to get a shell on a stock camera (stock capture); get it from its author. It carries no licence file: do not redistribute it.

## Built from source by OpenLSC scripts (not stored in this repository)

These programs are downloaded at build time, checked against pinned SHA-256 sums or commits, and built from their
upstream source. Binaries built from them may be shipped in OpenLSC kits and installer card images; their complete
corresponding source is the pinned upstream release plus the build script named here, and is offered with every
release that contains them.

| Component | Licence | Build script | Shipped in |
|---|---|---|---|
| hostapd 2.11 (w1.fi) | BSD-3-Clause | `installer/hostapd/build.sh` | installer card (indoor access point) |
| libnl-tiny (OpenWrt, pinned commit) | LGPL-2.1 | `installer/hostapd/build.sh` (linked statically into hostapd; rebuild with the script to relink) | installer card |
| dosfstools 4.2 (`fsck.fat`) | GPL-3.0-or-later | `firmware/aux/fsck/build-fsck.sh` | AV100 image (SD card repair) |
| exfatprogs 1.2.6 (`fsck.exfat`) | GPL-2.0-only | `firmware/aux/fsck/build-fsck.sh` | AV100 image (SD card repair) |
| Dropbear 2026.95 (`dropbear`) | MIT (bundled libtomcrypt and libtommath: public domain) | `firmware/aux/rehearsal-shell/build.sh` | not shipped: built by the owner for an AV100 rehearsal card |

The GPL and LGPL programs run as separate processes; no OpenLSC code is linked with them.

