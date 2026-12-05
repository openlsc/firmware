#!/bin/sh
# gen_version.sh -- called by the Makefile before compiling version.c.
# Increments build_number.txt and writes version_info.h.
# A build from a copied tree (the build host gets an rsync, not a checkout) passes what the source checkout says:
#   OPENLSC_GIT_DESCRIBE   git describe --always --dirty of the source (else: git describe here, or "unknown")
#   OPENLSC_BUILD_NUMBER   the build number (decimal; the solar images use the image number), else the counter

BUILD_NUM_FILE=build_number.txt

case "${OPENLSC_BUILD_NUMBER:-}" in
    '') [ -f "$BUILD_NUM_FILE" ] || echo 0 > "$BUILD_NUM_FILE"
        num=$(( $(cat "$BUILD_NUM_FILE") + 1 ))
        echo "$num" > "$BUILD_NUM_FILE" ;;
    *[!0-9]*) echo "gen_version.sh: OPENLSC_BUILD_NUMBER must be decimal" >&2; exit 1 ;;
    *) num=$OPENLSC_BUILD_NUMBER ;;
esac

case "${OPENLSC_GIT_DESCRIBE:-}" in
    '') git=$(git describe --always --dirty=-dirty 2>/dev/null) || git=unknown ;;
    *[!A-Za-z0-9._-]*) echo "gen_version.sh: OPENLSC_GIT_DESCRIBE has characters outside [A-Za-z0-9._-]" >&2; exit 1 ;;
    *) git=$OPENLSC_GIT_DESCRIBE ;;
esac
[ -n "$git" ] || git=unknown

ts=$(date '+%Y-%m-%d %H:%M:%S')

cat > version_info.h <<HDR
#pragma once
#define BUILD_NUMBER $num
#define BUILD_TIMESTAMP "$ts"
#define GIT_HASH "$git"
HDR

echo "[mk] build #$num  git:$git  $ts"
