# Tests of the solar (AV100) image builder

Run from the repository root. None of these tests needs vendor files, except the one compose.py run that is skipped
unless the owner points it at their own stock backup.

## 1. app2.py and compose.py (Python, seconds)

    (cd firmware/board/av100 && python3 -m unittest -v test_app2)

Needs Python 3.9+ only. 14 synthetic tests (APP2 parse/pack/verify, alignment, signature trailer, newc round trip)
and `ComposeStockTests`, which is skipped unless `OPENLSC_AV100_PARTITIONS` names a directory with the owner's own stock
partitions (`SPL.bin` ... `AK_CONFIG.bin`, the same as `compose.py --partitions`; needs the `lz4` command). It
runs compose.py end to end with stand-in ARM ELF files for the programs and checks the image it writes into a
temporary directory (deleted afterwards). Never set it in public CI: the stock firmware is not redistributable.

    OPENLSC_AV100_PARTITIONS=/path/to/own/backup/partitions \
        python3 -m unittest -v firmware/board/av100/test_app2.py      # or from the directory, as above

## 2. main.sh, the card scripts and openlsc-ota (BusyBox ash in containers, about 12 minutes)

    sh firmware/board/av100/test_main_sh.sh                   # podman
    CONTAINER=docker sh firmware/board/av100/test_main_sh.sh  # docker (GitHub-hosted runners)

Three throwaway `busybox:1.37` containers run `test_main_inner.sh` (overlay/bin/main.sh: provisioning, crash-loop
guard, safe mode, deep sleep fallback, GET_MAC, network handover, relay identity and address handling, log mirror),
`test_card_inner.sh` (card/go.flash-app2.in and rescue/restore-stock.sh against a fake /proc/mtd and APP2 file) and
`test_ota_inner.sh` (overlay/usr/bin/openlsc-ota with real signatures). Each inner script first strips the container's
BusyBox down to the applets the camera has (`test_stock_env.sh`), so a script calling a missing command fails as it
would on the camera. They overwrite /bin, /sbin and /etc: never run the inner scripts on a host.

openlsc-ota's test needs `openlsc-verify` and `openlsc-sign` for the container's architecture. By default
test_main_sh.sh builds them from `firmware/verify` with a static musl gcc in an `alpine:3.21` container. Optional
environment: `PLATFORM` (e.g. `linux/arm64`; default the engine's native one), `BUSYBOX_IMAGE`, `ALPINE_IMAGE`,
`OPENLSC_TEST_BIN` (a directory with prebuilt static `openlsc-verify` and `openlsc-sign`, skips the alpine build).
Needs network access for the image pulls (`--pull=missing`). Exit status 0 when all three pass; each check prints
`ok` or `FAIL`.

## 3. Helpers in firmware/aux (seconds; the fsck build takes a few minutes)

    bash firmware/aux/build.sh --test           # aic_ota protocol test on a synthetic container (cc, python3)
    . tools/build/env.sh && bash firmware/aux/build.sh      # hbfeed, osl, aic_ota -> dist/aux/ (pinned Zig)
    bash firmware/aux/fsck/build-fsck.sh        # fsck.fat, fsck.exfat -> dist/aux/fsck/ (downloads, pinned SHA-256)

`firmware/aux/npu-av100/build.sh` needs a Bootlin armv5-eabi uClibc toolchain (`BOOTLIN_TC`) and is not part of CI.

## Suggested CI

- every push: `python3 -m unittest -v test_app2` (in firmware/board/av100), `bash firmware/aux/build.sh --test`,
  `shellcheck -S warning` on firmware/aux/*.sh, firmware/aux/*/build*.sh and test_main_sh.sh,
  `shellcheck -s sh -S error` on overlay/bin/main.sh and overlay/usr/bin/openlsc-ota;
- a slower job (changes under firmware/board/av100 or firmware/verify): `CONTAINER=docker sh firmware/board/av100/test_main_sh.sh`;
- the build job: `firmware/aux/build.sh` and `firmware/aux/fsck/build-fsck.sh` after `tools/build/bootstrap.sh`.

compose.py itself cannot run in public CI (it needs the owner's stock backup); its code paths are covered by
`ComposeStockTests` on a machine that has one.

## Verified (2026-12-05, podman 6.2 on an arm64 host, openlsc-dev = Ubuntu 24.04)

- `python3 -m unittest test_app2`: 15 tests, OK (1 skipped without partitions; with the owner's partitions: OK,
  also under Python 3.12 in openlsc-dev).
- `sh test_main_sh.sh`: all main.sh, flash script and openlsc-ota checks ok, exit 0.
- `firmware/aux/build.sh --test` and `firmware/aux/build.sh` (in openlsc-dev): ok, static ARM ELF outputs.
- `firmware/aux/fsck/build-fsck.sh` (in openlsc-dev): ok, static ARM ELF outputs.
- shellcheck as above: clean.
