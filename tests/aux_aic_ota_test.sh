#!/usr/bin/env bash
# Host test of firmware/aux/aic_ota (the AIC8800 update installer) against a synthetic update container.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
command -v "${HOST_CC:-cc}" >/dev/null 2>&1 || { echo "skip: no host C compiler"; exit 0; }
command -v python3 >/dev/null 2>&1 || { echo "skip: no python3"; exit 0; }
bash "$REPO/firmware/aux/build.sh" --test
