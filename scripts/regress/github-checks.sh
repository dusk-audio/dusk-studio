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

leg_clean_tree() {
    [[ -z "$(git status --porcelain)" ]] || { git status --short; echo "error: GitHub tested the commit, not these changes" >&2; return 1; }
}

leg_checks() {
    local rows statuses name missing=0 commit
    commit="repos/${REPO_SLUG}/commits/$(git rev-parse HEAD)"
    rows="$(gh api --paginate "${commit}/check-runs?per_page=100" \
        --jq '.check_runs[] | [.name, .status, .conclusion // "none"] | @tsv')" || return 1
    # The macOS check is a commit status: scripts/regress.sh mac --report sends it.
    statuses="$(gh api "${commit}/status?per_page=100" --jq '.statuses[] | [.context, "completed", .state] | @tsv')" || return 1
    rows+="${statuses:+$'\n'}${statuses}"
    for name in "${REGRESS_REQUIRED_CHECKS[@]}"; do
        awk -F'\t' -v name="$name" '$1 == name && $3 == "success" { found = 1 } END { exit !found }' <<<"$rows" \
            || { echo "error: not green on GitHub: $name" >&2; missing=1; }
    done
    awk -F'\t' '$2 != "completed" || $3 !~ /^(success|skipped|neutral)$/ { print "error: " $1 ": " $2 ", " $3; bad = 1 }
        END { print NR " checks"; exit bad }' <<<"$rows" || missing=1
    return "$missing"
}

# What passed only on a second try is green there, and shows as a warning here.
leg_steady() {
    local ids id
    ids="$(gh api --paginate "repos/${REPO_SLUG}/commits/$(git rev-parse HEAD)/check-runs?per_page=100" \
        --jq '.check_runs[] | select(.output.annotations_count > 0) | .id')" || return 1
    gh api "repos/${REPO_SLUG}/commits/$(git rev-parse HEAD)/status?per_page=100" \
        --jq '.statuses[].description // "" | select(test("second try")) | "warn: " + .' || return 1
    for id in $ids; do
        gh api --paginate "repos/${REPO_SLUG}/check-runs/${id}/annotations" \
            --jq '.[].message | select(test("^(unsteady|started twice) on ")) | "warn: " + .' || return 1
    done
}

echo "Dusk Studio regression - GitHub's checks of $(git rev-parse --short HEAD)"
regress_leg clean-tree leg_clean_tree
regress_leg checks leg_checks
regress_leg steady leg_steady
regress_summary "regress github"
