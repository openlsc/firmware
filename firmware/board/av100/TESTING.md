# Tests of the solar (AV100) image builder

Run from the repository root. None of these tests needs vendor files, except the one compose.py run that is skipped
unless the owner points it at their own stock backup.

## 1. app2.py and compose.py (Python, seconds)

    (cd firmware/board/av100 && python3 -m unittest -v test_app2)

Needs Python 3.9+, and the `lz4` command for the compose runs. 30 tests: 29 synthetic tests (APP2 parse/pack/verify,
alignment, signature trailer, newc round trip, the ISP tuning file check, and compose.py end to end on two made-up stock
versions: each image, its restore script, its backup and the installer card belong together, and every mismatch is refused; the
card own_risk_card.py makes, and what it refuses)
and `ComposeStockTests`, which is skipped unless `OPENLSC_AV100_PARTITIONS` names a directory with the owner's own stock
partitions (`SPL.bin` ... `AK_CONFIG.bin`, the same as `compose.py --partitions`; needs the `lz4` command). It
runs compose.py end to end with stand-in ARM ELF files for the programs and checks the image it writes into a
temporary directory (deleted afterwards). Never set it in public CI: the stock firmware is not redistributable.

    OPENLSC_AV100_PARTITIONS=/path/to/own/backup/partitions \
        python3 -m unittest -v firmware/board/av100/test_app2.py      # or from the directory, as above

## 2. main.sh, the card scripts and openlsc-ota (BusyBox ash in containers, about 20 minutes)

    sh firmware/board/av100/test_main_sh.sh                   # podman
    CONTAINER=docker sh firmware/board/av100/test_main_sh.sh  # docker (GitHub-hosted runners)

Five throwaway `busybox:1.37` containers run `test_main_inner.sh` (overlay/bin/main.sh: provisioning, crash-loop
guard, safe mode, deep sleep fallback, GET_MAC, network handover, relay identity and address handling, log mirror),
`test_card_inner.sh` (card/go.flash-app2.in and rescue/restore-stock.sh against a fake /proc/mtd and APP2 file),
`test_rescue_inner.sh` (main.sh's rescue guard and restore-stock.sh together, for two stock versions, in normal and safe
mode: only the matching script and backup are written, a bad write is noticed and repeated; and flash-own-risk.sh: nothing
is written unless the image, the kernel and the device tree match the confirmation file),
`test_rehearsal_inner.sh` (payload checks, boot reservations, storage failures and diagnostic numbering) and
`test_ota_inner.sh` (overlay/usr/bin/openlsc-ota with real signatures). Each inner script first strips the container's
BusyBox down to the applets the camera has (`test_stock_env.sh`), so a script calling a missing command fails as it
would on the camera. They overwrite /bin, /sbin and /etc: never run the inner scripts on a host.

openlsc-ota's test needs `openlsc-verify` and `openlsc-sign` for the container's architecture. By default
test_main_sh.sh builds them from `firmware/verify` with a static musl gcc in an `alpine:3.21` container. Optional
environment: `PLATFORM` (e.g. `linux/arm64`; default the engine's native one), `BUSYBOX_IMAGE`, `ALPINE_IMAGE`,
`OPENLSC_TEST_BIN` (a directory with prebuilt static `openlsc-verify` and `openlsc-sign`, skips the alpine build).
Needs network access for the image pulls (`--pull=missing`). Exit status 0 when all five pass; each check prints
`ok` or `FAIL`.

The rehearsal test runs a generated `go` with dummy programs and records when it would stop stock processes.
A legacy handover or a new `boot N: rehearsal reserved` line consumes one attempt. A reservation counts even if
startup fails before handover. The default limit is six. Removing `rehearsal.log` resets the limit and existing
diagnostic filenames are skipped. The tests simulate storage failures and cannot verify physical SD card durability.

## 3. Helpers in firmware/aux (seconds; the fsck build takes a few minutes)

    bash firmware/aux/build.sh --test           # aic_ota protocol test on a synthetic container (cc, python3)
    . tools/build/env.sh && bash firmware/aux/build.sh      # hbfeed, osl, aic_ota -> dist/aux/ (pinned Zig)
    bash firmware/aux/fsck/build-fsck.sh        # fsck.fat, fsck.exfat -> dist/aux/fsck/ (downloads, pinned SHA-256)

`firmware/aux/npu-av100/build.sh` needs a Bootlin armv5-eabi uClibc toolchain (`BOOTLIN_TC`) and is not part of CI.

## CI

- `tests/av100_app2_test.sh` runs the unittest above, and `tests/aux_aic_ota_test.sh` runs `firmware/aux/build.sh --test`;
- the `containers` job runs `CONTAINER=docker sh firmware/board/av100/test_main_sh.sh`;
- `tools/ci/local_check.sh` (the `lint` group) runs shellcheck on every tracked script.

Public CI runs compose.py on made-up stock partitions only. `ComposeStockTests` covers the real ones on a machine that
has a backup.

## Verified (2026-12-05, podman 6.2 on an arm64 host, openlsc-dev = Ubuntu 24.04)

- `python3 -m unittest test_app2`: 15 tests, OK (1 skipped without partitions; with the owner's partitions: OK,
  also under Python 3.12 in openlsc-dev).
- `sh test_main_sh.sh`: all main.sh, flash script and openlsc-ota checks ok, exit 0.
- `firmware/aux/build.sh --test` and `firmware/aux/build.sh` (in openlsc-dev): ok, static ARM ELF outputs.
- `firmware/aux/fsck/build-fsck.sh` (in openlsc-dev): ok, static ARM ELF outputs.
- shellcheck as above: clean.
