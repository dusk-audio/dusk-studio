#!/usr/bin/env bash
# The first part of `scripts/regress.sh release`: every check GitHub ran on HEAD
# has finished and none failed, and every check a merge needs is there.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/regress/common.sh
source "${REPO_ROOT}/scripts/regress/common.sh"
REGRESS_PLATFORM=github
REPO_SLUG="${DUSK_REGRESS_REPO:-dusk-audio/dusk-studio}"
regress_require gh git
cd "$REPO_ROOT"
HEAD_SHA="$(git rev-parse HEAD)"
COMMIT="repos/${REPO_SLUG}/commits/${HEAD_SHA}"
MAC_DESCRIPTION=""

leg_clean_tree() {
    local dirty
    dirty="$(git status --porcelain)" || return 1
    [[ -z "$dirty" ]] || { git status --short; echo "error: GitHub tested the commit, not these changes" >&2; return 1; }
}

leg_checks() {
    local rows statuses name missing=0
    rows="$(gh api --paginate "${COMMIT}/check-runs?per_page=100" \
        --jq '.check_runs[] | [.name, .status, .conclusion // "none", .app.slug // ""] | @tsv')" || return 1
    # The macOS check is a commit status: scripts/regress.sh mac --report sends it.
    statuses="$(gh api --paginate "${COMMIT}/status?per_page=100" \
        --jq '.statuses[] | [.context, "completed", .state, .description // ""] | @tsv')" || return 1
    for name in "${REGRESS_REQUIRED_CHECKS[@]}"; do
        if [[ "$name" == *macOS* ]]; then
            MAC_DESCRIPTION="$(awk -F'\t' -v name="$name" '
                $1 == name && $3 == "success" { print $4; found = 1 }
                END { exit !found }' <<<"$statuses")" && continue
        else
            awk -F'\t' -v name="$name" '
                $1 == name && $3 == "success" && $4 == "github-actions" { found = 1 }
                END { exit !found }' <<<"$rows" && continue
        fi
        echo "error: not green on GitHub: $name" >&2
        missing=1
    done
    rows+="${statuses:+$'\n'}${statuses}"
    awk -F'\t' '$2 != "completed" || $3 !~ /^(success|skipped|neutral)$/ { print "error: " $1 ": " $2 ", " $3; bad = 1 }
        END { print NR " checks"; exit bad }' <<<"$rows" || missing=1
    return "$missing"
}

# What passed only on a second try is green there, and shows as a warning here.
leg_steady() {
    local ids id tree saved tested run counts
    ids="$(gh api --paginate "${COMMIT}/check-runs?per_page=100" \
        --jq '.check_runs[] | select(.output.annotations_count > 0) | .id')" || return 1
    if [[ "$MAC_DESCRIPTION" == *"second try"* && "$MAC_DESCRIPTION" != *": 0 on second try, 0 restarts;"* ]]; then
        echo "warn: $MAC_DESCRIPTION"
        tree="$(git rev-parse "${HEAD_SHA}^{tree}")" || return 1
        saved="${XDG_CACHE_HOME:-$HOME/.cache}/dusk-regress/mac-passed.d/$tree"
        if [[ -f "$saved" ]] && read -r tested run counts <"$saved" && [[ "$MAC_DESCRIPTION" == "Mac $run: $counts;"* ]]; then
            sed -n '2,$s/^/warn: /p' "$saved" || return 1
        else
            echo "warn: the Mac run details are not available here"
        fi
    fi
    for id in $ids; do
        gh api --paginate "repos/${REPO_SLUG}/check-runs/${id}/annotations" \
            --jq '.[].message | select(test("^(unsteady|started twice) on ")) | "warn: " + .' || return 1
    done
    [[ "$(git rev-parse HEAD)" == "$HEAD_SHA" ]] || { echo "error: HEAD changed while reading GitHub's checks" >&2; return 1; }
}

echo "Dusk Studio regression - GitHub's checks of ${HEAD_SHA:0:12}"
regress_leg clean-tree leg_clean_tree
regress_leg checks leg_checks
regress_leg_soft steady leg_steady
regress_summary "regress github"
