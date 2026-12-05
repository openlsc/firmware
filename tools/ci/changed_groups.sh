#!/usr/bin/env bash
# Which check groups does a set of changed files require? (GitHub CI: job "changes"; see .github/workflows/ci.yml.)
# Usage: tools/ci/changed_groups.sh [--all] [BASE]     changed files = git diff --name-only --no-renames BASE...HEAD
#        git diff --name-only --no-renames ... | tools/ci/changed_groups.sh -      changed files from stdin
# Prints "shell=true|false", "native=..." (one per line; GITHUB_OUTPUT format).
#   --all, no BASE, or an unknown/unreachable BASE: everything runs (never skip checks on doubt).
# Rules, per changed path (when unsure, more groups run, never fewer):
#   docs only (README.md, other *.md, docs/, images/, specs/, .github/ISSUE_TEMPLATE/) -> nothing
#       (lint still runs); but THIRD_PARTY_NOTICES.md, LICENSE and CHANGELOG.md are packed by the kit scripts -> shell
#   firmware/**, tests/native/**                             -> native + shell (shell tests build against firmware/)
#   tests/<name>_test.sh                                     -> the group of that test (tools/ci/test_groups.txt)
#   tools/lib, tools/build, tools/ci (shared by every group) -> everything
#   kit/**, tools/release/**                                 -> shell
#   other tools/**/*.sh                                      -> shell + native
#   anything else (deps.lock, workflows, fixtures, tests helpers...) -> everything
set -uo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
# shellcheck source=tools/ci/groups.sh
. "$HERE/groups.sh"

shell=false
native=false
all() { shell=true native=true; }

files=""
if [ "${1:-}" = - ]; then
    files=$(cat)
else
    [ "${1:-}" = --all ] && { all; shift; }
    base=${1:-}
    if [ "$shell$native" != truetrue ]; then
        if [ -z "$base" ] || [[ $base =~ ^0+$ ]] || ! files=$(git -C "$REPO" diff --name-only --no-renames "$base...HEAD" 2>/dev/null); then
            all
            files=""
        fi
    fi
fi


while IFS= read -r f; do
    [ -n "$f" ] || continue
    case $f in
        THIRD_PARTY_NOTICES.md | LICENSE | CHANGELOG.md) shell=true ;;
        *.md | docs/* | images/* | specs/* | .github/ISSUE_TEMPLATE/*) ;;
        firmware/* | tests/native/*) native=true shell=true ;;
        tests/*_test.sh)
            case $(test_group "$REPO/tests" "${f#tests/}") in
                native) native=true ;;
                shell) shell=true ;;
                lint) ;;
                *) all ;; # unknown (new, unlisted test): local_check fails it; run everything
            esac
            ;;
        tools/lib/* | tools/build/* | tools/ci/*) all ;; # shared by every group
        kit/* | tools/release/*) shell=true ;;
        tools/*.sh) shell=true native=true ;;
        *) all ;;
    esac
done <<<"$files"

echo "shell=$shell"
echo "native=$native"
