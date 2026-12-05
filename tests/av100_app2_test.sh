#!/usr/bin/env bash
# Host tests of the AV100 (solar) image builder: firmware/board/av100/app2.py and compose.py on synthetic data
# (firmware/board/av100/TESTING.md). The compose run on a real stock backup is skipped: never set
# OPENLSC_AV100_PARTITIONS in CI, the stock firmware is not redistributable.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
command -v python3 >/dev/null 2>&1 || { echo "skip: no python3"; exit 0; }
unset OPENLSC_AV100_PARTITIONS
cd "$REPO/firmware/board/av100"
python3 -m unittest -v test_app2
