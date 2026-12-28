#!/usr/bin/env bash
# Prints a part of the window suite that no Mac has yet in this run on GitHub, or
# nothing when there is none.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

for pause in 5 20 60 0; do
    names="$(gh api --paginate "repos/$GITHUB_REPOSITORY/actions/runs/$GITHUB_RUN_ID/artifacts?per_page=100" \
        --jq '.artifacts[].name')" && break
    ((pause)) || { echo "error: GitHub did not list the run's artifacts" >&2; exit 1; }
    sleep "$pause"
done
python3 "$HERE/gui_parts.py" next --system mac --parts "$WINDOW_PARTS" --attempt "$GITHUB_RUN_ATTEMPT" <<<"$names"
