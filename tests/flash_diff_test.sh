#!/usr/bin/env bash
# Host tests for flash_tool --diff / --compare (indoor OTA writer), on regular files standing in for the APP partition
# (OPENLSC_FLASH_FAKE_ERASESIZE). Linux only (needs <mtd/mtd-user.h> from the kernel headers).
set -uo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   - $1"; }
ko() { FAIL=$((FAIL + 1)); echo "  FAIL - $1"; }
eq() { if [ "$2" = "$3" ]; then ok "$1"; else ko "$1 (got '$2', want '$3')"; fi; }

${CC:-cc} -std=gnu99 -Wall -Wextra -Werror -O1 -o "$WORK/flash_tool" "$REPO/firmware/core/flash_tool.c" || { echo "cannot build flash_tool"; exit 1; }
FT=$WORK/flash_tool
export OPENLSC_FLASH_FAKE_ERASESIZE=4096
BS=4096
N=64 # a 256 KiB partition

mk() { head -c $((BS * N)) /dev/urandom >"$1"; }
setblock() { # FILE BLOCK BYTE
    printf "%0${BS}d" 0 | tr 0 "$3" | dd of="$1" bs=$BS seek="$2" conv=notrunc status=none
}
blk() { dd if="$1" bs=$BS skip="$2" count=1 status=none | md5sum | cut -d' ' -f1; }

echo "identical: nothing written"
mk "$WORK/img"; cp "$WORK/img" "$WORK/flash"
touch -d '2000-01-01' "$WORK/flash"
out=$("$FT" --diff "$WORK/img" "$WORK/flash"); rc=$?
eq "exit 0" "$rc" 0
case "$out" in *"changed 0 of 64"*IDENTICAL*) ok "says IDENTICAL" ;; *) ko "output: $out" ;; esac
eq "flash untouched (mtime)" "$(stat -c %Y "$WORK/flash")" "$(date -d 2000-01-01 +%s)"
"$FT" --compare "$WORK/img" "$WORK/flash" >/dev/null; eq "--compare identical: 0" "$?" 0

echo "three blocks differ: only they are written"
cp "$WORK/img" "$WORK/new"
setblock "$WORK/new" 0 a; setblock "$WORK/new" 7 b; setblock "$WORK/new" 63 c
"$FT" --compare "$WORK/new" "$WORK/flash" >/dev/null; eq "--compare differs: 3" "$?" 3
eq "--compare wrote nothing" "$(cmp -s "$WORK/img" "$WORK/flash" && echo same)" same
out=$("$FT" --diff "$WORK/new" "$WORK/flash"); rc=$?
eq "exit 0" "$rc" 0
case "$out" in *"changed 3 of 64"*"progress 3/3"*"DIFF RESULT: OK 3 blocks"*) ok "reports 3 blocks" ;; *) ko "output: $out" ;; esac
eq "flash equals the new image" "$(cmp -s "$WORK/new" "$WORK/flash" && echo same)" same

echo "interrupted write: block 0 stays erased"
mk "$WORK/img2"; cp "$WORK/img2" "$WORK/flash2"
cp "$WORK/img2" "$WORK/new2"; for b in 0 3 9 20; do setblock "$WORK/new2" $b x; done
out=$(OPENLSC_FLASH_FAIL_AFTER=1 "$FT" --diff "$WORK/new2" "$WORK/flash2"); rc=$?
eq "exit 1" "$rc" 1
case "$out" in *"DIFF RESULT: FAILED interrupted"*) ok "says FAILED" ;; *) ko "output: $out" ;; esac
eq "block 0 erased (all 0xFF)" "$(blk "$WORK/flash2" 0)" "$(head -c $BS /dev/zero | tr '\0' '\377' | md5sum | cut -d' ' -f1)"
eq "first changed block written" "$(blk "$WORK/flash2" 3)" "$(blk "$WORK/new2" 3)"
eq "unchanged block untouched" "$(blk "$WORK/flash2" 4)" "$(blk "$WORK/img2" 4)"
out=$("$FT" --diff "$WORK/new2" "$WORK/flash2"); rc=$?
eq "a second run completes it" "$rc" 0
eq "flash equals the image" "$(cmp -s "$WORK/new2" "$WORK/flash2" && echo same)" same

echo "refusals: nothing written"
head -c $((BS * N - 1)) /dev/urandom >"$WORK/short"
cp "$WORK/img" "$WORK/flash3"
"$FT" --diff "$WORK/short" "$WORK/flash3" >/dev/null 2>&1; eq "wrong size: exit 2" "$?" 2
eq "wrong size: flash untouched" "$(cmp -s "$WORK/img" "$WORK/flash3" && echo same)" same
unset OPENLSC_FLASH_FAKE_ERASESIZE
"$FT" --diff "$WORK/new" "$WORK/flash3" >/dev/null 2>&1; eq "not an MTD device: exit 2" "$?" 2
"$FT" --bogus >/dev/null 2>&1; eq "usage: exit 1" "$?" 1

echo "flash_diff: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
