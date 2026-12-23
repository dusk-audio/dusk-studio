#!/usr/bin/env bash
# The first part of `scripts/regress.sh release`: every check GitHub ran on HEAD
# has finished and none failed, the three required ones among them.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/regress/common.sh
source "${REPO_ROOT}/scripts/regress/common.sh"
REGRESS_PLATFORM=github
REPO_SLUG="${DUSK_REGRESS_REPO:-dusk-audio/dusk-studio}"
REQUIRED=("Build + tests (GCC Release, Ubuntu 22.04, amd64)"
    "Build + tests (clang Release, macOS arm64)"
    "Catch2 tests (MSVC x64 Release, Windows)")
regress_require gh git
cd "$REPO_ROOT"

leg_clean_tree() {
    [[ -z "$(git status --porcelain)" ]] || { git status --short; echo "error: GitHub tested the commit, not these changes" >&2; return 1; }
}

leg_checks() {
    local rows name missing=0
    rows="$(gh api --paginate "repos/${REPO_SLUG}/commits/$(git rev-parse HEAD)/check-runs?per_page=100" \
        --jq '.check_runs[] | [.name, .status, .conclusion // "none"] | @tsv')" || return 1
    for name in "${REQUIRED[@]}"; do
        awk -F'\t' -v name="$name" '$1 == name && $3 == "success" { found = 1 } END { exit !found }' <<<"$rows" \
            || { echo "error: not green on GitHub: $name" >&2; missing=1; }
    done
    awk -F'\t' '$2 != "completed" || $3 !~ /^(success|skipped|neutral)$/ { print "error: " $1 ": " $2 ", " $3; bad = 1 }
        END { print NR " checks"; exit bad }' <<<"$rows" || missing=1
    return "$missing"
}

echo "Dusk Studio regression - GitHub's checks of $(git rev-parse --short HEAD)"
regress_leg clean-tree leg_clean_tree
regress_leg checks leg_checks
regress_summary "regress github"
