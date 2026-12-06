#!/bin/sh
# gen_version.sh -- called by the Makefile before compiling version.c; writes version_info.h.
# The output depends only on the source, never on the machine or the time of the build, so two builds of the same
# commit give identical binaries (docs/manual/reproducible-builds.md):
#   BUILD_NUMBER     OPENLSC_BUILD_NUMBER if set (decimal; the solar images use the image number), else the number
#                    of commits in the history (git rev-list --count HEAD), else 0
#   GIT_HASH         OPENLSC_GIT_DESCRIBE if set (a build from a copied tree passes what the checkout says), else
#                    git describe --always --dirty, else "unknown"
#   BUILD_TIMESTAMP  SOURCE_DATE_EPOCH if set, else the commit time of HEAD, else 0; shown in UTC
set -eu

case "${OPENLSC_BUILD_NUMBER:-}" in
    '') num=$(git rev-list --count HEAD 2>/dev/null) || num=0 ;;
    *[!0-9]*) echo "gen_version.sh: OPENLSC_BUILD_NUMBER must be decimal" >&2; exit 1 ;;
    *) num=$OPENLSC_BUILD_NUMBER ;;
esac

case "${OPENLSC_GIT_DESCRIBE:-}" in
    '') git=$(git describe --always --dirty=-dirty 2>/dev/null) || git=unknown ;;
    *[!A-Za-z0-9._-]*) echo "gen_version.sh: OPENLSC_GIT_DESCRIBE has characters outside [A-Za-z0-9._-]" >&2; exit 1 ;;
    *) git=$OPENLSC_GIT_DESCRIBE ;;
esac
[ -n "$git" ] || git=unknown

case "${SOURCE_DATE_EPOCH:-}" in
    '') epoch=$(git log -1 --format=%ct 2>/dev/null) || epoch=0 ;;
    *[!0-9]*) echo "gen_version.sh: SOURCE_DATE_EPOCH must be an integer" >&2; exit 1 ;;
    *) epoch=$SOURCE_DATE_EPOCH ;;
esac
[ -n "$epoch" ] || epoch=0
# GNU and BusyBox date take -d @N, BSD/macOS date takes -r N.
ts=$(date -u -d "@$epoch" '+%Y-%m-%d %H:%M:%S' 2>/dev/null || date -u -r "$epoch" '+%Y-%m-%d %H:%M:%S')

new=$(printf '#pragma once\n#define BUILD_NUMBER %s\n#define BUILD_TIMESTAMP "%s UTC"\n#define GIT_HASH "%s"\n' "$num" "$ts" "$git")
# Rewrite only on a change, so an unchanged tree does not recompile version.c's users.
if [ ! -f version_info.h ] || [ "$(cat version_info.h)" != "$new" ]; then
    printf '%s\n' "$new" > version_info.h
fi

echo "[mk] build #$num  git:$git  $ts UTC"
