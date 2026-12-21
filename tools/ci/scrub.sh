#!/usr/bin/env bash
# scrub.sh -- publication gate: nothing from the maintainers' private setup, and no binaries or keys, in the tree or
# in the history this project added on top of upstream akam-fw.
#
#   tools/ci/scrub.sh            check the tracked tree (fast; part of local_check.sh lint)
#   tools/ci/scrub.sh --history  also check every commit in SCRUB_BASE..SCRUB_HEAD: added lines, messages, identities,
#                                blobs
#
#   --require-terms              fail (exit 2) when no private term list is available (CI on pushes)
#
# The words and numbers to look for (the maintainers' hosts, addresses, names) are private and never in this
# repository: publishing the list would publish what it protects. They are read, one case-insensitive extended regex
# per line (# comments), from the SCRUB_PATTERNS variable (the CI secret of the same name), else from
# SCRUB_PATTERNS_FILE, else from ${XDG_CONFIG_HOME:-~/.config}/openlsc/scrub-patterns. Without a list only the generic
# checks run: binaries, private keys and commit identities. Never print the list.
#
# SCRUB_BASE defaults to the upstream akam-fw 0.1.0 release commit (3f9debd): the history before it is the
# upstream project's, already public. SCRUB_HEAD defaults to HEAD. On a pull request CI sets it to the pull request's
# own head: HEAD there is the merge commit GitHub makes only for the test run (refs/pull/N/merge), which never lands
# and carries the opener's account address as its identity. Allowed exceptions live in tools/ci/scrub_allow.txt ("path-glob<TAB>regex": a hit
# in a file matching path-glob whose line matches regex is accepted). Exit 0 clean, 1 findings, 2 usage.
set -uo pipefail

ROOT=$(git rev-parse --show-toplevel 2>/dev/null) || { echo "scrub: not in a git work tree" >&2; exit 2; }
cd "$ROOT" || exit 2
BASE=${SCRUB_BASE:-3f9debd}
HEAD_REF=${SCRUB_HEAD:-HEAD}
ALLOW=${SCRUB_ALLOW:-tools/ci/scrub_allow.txt}
HISTORY=0
REQUIRE=0
for arg in "$@"; do
    case "$arg" in
        --history) HISTORY=1 ;;
        --require-terms) REQUIRE=1 ;;
        *) echo "usage: $0 [--history] [--require-terms]" >&2; exit 2 ;;
    esac
done

# The private term list, joined into one regex. A pattern that can never match stands in when there is none.
terms=${SCRUB_PATTERNS:-}
if [ -z "$terms" ]; then
    tf=${SCRUB_PATTERNS_FILE:-${XDG_CONFIG_HOME:-$HOME/.config}/openlsc/scrub-patterns}
    [ -r "$tf" ] && terms=$(cat "$tf")
fi
PATTERN=$(printf '%s\n' "$terms" | grep -v -E '^[[:space:]]*(#|$)' | paste -s -d '|' -)
if [ -z "$PATTERN" ]; then
    [ "$REQUIRE" = 1 ] && { echo "scrub: no private term list (SCRUB_PATTERNS / SCRUB_PATTERNS_FILE)" >&2; exit 2; }
    echo "scrub: no private term list: checking binaries, keys and identities only"
    PATTERN='a^'
fi
# Identities allowed as commit author/committer in SCRUB_BASE..HEAD (regex on "Name <email>").
IDENTITIES='^(Jaroslav Stepanek <jaroslav@stepanek\.eu>|GitHub <noreply@github\.com>|.* <[0-9]+\+[A-Za-z0-9-]+@users\.noreply\.github\.com>)$'

fail=0
finding() { echo "scrub: $*"; fail=1; }

allowed() { # PATH LINE -> 0 when an allow rule matches
    [ -f "$ALLOW" ] || return 1
    local glob re
    while IFS=$'\t' read -r glob re; do
        case "$glob" in '' | '#'*) continue ;; esac
        # shellcheck disable=SC2053
        if [[ $1 == $glob ]] && printf '%s\n' "$2" | grep -qiE -- "$re"; then return 0; fi
    done <"$ALLOW"
    return 1
}

# --- tree -------------------------------------------------------------------------------------------------------
while IFS= read -r hit; do
    path=${hit%%:*}; rest=${hit#*:}; line=${rest#*:}
    allowed "$path" "$line" || finding "tree: $hit"
done < <(git grep -I -n -i -E -e "$PATTERN" -- . 2>/dev/null)

# binaries and secrets in the tree
while IFS= read -r f; do
    [ -f "$f" ] || continue
    magic=$(head -c 4 "$f" | od -An -tx1 | tr -d ' \n')
    case "$magic" in
        7f454c46) allowed "$f" ELF || finding "tree: ELF binary $f" ;;
        68737173) allowed "$f" squashfs || finding "tree: squashfs image $f" ;;
    esac
done < <(git ls-files)
while IFS= read -r hit; do
    allowed "${hit%%:*}" "${hit#*:}" || finding "tree: private key material: $hit"
done < <(git grep -I -n -E -e '-----BEGIN [A-Z ]*PRIVATE KEY-----' -- . 2>/dev/null)

# secret key files by name: an OpenLSC image key is 64 hex digits, which no content check tells from a public key
while IFS= read -r f; do
    allowed "$f" 'secret key file' || finding "tree: secret key file (by its name): $f"
done < <(git ls-files | grep -E '(\.key$|(^|/)kit-signing[^/]*$)' | grep -v '\.pub$')

# --- history ----------------------------------------------------------------------------------------------------
if [ "$HISTORY" = 1 ]; then
    git rev-parse -q --verify "$BASE^{commit}" >/dev/null || { echo "scrub: SCRUB_BASE $BASE not found" >&2; exit 2; }
    git rev-parse -q --verify "$HEAD_REF^{commit}" >/dev/null || { echo "scrub: SCRUB_HEAD $HEAD_REF not found" >&2; exit 2; }
    for c in $(git rev-list "$BASE".."$HEAD_REF"); do
        short=$(git rev-parse --short "$c")
        for identity in '%an <%ae>' '%cn <%ce>'; do
            # GitHub rebased PR #4 with the maintainer's account email. Only
            # that immutable committer is exempt. Still check the author.
            if [ "$identity" = '%cn <%ce>' ] && [ "$c" = 1fa1c59f31fe0724892d7dd82d46a466b53cd3b6 ]; then
                continue
            fi
            who=$(git log -1 --format="$identity" "$c")
            printf '%s\n' "$who" | grep -qE "$IDENTITIES" || finding "history $short: identity not allowed: $who"
        done
        # the message (identities in Co-Authored-By/Signed-off-by trailers of the allowed list are fine)
        while IFS= read -r l; do
            printf '%s\n' "$l" | grep -qE '^(Signed-off-by|Co-Authored-By): ' && continue
            finding "history $short: message: $l"
        done < <(git log -1 --format=%B "$c" | grep -i -E -e "$PATTERN")
        # added lines, per file
        cur=
        while IFS= read -r l; do
            case "$l" in
                '+++ b/'*) cur=${l#+++ b/}; continue ;;
                '+++ '*) cur=; continue ;;
                '+'*) ;;
                *) continue ;;
            esac
            printf '%s\n' "$l" | grep -qiE -e "$PATTERN" || continue
            allowed "$cur" "${l#+}" || finding "history $short: $cur: ${l#+}"
        done < <(git show --format= --no-renames -U0 "$c" 2>/dev/null)
    done
    # every blob the range introduced: binaries and private keys
    git rev-list --objects "$BASE".."$HEAD_REF" | while read -r obj path; do
        [ -n "$path" ] || continue
        [ "$(git cat-file -t "$obj")" = blob ] || continue
        magic=$(git cat-file -p "$obj" | head -c 4 | od -An -tx1 | tr -d ' \n')
        case "$magic" in
            7f454c46) allowed "$path" ELF || echo "scrub: history: ELF binary $path ($obj)" ;;
            68737173) allowed "$path" squashfs || echo "scrub: history: squashfs image $path ($obj)" ;;
        esac
        if git cat-file -p "$obj" | grep -aqE -e '-----BEGIN [A-Z ]*PRIVATE KEY-----'; then
            allowed "$path" 'PRIVATE KEY' || echo "scrub: history: private key material in $path ($obj)"
        fi
    done | { grep . && exit 1 || exit 0; } || fail=1
fi

if [ "$fail" = 0 ]; then
    echo "scrub: clean ($([ "$HISTORY" = 1 ] && echo "tree + history $BASE..$HEAD_REF" || echo tree)$([ "$PATTERN" = 'a^' ] && echo ", no term list"))"
fi
exit "$fail"
