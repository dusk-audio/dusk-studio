#!/usr/bin/env bash

set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "usage: $0 <source-root> <python>" >&2
    exit 2
fi

SOURCE_ROOT="$1"
PYTHON="$2"
bash -n "$SOURCE_ROOT/scripts/run-selftest-xvfb.sh"
SCRATCH=$(mktemp -d "${TMPDIR:-/tmp}/duskstudio-release-mechanics.XXXXXX")
trap 'rm -rf "$SCRATCH"' EXIT

"$PYTHON" "$SOURCE_ROOT/tests/release_artifacts.py" "$SOURCE_ROOT"

# The canonical helper must remain usable by dev.sh on macOS, where neither
# Xvfb nor GNU timeout ships. Simulate Darwin and require the direct path to
# carry the self-test flag to the selected binary.
DARWIN_BIN="$SCRATCH/darwin-bin"
mkdir -p "$DARWIN_BIN"
printf '%s\n' '#!/usr/bin/env bash' 'printf Darwin' > "$DARWIN_BIN/uname"
# Expand the fixture variable when the generated stub runs, not while writing it.
# shellcheck disable=SC2016
printf '%s\n' \
    '#!/usr/bin/env bash' \
    '[[ "${DUSKSTUDIO_RUN_SELFTEST:-}" == 1 ]]' \
    > "$DARWIN_BIN/selftest"
chmod +x "$DARWIN_BIN/uname" "$DARWIN_BIN/selftest"
PATH="$DARWIN_BIN:$PATH" \
    "$SOURCE_ROOT/scripts/run-selftest-xvfb.sh" "$DARWIN_BIN/selftest"

# A changelog mention is not a release heading. Refuse it before any metadata
# can be touched, and make the diagnostic identify the exact required form.
FIXTURE_BAD_HEADING="$SCRATCH/repo-bad-heading"
mkdir -p "$FIXTURE_BAD_HEADING/scripts"
cp "$SOURCE_ROOT/scripts/bump-version.sh" \
    "$FIXTURE_BAD_HEADING/scripts/bump-version.sh"
printf '0.0.0\n' > "$FIXTURE_BAD_HEADING/VERSION"
printf 'Notes mention ## [9.9.9] but this is not a heading.\n' \
    > "$FIXTURE_BAD_HEADING/CHANGELOG.md"
BAD_HEADING_ERROR="$SCRATCH/bad-heading-error.txt"
if (cd "$FIXTURE_BAD_HEADING" \
    && bash scripts/bump-version.sh 9.9.9 test \
        >/dev/null 2>"$BAD_HEADING_ERROR"); then
    echo "FAIL: a changelog mention must not satisfy the release heading gate" >&2
    exit 1
fi
if ! grep -qF "no exact '## [9.9.9] - Unreleased' heading" \
    "$BAD_HEADING_ERROR"; then
    echo "FAIL: malformed changelog heading reported the wrong failure" >&2
    cat "$BAD_HEADING_ERROR" >&2
    exit 1
fi
if [[ "$(cat "$FIXTURE_BAD_HEADING/VERSION")" != "0.0.0" ]]; then
    echo "FAIL: a bad changelog heading must leave VERSION untouched" >&2
    exit 1
fi

FIXTURE="$SCRATCH/repo"
mkdir -p "$FIXTURE/scripts" "$FIXTURE/packaging"
cp "$SOURCE_ROOT/scripts/bump-version.sh" "$FIXTURE/scripts/bump-version.sh"
printf '0.0.0\n' > "$FIXTURE/VERSION"
printf '## [9.9.9] - Unreleased\n' > "$FIXTURE/CHANGELOG.md"
printf '%s\n' \
    '<?xml version="1.0" encoding="UTF-8"?>' \
    '<component>' \
    '  <releases>' \
    '    <!-- scripts/bump-version.sh prepends new <release> entries here. -->' \
    '    <release version="0.0.0" date="2026-01-01">' \
    '      <description>' \
    '        <p>Decoy quoting the anchor:</p>' \
    '        <!-- scripts/bump-version.sh prepends new <release> entries here. -->' \
    '      </description>' \
    '    </release>' \
    '  </releases>' \
    '</component>' \
    > "$FIXTURE/packaging/DuskStudio.appdata.xml"
# Keep the fixture's Markdown backticks literal.
# shellcheck disable=SC2016
printf '%s\n' \
    '<!-- summary-start -->' \
    'stale summary that must not survive the bump' \
    '<!-- summary-end -->' \
    '' \
    '### Downloads' \
    '' \
    '- **Linux** (`.tar.xz`): unsigned.' \
    '' \
    '    VERSION=0.0.1   # this release' \
    > "$FIXTURE/packaging/RELEASE-NOTES.md"

NO_NOTES_ERROR="$SCRATCH/no-notes-error.txt"
cp "$FIXTURE/packaging/RELEASE-NOTES.md" "$SCRATCH/notes-before.md"
cp "$FIXTURE/packaging/DuskStudio.appdata.xml" "$SCRATCH/appdata-before.xml"
if (cd "$FIXTURE" && bash scripts/bump-version.sh 9.9.9 >/dev/null 2>"$NO_NOTES_ERROR"); then
    echo "FAIL: omitting release notes must be rejected" >&2
    exit 1
fi
if ! grep -qF 'explicit release notes are required' "$NO_NOTES_ERROR" \
    || [[ "$(cat "$FIXTURE/VERSION")" != "0.0.0" ]] \
    || ! cmp -s "$FIXTURE/packaging/RELEASE-NOTES.md" "$SCRATCH/notes-before.md" \
    || ! cmp -s "$FIXTURE/packaging/DuskStudio.appdata.xml" "$SCRATCH/appdata-before.xml"; then
    echo "FAIL: omitted notes must leave release metadata untouched" >&2
    exit 1
fi

WHITESPACE_ERROR="$SCRATCH/whitespace-notes-error.txt"
if (cd "$FIXTURE" \
    && bash scripts/bump-version.sh 9.9.9 '' \
        >/dev/null 2>"$WHITESPACE_ERROR"); then
    echo "FAIL: an explicitly empty release summary must be rejected" >&2
    exit 1
fi
if ! grep -qF 'release notes must contain visible text' \
    "$WHITESPACE_ERROR"; then
    echo "FAIL: an empty release summary reported the wrong failure" >&2
    cat "$WHITESPACE_ERROR" >&2
    exit 1
fi
if (cd "$FIXTURE" \
    && bash scripts/bump-version.sh 9.9.9 '   ' \
        >/dev/null 2>"$WHITESPACE_ERROR"); then
    echo "FAIL: whitespace-only release notes must be rejected" >&2
    exit 1
fi
if ! grep -qF 'release notes must contain visible text' \
    "$WHITESPACE_ERROR"; then
    echo "FAIL: whitespace-only release notes reported the wrong failure" >&2
    cat "$WHITESPACE_ERROR" >&2
    exit 1
fi
if [[ "$(cat "$FIXTURE/VERSION")" != "0.0.0" ]]; then
    echo "FAIL: whitespace-only release notes must leave VERSION untouched" >&2
    exit 1
fi
if (cd "$FIXTURE" \
    && bash scripts/bump-version.sh 9.9.9 '<!-- TODO: write summary -->' \
        >/dev/null 2>"$WHITESPACE_ERROR"); then
    echo "FAIL: comment-only release notes must be rejected before publishing" >&2
    exit 1
fi
if ! grep -qF 'release notes must contain visible text' "$WHITESPACE_ERROR"; then
    echo "FAIL: comment-only release notes reported the wrong failure" >&2
    cat "$WHITESPACE_ERROR" >&2
    exit 1
fi

# An anchor quoted inside a nested release description is a decoy, not the
# direct child insertion point. A file containing only that decoy must abort
# before any metadata lands.
FIXTURE_NESTED="$SCRATCH/repo-nested-anchor"
mkdir -p "$FIXTURE_NESTED/scripts" "$FIXTURE_NESTED/packaging"
cp "$SOURCE_ROOT/scripts/bump-version.sh" "$FIXTURE_NESTED/scripts/bump-version.sh"
printf '0.0.0\n' > "$FIXTURE_NESTED/VERSION"
printf '## [9.9.9] - Unreleased\n' > "$FIXTURE_NESTED/CHANGELOG.md"
printf '%s\n' \
    '<?xml version="1.0" encoding="UTF-8"?>' \
    '<component>' \
    '  <releases>' \
    '    <release version="0.0.0" date="2026-01-01">' \
    '      <description>' \
    '        <!-- scripts/bump-version.sh prepends new <release> entries here. -->' \
    '      </description>' \
    '    </release>' \
    '  </releases>' \
    '</component>' \
    > "$FIXTURE_NESTED/packaging/DuskStudio.appdata.xml"
printf '%s\n' \
    '<!-- summary-start -->' \
    'nested-anchor summary' \
    '<!-- summary-end -->' \
    > "$FIXTURE_NESTED/packaging/RELEASE-NOTES.md"
NESTED_ERROR="$SCRATCH/nested-anchor-error.txt"
if (cd "$FIXTURE_NESTED" \
    && bash scripts/bump-version.sh 9.9.9 test \
        >/dev/null 2>"$NESTED_ERROR"); then
    echo "FAIL: a nested AppStream anchor must not accept the release" >&2
    exit 1
fi
if ! grep -qF 'must contain exactly one direct release anchor' "$NESTED_ERROR"; then
    echo "FAIL: nested AppStream anchor reported the wrong failure" >&2
    cat "$NESTED_ERROR" >&2
    exit 1
fi
if [[ "$(cat "$FIXTURE_NESTED/VERSION")" != "0.0.0" ]] \
    || ! grep -qF 'nested-anchor summary' \
        "$FIXTURE_NESTED/packaging/RELEASE-NOTES.md" \
    || grep -q 'version="9.9.9"' \
        "$FIXTURE_NESTED/packaging/DuskStudio.appdata.xml"; then
    echo "FAIL: rejected nested anchor must leave all metadata untouched" >&2
    exit 1
fi

# Fail the third application move, after notes and AppStream have landed, and
# require the rollback to restore all three original files byte-for-byte.
FIXTURE_ROLLBACK="$SCRATCH/repo-rollback"
cp -R "$FIXTURE" "$FIXTURE_ROLLBACK"
chmod 640 "$FIXTURE_ROLLBACK/VERSION"
chmod 600 "$FIXTURE_ROLLBACK/packaging/RELEASE-NOTES.md"
chmod 620 "$FIXTURE_ROLLBACK/packaging/DuskStudio.appdata.xml"
ROLLBACK_EXPECTED="$SCRATCH/rollback-expected"
mkdir -p "$ROLLBACK_EXPECTED"
cp "$FIXTURE_ROLLBACK/VERSION" "$ROLLBACK_EXPECTED/VERSION"
cp "$FIXTURE_ROLLBACK/packaging/RELEASE-NOTES.md" \
    "$ROLLBACK_EXPECTED/RELEASE-NOTES.md"
cp "$FIXTURE_ROLLBACK/packaging/DuskStudio.appdata.xml" \
    "$ROLLBACK_EXPECTED/DuskStudio.appdata.xml"
MV_SHIM="$SCRATCH/mv-shim"
mkdir -p "$MV_SHIM"
# Expand these variables when the generated mv shim runs.
# shellcheck disable=SC2016
printf '%s\n' \
    '#!/usr/bin/env bash' \
    'count=0' \
    '[[ -f "$DUSK_MV_COUNT" ]] && read -r count < "$DUSK_MV_COUNT"' \
    'count=$((count + 1))' \
    'printf "%s\n" "$count" > "$DUSK_MV_COUNT"' \
    'if [[ "$count" == "$DUSK_MV_FAIL_AT" ]]; then exit 73; fi' \
    'if [[ "$count" == "${DUSK_MV_SIGNAL_AT:-}" ]]; then' \
    '    "$DUSK_REAL_MV" "$@"' \
    '    kill -TERM "$PPID"' \
    '    exit 0' \
    'fi' \
    'exec "$DUSK_REAL_MV" "$@"' \
    > "$MV_SHIM/mv"
chmod +x "$MV_SHIM/mv"
ROLLBACK_ERROR="$SCRATCH/rollback-error.txt"
REAL_MV="$(command -v mv)"
if (cd "$FIXTURE_ROLLBACK" \
    && PATH="$MV_SHIM:$PATH" \
       DUSK_REAL_MV="$REAL_MV" \
       DUSK_MV_COUNT="$SCRATCH/mv-count" \
       DUSK_MV_FAIL_AT=3 \
       bash scripts/bump-version.sh 9.9.9 rollback \
        >/dev/null 2>"$ROLLBACK_ERROR"); then
    echo "FAIL: injected VERSION application failure must abort" >&2
    exit 1
fi
if ! grep -qF 'release metadata application failed; restoring originals' \
    "$ROLLBACK_ERROR"; then
    echo "FAIL: injected application failure did not enter rollback" >&2
    cat "$ROLLBACK_ERROR" >&2
    exit 1
fi
if [[ "$(cat "$SCRATCH/mv-count")" != 3 ]]; then
    echo "FAIL: rollback fixture did not fail on the third metadata move" >&2
    exit 1
fi
cmp "$ROLLBACK_EXPECTED/VERSION" "$FIXTURE_ROLLBACK/VERSION"
cmp "$ROLLBACK_EXPECTED/RELEASE-NOTES.md" \
    "$FIXTURE_ROLLBACK/packaging/RELEASE-NOTES.md"
cmp "$ROLLBACK_EXPECTED/DuskStudio.appdata.xml" \
    "$FIXTURE_ROLLBACK/packaging/DuskStudio.appdata.xml"
"$PYTHON" - "$FIXTURE_ROLLBACK" <<'PY'
import os
import stat
import sys

root = sys.argv[1]
expected = {
    "VERSION": 0o640,
    "packaging/RELEASE-NOTES.md": 0o600,
    "packaging/DuskStudio.appdata.xml": 0o620,
}
for relative, mode in expected.items():
    actual = stat.S_IMODE(os.stat(os.path.join(root, relative)).st_mode)
    if actual != mode:
        raise SystemExit(f"FAIL: rollback changed {relative} mode to {actual:o}")
PY
if find "$FIXTURE_ROLLBACK" -type f \
    \( -name '*.tmp' -o -name '*.rollback.*' \) -print -quit | grep -q .; then
    echo "FAIL: successful rollback left transaction files behind" >&2
    exit 1
fi

# The release body always has a static Downloads section, so byte length alone
# cannot prove that bump-version.sh populated the summary slot. Exercise the
# verifier with a fake gh response while keeping the complete asset set valid.
VERIFIER_BIN="$SCRATCH/verifier-bin"
mkdir -p "$VERIFIER_BIN"
cat > "$VERIFIER_BIN/gh" <<'SH'
#!/usr/bin/env bash
set -euo pipefail
if [[ -n "${FAKE_GH_STDERR:-}" ]]; then
    printf '%s\n' "$FAKE_GH_STDERR" >&2
fi
if [[ -n "${FAKE_GH_FAIL_JSON:-}" \
    && " $* " == *" --json ${FAKE_GH_FAIL_JSON} "* ]]; then
    printf 'fake gh %s failure\n' "$FAKE_GH_FAIL_JSON" >&2
    exit 73
fi
case " $* " in
    *" --json body "*)
        printf '%s\n' "${FAKE_RELEASE_BODY-}"
        ;;
    *" --json assets "*)
        if [[ ${FAKE_RELEASE_ASSETS+x} == x ]]; then
            printf '%s\n' "$FAKE_RELEASE_ASSETS"
        else
            printf '%s\n' \
                'dusk-studio-9.9.9-Linux-x86_64.tar.xz' \
                'dusk-studio-9.9.9-Linux-aarch64.tar.xz' \
                'dusk-studio-9.9.9-macOS-arm64.dmg' \
                'dusk-studio-9.9.9-Windows-x64.msi' \
                'MANUAL.pdf' \
                'SHA256SUMS' \
                'SHA256SUMS.asc'
        fi
        ;;
    *)
        echo "unexpected fake gh invocation: $*" >&2
        exit 2
        ;;
esac
SH
chmod +x "$VERIFIER_BIN/gh"

PLACEHOLDER_BODY=$(printf '%s\n' \
    '<!-- summary-start -->' \
    '<!-- summary-end -->' \
    '' \
    '### Downloads')
COMMENT_ONLY_BODY=$(printf '%s\n' \
    '<!-- summary-start -->' \
    '<!-- TODO: write the release summary -->' \
    '<!-- summary-end -->' \
    '' \
    '### Downloads')
INVALID_BODY='### Downloads'
INVALID_ORDER_BODY=$(printf '%s\n' \
    '<!-- summary-end -->' \
    '<!-- summary-start -->' \
    'Release summary for 9.9.9.' \
    '' \
    '### Downloads')
DUPLICATE_START_BODY=$(printf '%s\n' \
    '<!-- summary-start -->' \
    'Release summary for 9.9.9.' \
    '<!-- summary-start -->' \
    '<!-- summary-end -->' \
    '' \
    '### Downloads')
LEADING_END_BODY=$(printf '%s\n' \
    '<!-- summary-end -->' \
    '<!-- summary-start -->' \
    'Release summary for 9.9.9.' \
    '<!-- summary-end -->' \
    '' \
    '### Downloads')
TRUNCATED_BODY=$(printf '%s\n' \
    '<!-- summary-start -->' \
    'Release summary for 9.9.9.' \
    '' \
    '### Downloads')
POPULATED_BODY=$(printf '%s\n' \
    '<!-- summary-start -->' \
    'Release summary for 9.9.9.' \
    '<!-- summary-end -->' \
    '' \
    '### Downloads')
MISSING_ASSETS=$(printf '%s\n' \
    'dusk-studio-9.9.9-Linux-x86_64.tar.xz' \
    'dusk-studio-9.9.9-Linux-aarch64.tar.xz' \
    'dusk-studio-9.9.9-macOS-arm64.dmg' \
    'dusk-studio-9.9.9-Windows-x64.msi' \
    'SHA256SUMS')
VERIFIER_OUTPUT="$SCRATCH/verifier-output.txt"
VERIFIER_ERROR="$SCRATCH/verifier-error.txt"
if PATH="$VERIFIER_BIN:$PATH" FAKE_GH_FAIL_JSON=assets \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: an asset API failure must abort verification" >&2
    exit 1
fi
if ! grep -qF 'cannot read release v9.9.9' "$VERIFIER_OUTPUT" \
    || ! grep -qF 'fake gh assets failure' "$VERIFIER_OUTPUT"; then
    echo "FAIL: asset API failure diagnostics were lost" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_GH_FAIL_JSON=body \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: a body API failure must abort verification" >&2
    exit 1
fi
if ! grep -qF 'cannot read release body for v9.9.9' "$VERIFIER_OUTPUT" \
    || ! grep -qF 'fake gh body failure' "$VERIFIER_OUTPUT"; then
    echo "FAIL: body API failure diagnostics were lost" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_ASSETS='' \
    FAKE_RELEASE_BODY="$POPULATED_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: a release with no assets must fail verification" >&2
    exit 1
fi
if ! grep -qE '^MISSING[[:space:]]+' "$VERIFIER_OUTPUT"; then
    echo "FAIL: an empty asset list reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_ASSETS="$MISSING_ASSETS" \
    FAKE_RELEASE_BODY="$POPULATED_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: a release missing one asset must fail verification" >&2
    exit 1
fi
if ! grep -qE '^MISSING[[:space:]].*MANUAL\.pdf$' "$VERIFIER_OUTPUT"; then
    echo "FAIL: a missing release asset reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY='' \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: an empty release body must fail verification" >&2
    exit 1
fi
if ! grep -qE '^EMPTY[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: empty release body reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$PLACEHOLDER_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: an empty release-summary slot must fail verification" >&2
    exit 1
fi
if ! grep -qE '^PLACEHOLDER[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: empty release-summary slot reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$COMMENT_ONLY_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: a comment-only release-summary slot must fail verification" >&2
    exit 1
fi
if ! grep -qE '^PLACEHOLDER[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: comment-only release summary reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$INVALID_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: missing release-summary markers must fail verification" >&2
    exit 1
fi
if ! grep -qE '^INVALID[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: missing release-summary markers reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$INVALID_ORDER_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: out-of-order release-summary markers must fail verification" >&2
    exit 1
fi
if ! grep -qE '^INVALID[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: out-of-order release-summary markers reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$DUPLICATE_START_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: duplicate release-summary start markers must fail verification" >&2
    exit 1
fi
if ! grep -qE '^INVALID[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: duplicate release-summary start markers reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$LEADING_END_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: duplicate release-summary end markers must fail verification" >&2
    exit 1
fi
if ! grep -qE '^INVALID[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: duplicate release-summary end markers reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$TRUNCATED_BODY" \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>&1; then
    echo "FAIL: a release-summary slot without an end marker must fail verification" >&2
    exit 1
fi
if ! grep -qE '^INVALID[[:space:]]+release body' "$VERIFIER_OUTPUT"; then
    echo "FAIL: truncated release-summary slot reported the wrong failure" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
PATH="$VERIFIER_BIN:$PATH" FAKE_RELEASE_BODY="$POPULATED_BODY" \
    FAKE_GH_STDERR='benign gh diagnostic' \
    bash "$SOURCE_ROOT/scripts/verify-release-assets.sh" v9.9.9 \
    >"$VERIFIER_OUTPUT" 2>"$VERIFIER_ERROR"
if ! grep -qF "summary populated" "$VERIFIER_OUTPUT"; then
    echo "FAIL: populated release summary was not accepted" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi
if grep -qF 'EXTRA' "$VERIFIER_OUTPUT"; then
    echo "FAIL: gh stderr must not be parsed as a release asset" >&2
    cat "$VERIFIER_OUTPUT" >&2
    exit 1
fi

# An interrupt after a metadata move must use the same rollback path instead
# of letting the EXIT cleanup discard the recovery copies.
FIXTURE_SIGNAL="$SCRATCH/repo-signal"
cp -R "$FIXTURE" "$FIXTURE_SIGNAL"
SIGNAL_ERROR="$SCRATCH/signal-error.txt"
if (cd "$FIXTURE_SIGNAL" \
    && PATH="$MV_SHIM:$PATH" \
       DUSK_REAL_MV="$REAL_MV" \
       DUSK_MV_COUNT="$SCRATCH/mv-count-signal" \
       DUSK_MV_FAIL_AT=0 \
       DUSK_MV_SIGNAL_AT=2 \
       bash scripts/bump-version.sh 9.9.9 interrupted \
        >/dev/null 2>"$SIGNAL_ERROR"); then
    echo "FAIL: an interrupt during metadata application must abort" >&2
    exit 1
fi
if ! grep -qF 'application interrupted by TERM; restoring originals' \
    "$SIGNAL_ERROR"; then
    echo "FAIL: interrupted application did not enter rollback" >&2
    cat "$SIGNAL_ERROR" >&2
    exit 1
fi
if [[ "$(cat "$SCRATCH/mv-count-signal")" != 2 ]]; then
    echo "FAIL: signal fixture did not interrupt after the second move" >&2
    exit 1
fi
cmp "$FIXTURE/VERSION" "$FIXTURE_SIGNAL/VERSION"
cmp "$FIXTURE/packaging/RELEASE-NOTES.md" \
    "$FIXTURE_SIGNAL/packaging/RELEASE-NOTES.md"
cmp "$FIXTURE/packaging/DuskStudio.appdata.xml" \
    "$FIXTURE_SIGNAL/packaging/DuskStudio.appdata.xml"
if find "$FIXTURE_SIGNAL" -type f \
    \( -name '*.tmp' -o -name '*.rollback.*' \) -print -quit | grep -q .; then
    echo "FAIL: interrupted rollback left transaction files behind" >&2
    exit 1
fi

# VERSION is staged before either metadata move. If that staging write fails,
# all originals must remain untouched and no rollback should be necessary.
FIXTURE_VERSION_STAGE="$SCRATCH/repo-version-stage"
cp -R "$FIXTURE" "$FIXTURE_VERSION_STAGE"
mkdir "$FIXTURE_VERSION_STAGE/VERSION.tmp"
if (cd "$FIXTURE_VERSION_STAGE" \
    && bash scripts/bump-version.sh 9.9.9 stage-failure \
        >/dev/null 2>&1); then
    echo "FAIL: an unwritable VERSION.tmp must abort" >&2
    exit 1
fi
cmp "$FIXTURE/VERSION" "$FIXTURE_VERSION_STAGE/VERSION"
cmp "$FIXTURE/packaging/RELEASE-NOTES.md" \
    "$FIXTURE_VERSION_STAGE/packaging/RELEASE-NOTES.md"
cmp "$FIXTURE/packaging/DuskStudio.appdata.xml" \
    "$FIXTURE_VERSION_STAGE/packaging/DuskStudio.appdata.xml"

NOTES='Gain & grit <hot> > cool ]]> "quoted" café — release'
RAW_NOTES="$NOTES <!-- internal release-note comment -->"
BUMP_OUTPUT="$SCRATCH/bump-output.txt"
(
    cd "$FIXTURE"
    bash scripts/bump-version.sh 9.9.9 "$RAW_NOTES" > "$BUMP_OUTPUT"
)

if command -v xmllint >/dev/null 2>&1; then
    xmllint --noout "$FIXTURE/packaging/DuskStudio.appdata.xml"

    # The abort path exists only when xmllint is present: a note carrying an
    # XML-illegal control character must fail the bump and leave both outputs
    # untouched.
    FIXTURE_BAD="$SCRATCH/repo-bad"
    mkdir -p "$FIXTURE_BAD/scripts" "$FIXTURE_BAD/packaging"
    cp "$SOURCE_ROOT/scripts/bump-version.sh" "$FIXTURE_BAD/scripts/bump-version.sh"
    printf '0.0.0\n' > "$FIXTURE_BAD/VERSION"
    printf '## [9.9.9] - Unreleased\n' > "$FIXTURE_BAD/CHANGELOG.md"
    printf '%s\n' \
        '<?xml version="1.0" encoding="UTF-8"?>' \
        '<component>' \
        '  <releases>' \
        '    <!-- scripts/bump-version.sh prepends new <release> entries here. -->' \
        '  </releases>' \
        '</component>' \
        > "$FIXTURE_BAD/packaging/DuskStudio.appdata.xml"
    printf '%s\n' \
        '<!-- summary-start -->' \
        'stale summary that must not survive the bump' \
        '<!-- summary-end -->' \
        > "$FIXTURE_BAD/packaging/RELEASE-NOTES.md"
    BAD_NOTES=$(printf 'bad\013note')
    if (cd "$FIXTURE_BAD" && bash scripts/bump-version.sh 9.9.9 "$BAD_NOTES" >/dev/null 2>&1); then
        echo "FAIL: control-character note must abort the bump" >&2
        exit 1
    fi
    if [[ "$(cat "$FIXTURE_BAD/VERSION")" != "0.0.0" ]]; then
        echo "FAIL: aborted bump must leave VERSION untouched" >&2
        exit 1
    fi
    if grep -q 'version="9.9.9"' "$FIXTURE_BAD/packaging/DuskStudio.appdata.xml"; then
        echo "FAIL: aborted bump must leave the appdata untouched" >&2
        exit 1
    fi
    if ! grep -q 'stale summary' "$FIXTURE_BAD/packaging/RELEASE-NOTES.md"; then
        echo "FAIL: aborted bump must leave the release notes untouched" >&2
        exit 1
    fi
fi

if [[ "$(cat "$FIXTURE/VERSION")" != "9.9.9" ]]; then
    echo "FAIL: bump-version.sh must write VERSION" >&2
    exit 1
fi

# Blank lines in the notes separate paragraphs: software centres show each <p>
# as one run of text, so every paragraph needs its own.
FIXTURE_PARAGRAPHS="$SCRATCH/repo-paragraphs"
mkdir -p "$FIXTURE_PARAGRAPHS/scripts" "$FIXTURE_PARAGRAPHS/packaging"
cp "$SOURCE_ROOT/scripts/bump-version.sh" "$FIXTURE_PARAGRAPHS/scripts/bump-version.sh"
printf '0.0.0\n' > "$FIXTURE_PARAGRAPHS/VERSION"
printf '## [9.9.9] - Unreleased\n' > "$FIXTURE_PARAGRAPHS/CHANGELOG.md"
printf '%s\n' \
    '<?xml version="1.0" encoding="UTF-8"?>' \
    '<component>' \
    '  <releases>' \
    '    <!-- scripts/bump-version.sh prepends new <release> entries here. -->' \
    '  </releases>' \
    '</component>' \
    > "$FIXTURE_PARAGRAPHS/packaging/DuskStudio.appdata.xml"
printf '%s\n' '<!-- summary-start -->' 'old' '<!-- summary-end -->' \
    > "$FIXTURE_PARAGRAPHS/packaging/RELEASE-NOTES.md"
PARAGRAPH_NOTES=$(printf 'First & <one>.\n\nSecond paragraph.\n \n\nThird paragraph.')
(cd "$FIXTURE_PARAGRAPHS" && bash scripts/bump-version.sh 9.9.9 "$PARAGRAPH_NOTES" >/dev/null)
"$PYTHON" - "$FIXTURE_PARAGRAPHS/packaging/DuskStudio.appdata.xml" <<'PY'
import sys
import xml.etree.ElementTree as ET

release = ET.parse(sys.argv[1]).getroot().find("./releases/release")
paragraphs = [p.text for p in release.findall("./description/p")]
assert paragraphs == ["First & <one>.", "Second paragraph.", "Third paragraph."], paragraphs
PY

# Missing release metadata must abort atomically instead of returning success
# after writing only VERSION.
FIXTURE_MISSING="$SCRATCH/repo-missing-appdata"
mkdir -p "$FIXTURE_MISSING/scripts" "$FIXTURE_MISSING/packaging"
cp "$SOURCE_ROOT/scripts/bump-version.sh" "$FIXTURE_MISSING/scripts/bump-version.sh"
printf '0.0.0\n' > "$FIXTURE_MISSING/VERSION"
printf '## [9.9.9] - Unreleased\n' > "$FIXTURE_MISSING/CHANGELOG.md"
printf '%s\n' \
    '<!-- summary-start -->' \
    'old summary' \
    '<!-- summary-end -->' \
    > "$FIXTURE_MISSING/packaging/RELEASE-NOTES.md"
MISSING_APPDATA_ERROR="$SCRATCH/missing-appdata-error.txt"
if (cd "$FIXTURE_MISSING" \
    && bash scripts/bump-version.sh 9.9.9 test \
        >/dev/null 2>"$MISSING_APPDATA_ERROR"); then
    echo "FAIL: missing AppStream metadata must abort the bump" >&2
    exit 1
fi
if ! grep -qF 'error: packaging/DuskStudio.appdata.xml not found' \
    "$MISSING_APPDATA_ERROR"; then
    echo "FAIL: missing AppStream metadata reported the wrong failure" >&2
    cat "$MISSING_APPDATA_ERROR" >&2
    exit 1
fi
if [[ "$(cat "$FIXTURE_MISSING/VERSION")" != "0.0.0" ]]; then
    echo "FAIL: a missing AppStream file must leave VERSION untouched" >&2
    exit 1
fi
if ! grep -q 'old summary' "$FIXTURE_MISSING/packaging/RELEASE-NOTES.md"; then
    echo "FAIL: an aborted bump must leave release notes untouched" >&2
    exit 1
fi

"$PYTHON" - "$FIXTURE/packaging/DuskStudio.appdata.xml" "$NOTES" "$SOURCE_ROOT" \
    "$FIXTURE/packaging/RELEASE-NOTES.md" "$BUMP_OUTPUT" <<'PY'
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

if not __debug__:
    raise SystemExit("refusing to run with assertions disabled")

appdata_path = Path(sys.argv[1])
expected_notes = sys.argv[2]
source_root = Path(sys.argv[3])
bumped_notes_path = Path(sys.argv[4])
bump_output_path = Path(sys.argv[5])

SUMMARY_START = "<!-- summary-start -->"
SUMMARY_END = "<!-- summary-end -->"

sfizz_tree = subprocess.run(
    ["git", "-C", str(source_root), "ls-tree", "HEAD", "external/dusk-fizz"],
    check=True,
    capture_output=True,
    text=True,
).stdout.strip()
sfizz_tree_entry = re.fullmatch(
    r"160000 commit ([0-9a-f]{40})\texternal/dusk-fizz", sfizz_tree
)
assert sfizz_tree_entry, "external/dusk-fizz must be a pinned git submodule"
sfizz_revision = sfizz_tree_entry.group(1)

licenses = (source_root / "LICENSES.txt").read_text(encoding="utf-8")
sfizz_header_revision = re.search(
    r"dusk-fizz \(SFZ.*?Version\s+:.*?submodule rev\s+([0-9a-f]{40})",
    licenses,
    re.DOTALL,
)
sfizz_license_revision = re.search(
    r"external/dusk-fizz/LICENSE,\s+submodule rev\s+([0-9a-f]{40})",
    licenses,
)
assert sfizz_header_revision and sfizz_license_revision, (
    "LICENSES.txt must record the dusk-fizz and sfizz license revisions"
)
recorded_sfizz_revisions = [
    sfizz_header_revision.group(1),
    sfizz_license_revision.group(1),
    *re.findall(
        r"\bsfizz(?:\s+submodule)?\s+rev\s+([0-9a-f]{40})", licenses
    ),
]
assert len(recorded_sfizz_revisions) == 15, (
    "LICENSES.txt sfizz revision inventory changed without updating the "
    "release contract"
)
assert set(recorded_sfizz_revisions) == {sfizz_revision}, (
    "LICENSES.txt sfizz revisions must match the external/dusk-fizz gitlink: "
    f"expected {sfizz_revision}, found {sorted(set(recorded_sfizz_revisions))}"
)


def summary_slot(text):
    before, start, rest = text.partition(SUMMARY_START)
    assert start, "release notes must carry the summary start marker"
    slot, end, after = rest.partition(SUMMARY_END)
    assert end, "release notes must carry the summary end marker"
    return before, slot.strip("\n"), after

root = ET.parse(appdata_path).getroot()
releases = root.findall("./releases/release")
assert len(releases) == 2, "expected the new entry plus the fixture's existing one"
release = releases[0]
assert release.get("version") == "9.9.9", "new entry must prepend, not append"
release_date = release.get("date")
assert release_date and re.fullmatch(r"[0-9]{4}-[0-9]{2}-[0-9]{2}", release_date)
assert releases[1].get("version") == "0.0.0"
paragraph = release.find("./description/p")
assert paragraph is not None
assert paragraph.text == expected_notes, (paragraph.text, expected_notes)

workflows = {
    "release.yml": "Dusk Studio release",
}
notes_marker = "--notes-file packaging/RELEASE-NOTES.md"
preflight_marker = "- name: Preflight - releases-repo token is valid (tag builds only)"
action_pins = {
    "actions/checkout": ("3d3c42e5aac5ba805825da76410c181273ba90b1", 7),
    "actions/upload-artifact": ("043fb46d1a93c77aae656e7c1c64a875d1fc6a0a", 5),
    "actions/download-artifact": ("3e5f45b2cfb9172054b4087a40e8e0b5a5461e7c", 4),
    "actions/cache": ("55cc8345863c7cc4c66a329aec7e433d2d1c52a9", 1),
}

# The release-day self-test must be isolated from the maintainer's live
# Wayland session and must fail closed if its private X server cannot start.
selftest_helper = (source_root / "scripts" / "run-selftest-xvfb.sh").read_text(
    encoding="utf-8"
)
for required in (
    "set -euo pipefail",
    '"$(uname -s)" == "Darwin"',
    "exec env DUSKSTUDIO_RUN_SELFTEST=1",
    "-displayfd",
    "-nolisten tcp",
    "trap cleanup EXIT",
    "trap 'exit 130' INT",
    "trap 'exit 143' TERM",
    "env -u WAYLAND_DISPLAY",
    'DISPLAY="$DISPLAY_NUM"',
    'DUSKSTUDIO_SELFTEST_TIMEOUT:-90s',
    'DUSKSTUDIO_SELFTEST_KILL_AFTER:-10s',
    'DUSKSTUDIO_XVFB_START_ATTEMPTS:-100',
    'timeout --kill-after="$SELFTEST_KILL_AFTER" "$SELFTEST_TIMEOUT"',
):
    assert required in selftest_helper, f"self-test helper lost safety guard: {required}"
assert "xvfb-run" not in selftest_helper, (
    "self-test helper must work on the maintainer host, which has Xvfb but no xvfb-run"
)
safe_selftest_callers = {
    "maintainer guide": source_root / "docs" / "MAINTAINER-GUIDE.md",
    "Linux build guide": source_root / "docs" / "BUILDING-LINUX.md",
    "developer helper": source_root / "scripts" / "dev.sh",
    "agent instructions": source_root / "CLAUDE.md",
}
for label, path in safe_selftest_callers.items():
    caller = path.read_text(encoding="utf-8")
    assert "scripts/run-selftest-xvfb.sh" in caller, (
        f"{label} must route self-tests through the private-Xvfb helper"
    )
    assert "DUSKSTUDIO_RUN_SELFTEST=1 ./build" not in caller, (
        f"{label} must not launch a self-test on the live display"
    )
maintainer_guide = safe_selftest_callers["maintainer guide"].read_text(encoding="utf-8")
release_workflow = (source_root / ".github" / "workflows" / "release.yml").read_text(
    encoding="utf-8"
)
donor_rev = (source_root / "DONOR_REV").read_text(encoding="utf-8").strip()
assert re.fullmatch(r"[0-9a-f]{40}", donor_rev), (
    "DONOR_REV must hold one full donor commit hash"
)
donor_workflows = set()
for workflow_path in (source_root / ".github" / "workflows").glob("*.yml"):
    workflow_text = workflow_path.read_text(encoding="utf-8")
    assert "DONOR_REV:" not in workflow_text and donor_rev not in workflow_text, (
        f"{workflow_path.name} must take the donor revision from DONOR_REV"
    )
    if "uses: ./.github/actions/clone-donor" in workflow_text:
        donor_workflows.add(workflow_path.name)
expected_donor_workflows = {
    "linux-build.yml",
    "linux-sanitizer.yml",
    "macos-build.yml",
    "raspberry-pi-build.yml",
    "release.yml",
    "windows-tests.yml",
}
assert donor_workflows == expected_donor_workflows, (
    "exactly the release and test workflows that consume donor source must "
    f"clone it through .github/actions/clone-donor: {sorted(donor_workflows)}"
)

# DAF is pinned like the donor: one commit in DAF_REV, read by the shared
# clone action, which every workflow uses without overriding it.
daf_rev = (source_root / "DAF_REV").read_text(encoding="utf-8").strip()
assert re.fullmatch(r"[0-9a-f]{40}", daf_rev), (
    "DAF_REV must hold one full DAF commit hash"
)
daf_action = (
    source_root / ".github" / "actions" / "clone-daf-stack" / "action.yml"
).read_text(encoding="utf-8")
for required in (
    "\"${GITHUB_WORKSPACE}/DAF_REV\"",
    "^[0-9a-f]{40}$",
    'git fetch --depth 1 origin "${rev}"',
    '[[ "$(git rev-parse HEAD)" == "${rev}" ]]',
    's/@DAF_REV@/${rev}/g',
):
    assert required in daf_action, f"clone-daf-stack lost its DAF_REV pin: {required}"
assert "inputs:" not in daf_action and not re.search(r"\bmain\b", daf_action), (
    "clone-daf-stack must take DAF from DAF_REV alone"
)
daf_use = "uses: ./.github/actions/clone-daf-stack"
daf_workflows = set()
for workflow_path in (source_root / ".github" / "workflows").glob("*.yml"):
    workflow_text = workflow_path.read_text(encoding="utf-8")
    assert "DAF_REV" not in workflow_text and daf_rev not in workflow_text, (
        f"{workflow_path.name} must take the DAF revision from DAF_REV"
    )
    assert "dusk-audio/DAF" not in workflow_text, (
        f"{workflow_path.name} must reach DAF only through clone-daf-stack"
    )
    assert not re.search(re.escape(daf_use) + r"\n\s*with:", workflow_text), (
        f"{workflow_path.name} must not pass clone-daf-stack a revision"
    )
    if daf_use in workflow_text:
        daf_workflows.add(workflow_path.name)
assert daf_workflows == expected_donor_workflows, (
    "exactly the release and test workflows that build the native UI must "
    f"clone DAF through .github/actions/clone-daf-stack: {sorted(daf_workflows)}"
)
licenses_text = (source_root / "LICENSES.txt").read_text(encoding="utf-8")
# CI runs this after clone-daf-stack has stamped the checked-out commit in.
assert re.search(
    r"Version  : dusk-audio/DAF rev (?:@DAF_REV@|" + daf_rev + r")(?![0-9a-f])", licenses_text
), "LICENSES.txt must name the DAF commit the clone action stamps in"
assert "DAF main" not in licenses_text, "LICENSES.txt must not say DAF comes from main"
cmake_text = (source_root / "CMakeLists.txt").read_text(encoding="utf-8")
assert 'file(READ "${CMAKE_CURRENT_SOURCE_DIR}/DAF_REV"' in cmake_text, (
    "configure must read DAF_REV"
)
assert "DAF_REV must hold one full 40-character commit hash" in cmake_text, (
    "configure must validate DAF_REV the way it validates DONOR_REV"
)
mac_runner = (source_root / "scripts" / "regress" / "mac.sh").read_text(encoding="utf-8")
assert "MAC_DAF_REV=\"$(tr -d '[:space:]' < DAF_REV)\"" in mac_runner, (
    "the Mac regression leg must build DAF at DAF_REV"
)
assert "pull" not in mac_runner.split("leg_daf() {", 1)[1].split("\n}\n", 1)[0], (
    "the Mac regression leg must not follow DAF main"
)
windows_update = (
    source_root / "scripts" / "regress" / "windows" / "source" / "update.cmd"
).read_text(encoding="utf-8")
assert "set /p DAF_REV=<DAF_REV" in windows_update and "origin main" not in windows_update, (
    "the Windows regression tree must check DAF out at DAF_REV"
)
for guide_name in ("BUILDING-LINUX.md", "BUILDING-WINDOWS.md", "MAINTAINER-GUIDE.md"):
    guide = (source_root / "docs" / guide_name).read_text(encoding="utf-8")
    assert daf_rev not in guide, f"{guide_name} must leave the DAF revision to DAF_REV"
    assert "DAF_REV" in guide, f"{guide_name} must check DAF out at DAF_REV"
    assert not re.search(r"git -C (\.\./)?DAF pull|DAF `main`", guide), (
        f"{guide_name} must not tell builders to follow DAF main"
    )

# The Linux and Raspberry Pi legs build against the Dusk-owned JUCE mirror by
# immutable tag; macOS and Windows clone upstream JUCE by branch and carry no
# pin. A partial bump would ship a Linux tarball built against a JUCE that
# LICENSES.txt does not name, so every pinned site and LICENSES.txt must agree.
juce_pinned_tag = re.search(
    r"^\s*JUCE_TAG:\s*(\S+)$", release_workflow, re.MULTILINE
)
juce_pinned_rev = re.search(
    r"^\s*JUCE_REV:\s*([0-9a-f]{40})$", release_workflow, re.MULTILINE
)
assert juce_pinned_tag and juce_pinned_rev, (
    "release.yml must pin JUCE_TAG and JUCE_REV"
)
juce_pins = {}
for workflow_path in (source_root / ".github" / "workflows").glob("*.yml"):
    workflow_text = workflow_path.read_text(encoding="utf-8")
    tags = re.findall(r"^\s*JUCE_TAG:\s*(\S+)$", workflow_text, re.MULTILINE)
    revs = re.findall(
        r"^\s*JUCE_REV:\s*([0-9a-f]{40})$", workflow_text, re.MULTILINE
    )
    if tags or revs:
        juce_pins[workflow_path.name] = (tags, revs)
expected_juce_workflows = {
    "linux-build.yml",
    "linux-sanitizer.yml",
    "raspberry-pi-build.yml",
    "release.yml",
}
assert set(juce_pins) == expected_juce_workflows, (
    "exactly the workflows that build against the Dusk-owned JUCE mirror must "
    f"pin JUCE_TAG / JUCE_REV: {sorted(juce_pins)}"
)
for workflow_name, (tags, revs) in sorted(juce_pins.items()):
    assert len(tags) == len(revs), (
        f"{workflow_name} must pin JUCE_TAG and JUCE_REV together: "
        f"{tags} vs {revs}"
    )
    assert set(tags) == {juce_pinned_tag.group(1)}, (
        f"JUCE_TAG drift in {workflow_name}: {tags} != "
        f"{juce_pinned_tag.group(1)}"
    )
    assert set(revs) == {juce_pinned_rev.group(1)}, (
        f"JUCE_REV drift in {workflow_name}: {revs} != "
        f"{juce_pinned_rev.group(1)}"
    )
recorded_juce = re.search(
    r"JUCE-wayland tag\s+([^\s,]+),\s+rev\s+([0-9a-f]{40})", licenses
)
assert recorded_juce, (
    "LICENSES.txt must record the pinned JUCE mirror tag and revision"
)
assert recorded_juce.group(1) == juce_pinned_tag.group(1), (
    f"LICENSES.txt names JUCE tag {recorded_juce.group(1)}, the workflows pin "
    f"{juce_pinned_tag.group(1)}"
)
assert recorded_juce.group(2) == juce_pinned_rev.group(1), (
    f"LICENSES.txt names JUCE rev {recorded_juce.group(2)}, the workflows pin "
    f"{juce_pinned_rev.group(1)}"
)

# AccessKit is built from the archive cmake/DuskAccessKit.cmake pins, with the
# Rust release in RUST_TOOLCHAIN. LICENSES.txt carries notices generated for
# exactly that pair, and every CI configure that requires LAME, which is every
# configure of the app or the tests, also requires AccessKit and runs after the
# pinned Rust is installed.
accesskit_cmake = (source_root / "cmake" / "DuskAccessKit.cmake").read_text(encoding="utf-8")
accesskit_pin = {
    name: re.search(rf'set\(DUSKSTUDIO_ACCESSKIT_{name} "([^"]+)"\)', accesskit_cmake)
    for name in ("VERSION", "COMMIT", "SHA256")
}
assert all(accesskit_pin.values()), "cmake/DuskAccessKit.cmake lost its pin"
accesskit_version, accesskit_commit, accesskit_sha = (
    accesskit_pin[name].group(1) for name in ("VERSION", "COMMIT", "SHA256")
)
rust_toolchain = (source_root / "RUST_TOOLCHAIN").read_text(encoding="utf-8").strip()
assert re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", rust_toolchain), (
    f"RUST_TOOLCHAIN must hold one Rust release, not {rust_toolchain!r}"
)
assert re.search(
    rf"accesskit-c {re.escape(accesskit_version)}, commit\s+{accesskit_commit}, "
    rf"source archive SHA-256\s+{accesskit_sha}",
    licenses,
), "LICENSES.txt must name the AccessKit version, commit and archive hash that are pinned"
assert f"built with Rust {rust_toolchain}" in licenses, (
    f"LICENSES.txt must name Rust {rust_toolchain}, the release in RUST_TOOLCHAIN"
)
assert "AccessKit crate inventory" in licenses and "End of the AccessKit notices." in licenses, (
    "LICENSES.txt lost the AccessKit notices block"
)
accesskit_notices = licenses.split("AccessKit crate inventory", 1)[1].split(
    "End of the AccessKit notices.", 1)[0]
assert f"library/Cargo.lock of Rust {rust_toolchain}." in accesskit_notices, (
    "the AccessKit notices in LICENSES.txt must be generated for RUST_TOOLCHAIN"
)
assert re.search(rf"^  accesskit-c {re.escape(accesskit_version)} ", accesskit_notices, re.M), (
    "the AccessKit notices in LICENSES.txt must be generated for the pinned accesskit-c"
)
for workflow_path in sorted((source_root / ".github" / "workflows").glob("*.yml")):
    workflow_text = workflow_path.read_text(encoding="utf-8")
    configures = workflow_text.count("-DDUSKSTUDIO_REQUIRE_LAME=ON")
    assert workflow_text.count("-DDUSKSTUDIO_WITH_ACCESSKIT=ON") == configures, (
        f"{workflow_path.name}: every app or test configure must pass "
        "-DDUSKSTUDIO_WITH_ACCESSKIT=ON"
    )
    if configures:
        assert "uses: ./.github/actions/rust-toolchain" in workflow_text, (
            f"{workflow_path.name} configures AccessKit without installing RUST_TOOLCHAIN"
        )

windows_pr_workflow = (
    source_root / ".github" / "workflows" / "windows-tests.yml"
).read_text(encoding="utf-8")
def windows_pr_step(name):
    step = re.search(
        rf"(?ms)^      - name: {re.escape(name)}\n(?P<body>.*?)(?=^      - |^  [a-z]|\Z)",
        windows_pr_workflow,
    )
    assert step, f"windows-tests.yml lost its step {name!r}"
    return step.group("body")


windows_pr_app = windows_pr_step("Build the app and the fixture plug-ins")
assert re.search(
    r'cmake --build build-tests --target DuskStudio "\$\{fixtures\[@\]\}"'
    r"(?: [A-Za-z0-9_-]+)* -j4",
    windows_pr_app,
), "Windows PR CI must compile the app and the fixture plug-ins"
assert "dusk-windows-software-opengl-probe" in windows_pr_app, \
    "Windows PR CI must compile the configured WGL probe"
assert "cmake --build build-tests --target dusk-studio-tests -j4" in windows_pr_step(
    "Build the test binary"
), "Windows PR CI must compile the test binary"

# The branch rules ask for one check per system by name. A required check that
# is skipped counts as passed, so the job of that name always runs and fails
# unless every job of its workflow succeeded and the window suite's parts add up.
for workflow_name, system, check_name in (
    ("linux-build.yml", "linux", "Build + tests (GCC Release, Ubuntu 22.04, amd64)"),
    ("macos-build.yml", "mac", "Build + tests (clang Release, macOS arm64)"),
    ("windows-tests.yml", "windows", "Catch2 tests (MSVC x64 Release, Windows)"),
):
    workflow_text = (
        source_root / ".github" / "workflows" / workflow_name
    ).read_text(encoding="utf-8")
    jobs = re.findall(r"^  ([a-z][a-z0-9-]*):$", workflow_text.split("\njobs:\n", 1)[1], re.MULTILINE)
    assert workflow_text.count(f"name: {check_name}\n") == 1, (
        f"{workflow_name} must have exactly one job named {check_name!r}"
    )
    verdict = workflow_text.split("\n  verdict:\n", 1)[1]
    assert f"    name: {check_name}\n" in verdict and "\n    if: always()\n" in verdict, (
        f"{workflow_name}: the job {check_name!r} must be the one that always runs"
    )
    needs = re.search(r"^    needs: \[([^\]]*)\]$", verdict, re.MULTILINE).group(1).split(", ")
    # A Mac that never comes must not hold up the check, so it counts the parts of
    # the window suite instead of the machines that were asked to help with them.
    apart = {"verdict", "juce-gate"} | ({"window"} if system == "mac" else set())
    assert sorted(needs) == sorted(set(jobs) - apart), (
        f"{workflow_name}: {check_name!r} must wait for every job, not {needs}"
    )
    assert "'all(.[]; .result == \"success\")'" in verdict, (
        f"{workflow_name}: {check_name!r} must fail unless every job succeeded"
    )
    assert f"gui_parts.py check --system {system} window-suite" in verdict, (
        f"{workflow_name}: {check_name!r} must count the window suite's parts"
    )
    assert "fail-fast: false" in workflow_text, f"{workflow_name}: one part must not end the others"
    if system != "mac":
        assert "/${{ strategy.job-total }}" in workflow_text, (
            f"{workflow_name}: every part of the window suite must run, out of as many as there are"
        )
        continue
    # One Mac alone has to get through the whole list.
    parts = int(re.search(r"^  WINDOW_PARTS: (\d+)$", workflow_text, re.MULTILINE).group(1))
    for job in ("app", "window"):
        body = re.search(rf"(?ms)^  {job}:\n(.*?)(?=^  [a-z#])", workflow_text).group(1)
        turns = len(re.findall(r"^      - (?:&|\*)window-part$", body, re.MULTILINE))
        assert turns == parts + 2, f"{workflow_name}: the {job} job has {turns} turns for {parts} parts"
    assert "window-suite --failed window-failed" in verdict, (
        f"{workflow_name}: {check_name!r} must name the cases of a part that failed"
    )
    claim = (source_root / ".github/actions/mac-window-part/action.yml").read_text(encoding="utf-8")
    claim = claim.split("    - name: Take it\n", 1)[1].split("    - name: Run it\n", 1)[0]
    assert "name: window-claim-mac-${{ github.run_attempt }}-" in claim and "overwrite" not in claim, (
        "a second claim of a window part must fail"
    )

assert re.search(
    r"(?m)^\s*run: cmake --build build --config Release -j4 -- -p:CL_MPCount=1\s*$",
    release_workflow,
), "Windows release app builds must bound MSBuild and compiler concurrency"
assert re.search(
    r"(?m)^\s*cmake --build build-tests --config Release --target dusk-studio-tests "
    r"-j4 -- -p:CL_MPCount=1\s*$",
    release_workflow,
), "Windows release test builds must bound MSBuild and compiler concurrency"

file_importer_tests = (
    "FileImporter: transient file locks retry but remain bounded",
    "FileImporter: 44.1k mono -> 48k session preserves length",
    "FileImporter: 44.1k -> 48k upsample fills the tail with audio, not a held sample",
    "FileImporter: 96k mono -> 48k session preserves length",
    "FileImporter: stereo -> mono sums L+R at 0.5 each",
    "FileImporter: mono -> stereo duplicates to L and R",
    "FileImporter: matching rate and channels copies the source verbatim",
    "FileImporter: a matching 32-bit source is not truncated to 24-bit",
)
for workflow_name in ("windows-tests.yml", "release.yml"):
    workflow_text = (
        source_root / ".github" / "workflows" / workflow_name
    ).read_text(encoding="utf-8")
    folded_workflow = re.sub(r"\\\n\s*", " ", workflow_text)
    assert not re.search(
        r"ctest[^\n]*(?:-E|--exclude-regex)[^\n]*FileImporter",
        folded_workflow,
    ), (
        f"{workflow_name} must not exclude the FileImporter suite"
    )
    for test_name in file_importer_tests:
        assert test_name in workflow_text, (
            f"{workflow_name} lost required FileImporter inventory: {test_name}"
        )

sanitizer_workflow = (
    source_root / ".github" / "workflows" / "linux-sanitizer.yml"
).read_text(encoding="utf-8")
asan_job_match = re.search(
    r"(?ms)^  asan-ubsan-tests:\n(?P<body>.*?)(?=^  [a-z0-9-]+:\n|\Z)",
    sanitizer_workflow,
)
assert asan_job_match, "linux-sanitizer.yml lost its asan-ubsan-tests job"
asan_job = asan_job_match.group("body")
intentional_leak_tests = (
    "NativeInsertSlot bumps its generation on every identity change",
    "AlsaAudioIODevice: wedged I/O thread leaks the device, never frees it",
)
for required in (
    "runs-on: ubuntu-26.04",
    "pkg-config --atleast-version=0.26.0 lilv-0",
    "DUSKSTUDIO_ENABLE_ASAN=ON",
    "ASAN_SYMBOLIZER_PATH: /usr/bin/llvm-symbolizer",
    "halt_on_error=1:abort_on_error=1:detect_leaks=1:symbolize=1",
    "halt_on_error=1:abort_on_error=1:print_stacktrace=1",
):
    assert required in asan_job, (
        f"linux-sanitizer.yml ASan/UBSan job lost coverage: {required}"
    )
intentional_leak_filter = f"'^({'|'.join(intentional_leak_tests)})$'"

def workflow_step(job, name):
    match = re.search(
        rf"(?ms)^      - name: {re.escape(name)}\n(?P<body>.*?)(?=^      - name: |\Z)",
        job,
    )
    assert match, f"linux-sanitizer.yml lost step: {name}"
    return match.group("body")

leak_enabled_step = workflow_step(
    asan_job, "Run suite with LeakSanitizer enabled"
)
assert f"-E {intentional_leak_filter}" in leak_enabled_step, (
    "LeakSanitizer-enabled CTest must exclude exactly the documented intentional leaks"
)
assert "detect_leaks=0" not in leak_enabled_step, (
    "LeakSanitizer-enabled CTest must not disable leak detection"
)

intentional_leak_step = workflow_step(
    asan_job, "Run the tests that leak by design under ASan + UBSan"
)
assert "detect_leaks=0" in intentional_leak_step, (
    "the intentional-leak rerun must disable LeakSanitizer"
)
assert f"-R {intentional_leak_filter}" in intentional_leak_step, (
    "the leak-disabled CTest must rerun exactly the documented intentional leaks"
)

# RealtimeSanitizer runs the app, the only binary that enters the audio
# callback: the self-test and the headless scenario suite, each failing on a
# report in the app's output.
rtsan_job_match = re.search(
    r"(?ms)^  rtsan-app:\n(?P<body>.*?)(?=^  [a-z0-9-]+:\n|\Z)",
    sanitizer_workflow,
)
assert rtsan_job_match, "linux-sanitizer.yml lost its rtsan-app job"
rtsan_job = rtsan_job_match.group("body")
for required in (
    "runs-on: ubuntu-26.04",
    "DUSKSTUDIO_ENABLE_RTSAN=ON",
    "halt_on_error=false",
):
    assert required in rtsan_job, f"linux-sanitizer.yml RTSan job lost: {required}"
assert "continue-on-error" not in rtsan_job, (
    "the RTSan job is a gate: a report outside tools/rtsan-suppressions.txt must fail it"
)
rtsan_options = re.search(r"^      RTSAN_OPTIONS: (.*)$", rtsan_job, re.MULTILINE)
assert rtsan_options and "suppressions=${{ github.workspace }}/tools/rtsan-suppressions.txt" in rtsan_options.group(1), (
    "the RTSan job's RTSAN_OPTIONS must name tools/rtsan-suppressions.txt"
)
# Every suppression sits under a comment naming the issue that removes it.
rtsan_suppressions = (
    source_root / "tools" / "rtsan-suppressions.txt"
).read_text(encoding="utf-8").splitlines()
for index, line in enumerate(rtsan_suppressions):
    if not line.strip() or line.lstrip().startswith("#"):
        continue
    above = rtsan_suppressions[index - 1] if index > 0 else ""
    assert above.lstrip().startswith("#") and re.search(r"#\d{3,}", above), (
        f"rtsan-suppressions.txt line {index + 1} needs a comment naming its issue directly above it: {line}"
    )
for step_name, required in (
    ("Self-test under RTSan (xvfb)", "DUSKSTUDIO_RUN_SELFTEST=1"),
    ("Headless scenario suite under RTSan (xvfb)", "DUSKSTUDIO_RUN_SCENARIOS=all"),
):
    step = workflow_step(rtsan_job, step_name)
    assert required in step and "ERROR: RealtimeSanitizer" in step, (
        f"the RTSan step {step_name!r} must run the app and fail on a report"
    )
assert "engine\\.rt_callback_full_load" in workflow_step(
    rtsan_job, "Headless scenario suite under RTSan (xvfb)"
), "the RTSan scenario step must fail when engine.rt_callback_full_load does not pass"

# Source-built libsodium must come from the release asset hosted alongside the
# upstream repository. download.libsodium.org has repeatedly failed DNS lookup
# on GitHub's macOS runners. Keep all static-build workflows on one audited
# version/hash pair, and prevent the unreliable host from being reintroduced.
sodium_pins = {}
expected_sodium_workflows = {
    "macos-build.yml",
    "release.yml",
}
github_sodium_asset = (
    '"https://github.com/jedisct1/libsodium/releases/download/'
    '${SODIUM_VERSION}-RELEASE/libsodium-${SODIUM_VERSION}.tar.gz"'
)
for workflow_path in (source_root / ".github" / "workflows").glob("*.yml"):
    workflow_text = workflow_path.read_text(encoding="utf-8")
    assert "download.libsodium.org" not in workflow_text, (
        f"{workflow_path.name} must not depend on the unreliable libsodium host"
    )
    versions = re.findall(
        r"^\s*SODIUM_VERSION:\s*([^\s#]+)$", workflow_text, re.MULTILINE
    )
    hashes = re.findall(
        r"^\s*SODIUM_SHA256:\s*([0-9a-f]{64})$", workflow_text, re.MULTILINE
    )
    if versions or hashes:
        assert versions and len(versions) == len(hashes), (
            f"{workflow_path.name} must pair every libsodium version with a hash"
        )
        pairs = set(zip(versions, hashes))
        assert len(pairs) == 1, (
            f"{workflow_path.name} has inconsistent libsodium pins: {pairs}"
        )
        assert github_sodium_asset in workflow_text, (
            f"{workflow_path.name} must fetch the official GitHub release asset"
        )
        sodium_pins[workflow_path.name] = next(iter(pairs))
assert set(sodium_pins) == expected_sodium_workflows, (
    f"unexpected source-built libsodium workflow set: {sodium_pins.keys()}"
)
assert len(set(sodium_pins.values())) == 1, (
    f"libsodium version/hash drift across workflows: {sodium_pins}"
)
for guide_name in ("BUILDING-LINUX.md", "BUILDING-WINDOWS.md"):
    guide = (source_root / "docs" / guide_name).read_text(encoding="utf-8")
    assert donor_rev not in guide, (
        f"{guide_name} must leave the donor revision to DONOR_REV"
    )
windows_guide = (source_root / "docs" / "BUILDING-WINDOWS.md").read_text(encoding="utf-8")
cmake_source = (source_root / "CMakeLists.txt").read_text(encoding="utf-8")
juce_setup = cmake_source.index("add_subdirectory(${DUSKSTUDIO_JUCE_SOURCE_DIR}")
dependency_setups = (
    cmake_source.index('add_subdirectory("${DUSKSTUDIO_DAF_SOURCE_DIR}"'),
    cmake_source.index("add_subdirectory(external/dusk-fizz"),
    cmake_source.index("add_subdirectory(tests)"),
)
for sanitizer in ("address,undefined", "thread", "realtime"):
    for operation in ("compile", "link"):
        setup = cmake_source.index(f"add_{operation}_options(-fsanitize={sanitizer}")
        assert juce_setup < setup < min(dependency_setups), (
            f"{sanitizer} {operation} options must follow JUCE's configure-time "
            "helper and precede compiled dependencies so their synchronization "
            "and memory accesses are instrumented"
        )
assert "DUSKSTUDIO_REQUIRE_ASIO=OFF" not in cmake_source, (
    "CMake must not offer an ASIO-less Windows build"
)
assert "DUSKSTUDIO_REQUIRE_ASIO=OFF" not in windows_guide, (
    "BUILDING-WINDOWS.md must not document an ASIO opt-out"
)
assert "WASAPI is the default" not in windows_guide, (
    "BUILDING-WINDOWS.md must distinguish the required ASIO SDK from runtime driver fallback"
)
assert "This is a build-time\n  requirement." in windows_guide
assert "falls back to WASAPI when no ASIO driver is available" in windows_guide
assert "Every Windows build requires the ASIO SDK." in cmake_source
assert "Windows builds without ASIO are not supported." in cmake_source
assert "target_compile_definitions(DuskStudio PRIVATE JUCE_ASIO=1)" in cmake_source
readme = (source_root / "README.md").read_text(encoding="utf-8")
test_sources = sorted((source_root / "tests").glob("*.cpp"))
test_case_pattern = re.compile(r"^\s*(?:TEST_CASE|TEST_CASE_METHOD|SCENARIO)\s*\(", re.MULTILINE)
test_case_counts = [
    len(test_case_pattern.findall(path.read_text(encoding="utf-8")))
    for path in test_sources
]
test_case_count = sum(test_case_counts)
test_source_count = sum(count > 0 for count in test_case_counts)
suite_summaries = re.findall(
    r"^The C\+\+ suite declares \d+ Catch2 test cases across "
    r"\d+ test source files\.",
    readme,
    re.MULTILINE,
)
expected_suite_summary = (
    f"The C++ suite declares {test_case_count} Catch2 test cases across "
    f"{test_source_count} test source files."
)
assert suite_summaries == [expected_suite_summary], (
    "README must contain exactly one current test-suite summary: "
    f"expected {[expected_suite_summary]!r}, found {suite_summaries!r}"
)
tree_summaries = re.findall(
    r"^tests/\s+# \d+ Catch2 test cases declared in C\+\+ "
    r"\(session, recording, MIDI, IPC, DSP\)$",
    readme,
    re.MULTILINE,
)
expected_tree_summary = (
    f"tests/         # {test_case_count} Catch2 test cases declared in C++ "
    "(session, recording, MIDI, IPC, DSP)"
)
assert tree_summaries == [expected_tree_summary], (
    "README must contain exactly one current source-tree test summary: "
    f"expected {[expected_tree_summary]!r}, found {tree_summaries!r}"
)
release_section_match = re.search(
    r"^## Part 10\b(?P<body>.*)\Z",
    maintainer_guide,
    re.MULTILINE | re.DOTALL,
)
assert release_section_match, (
    "release checklist must point to the documented Part 10 procedure"
)
release_section = release_section_match.group("body")
assert "env -u DUSK_PLUGINS_PATH scripts/update-patrons.py --dry-run" in release_section, (
    "Part 10 must retain the local Patreon freshness check"
)
assert "DONOR_REV=$(tr -d '[:space:]' < DONOR_REV)" in release_section, (
    "Part 10 must read the donor revision from DONOR_REV"
)
assert 'cat-file -e "$DONOR_REV^{commit}"' in release_section, (
    "Part 10 must avoid turning the maintainer donor into a shallow checkout"
)
assert 'git -C ../plugins show "$DONOR_REV:plugins/shared/PatreonBackers.h"' in release_section, (
    "Part 10 must print the supporter header from the pinned donor revision"
)
assert "STOP: DONOR_REV does not hold a valid commit" in release_section, (
    "Part 10 must stop instead of reading the donor index when pin parsing fails"
)
patreon_command = "env -u DUSK_PLUGINS_PATH scripts/update-patrons.py --dry-run"
patreon_at = release_section.index(patreon_command)
patreon_block_start = release_section.rfind("```bash", 0, patreon_at)
patreon_block_end = release_section.find("```", patreon_at)
assert patreon_block_start >= 0 and patreon_block_end >= 0, (
    "Part 10 Patreon freshness command must remain inside a bash code block"
)
patreon_block = release_section[patreon_block_start:patreon_block_end]
assert "set -e" in patreon_block, (
    "Part 10 must abort the Patreon block when donor pin validation fails"
)
override_stop = (
    "STOP: local Patreon name_overrides are not available to release workflows"
)
assert override_stop in patreon_block, (
    "Part 10 must stop when local display-name overrides would diverge from CI"
)
ordered_patreon_steps = [
    "set -e",
    override_stop,
    "DONOR_REV=$(tr -d '[:space:]' < DONOR_REV)",
    '[[ "$DONOR_REV" =~ ^[0-9a-f]{40}$ ]]',
    'cat-file -e "$DONOR_REV^{commit}"',
    'git -C ../plugins show "$DONOR_REV:plugins/shared/PatreonBackers.h"',
    patreon_command,
]
step_positions = [patreon_block.index(step) for step in ordered_patreon_steps]
assert step_positions == sorted(step_positions), (
    "Part 10 must validate local naming and the donor pin before comparing tiers"
)
packaging_guide = (source_root / "packaging" / "README.md").read_text(encoding="utf-8")
assert "Maintainer Guide Part 10" in packaging_guide, (
    "packaging checklist must link the Patreon freshness procedure"
)
assert "MAINTAINER-GUIDE.md#part-10---release" in packaging_guide, (
    "packaging checklist must link directly to Part 10"
)
assert "env -u DUSK_PLUGINS_PATH scripts/update-patrons.py --dry-run" in packaging_guide, (
    "packaging checklist must retain the Patreon freshness command"
)
assert "workflow-pinned donor" in packaging_guide, (
    "packaging checklist must compare against the donor revision that ships"
)
assert "missing Patreon" in packaging_guide, (
    "packaging checklist must stop a stale committed-list fallback"
)
handoff_guide = (source_root / "docs" / "archive" / "handoff-013-milestone.md").read_text(
    encoding="utf-8"
)
assert "env -u DUSK_PLUGINS_PATH scripts/update-patrons.py --dry-run" in handoff_guide, (
    "0.13 handoff must retain the safe Patreon freshness command"
)
assert ".codex/worktrees/*" in handoff_guide, (
    "0.13 handoff must keep the primary-checkout requirement"
)

# The sole publisher takes the body from one file in the tagged tree.
notes_path = source_root / "packaging" / "RELEASE-NOTES.md"
assert notes_path.is_file(), "packaging/RELEASE-NOTES.md must exist"
notes_text = notes_path.read_text(encoding="utf-8")
assert notes_text.count(SUMMARY_START) == 1, (
    "tracked notes must contain exactly one summary start marker"
)
assert notes_text.count(SUMMARY_END) == 1, (
    "tracked notes must contain exactly one summary end marker"
)
assert notes_text.index(SUMMARY_START) < notes_text.index(SUMMARY_END), (
    "tracked notes summary markers must be in order"
)
_, tracked_slot, tracked_after = summary_slot(notes_text)
visible_summary = re.sub(r"<!--.*?-->", "", tracked_slot, flags=re.S).strip()
assert visible_summary, "release-summary slot must carry visible content"
assert "### Downloads" in tracked_after, "tracked notes must keep the Downloads section"

# The summary is script-managed: the bump replaces the whole slot with the
# release notes verbatim, and outside it touches only the signature-check
# VERSION= line.
bumped_text = bumped_notes_path.read_text(encoding="utf-8")
before, slot, after = summary_slot(bumped_text)
assert slot == expected_notes, (slot, expected_notes)
assert before == "", "nothing may precede the summary slot"
assert "stale summary" not in bumped_text, "the old summary must be gone"
assert "### Downloads" in after, "the Downloads section must survive the bump"
assert "\n    VERSION=9.9.9   # this release\n" in after, (
    "the signature-check VERSION= line must follow the bump"
)
assert "0.0.1" not in after, "the old signature-check version must be gone"

# The printed handoff is the maintainer's release-day checklist. Pin its
# load-bearing order and CI-only packaging path.
bump_output = bump_output_path.read_text(encoding="utf-8")
checklist = (
    "4) Rebuild + smoke:",
    "5) Commit metadata:",
    "6) Fetch main:",
    "7) Tag landed commit:",
    "8) Push tag:",
    "9) Wait for CI assets:",
    "10) Verify assets:",
)
for item in checklist:
    assert item in bump_output, f"release checklist is missing: {item}"
positions = [bump_output.index(item) for item in checklist]
assert positions == sorted(positions), "release checklist steps are out of order"
lines = {line.strip().split(")", 1)[0]: line for line in bump_output.splitlines()}
assert (
    f'CHANGELOG.md "## [9.9.9] - Unreleased" -> '
    f'"## [9.9.9] - {release_date}"'
) in lines["1"]
assert "env -u DUSK_PLUGINS_PATH scripts/update-patrons.py --dry-run" in lines["2"], (
    "release checklist must print the Patreon freshness command"
)
assert "MAINTAINER-GUIDE Part 10" in lines["2"]
assert "commit in the plugins repo" not in bump_output
assert 'RELEASE_COMMIT=$(git rev-parse HEAD)' in lines["5"]
assert "scripts/run-selftest-xvfb.sh" in lines["4"]
assert "DUSKSTUDIO_RUN_SELFTEST" not in bump_output
assert "git fetch origin main" in lines["6"]
assert 'echo "STOP: git fetch origin main failed" >&2; false' in lines["6"]
guarded_commit = '"${RELEASE_COMMIT:?record RELEASE_COMMIT after committing metadata}"'
landing_line = next(
    line for line in bump_output.splitlines() if "Prove landing:" in line
)
assert f"git merge-base --is-ancestor {guarded_commit} origin/main" in landing_line
assert '&& echo "landed on origin/main"' in landing_line
assert 'echo "STOP: release commit is not on origin/main" >&2; false' in landing_line
assert "PR squash:" in bump_output
assert "re-record RELEASE_COMMIT as the landed commit" in bump_output
assert f'git tag -a v9.9.9 -m "Dusk Studio 9.9.9" {guarded_commit}' in lines["7"]
assert 'git push origin "refs/tags/v9.9.9"' in lines["8"]
for display_name in workflows.values():
    assert display_name in lines["9"]
verifier_text = (source_root / "scripts" / "verify-release-assets.sh").read_text(
    encoding="utf-8"
)
assert "--jq '.body // \"\"'" in verifier_text, (
    "verifier must normalize a null release body to empty"
)
expected_assets = re.findall(r'^\s+"[^"\n]+\|[^"\n]+"$', verifier_text, re.MULTILINE)
expected_asset_count = 7   # six payloads plus the SHA256SUMS signature
assert len(expected_assets) == expected_asset_count, (
    "release verifier asset count changed; update the release contract explicitly"
)
assert f"all {expected_asset_count} assets" in lines["9"], (
    "bump-version.sh prints a stale release asset count"
)
assert "scripts/verify-release-assets.sh v9.9.9" in lines["10"]
for local_packager in (
    "package-tarball.sh",
    "package-macos.sh",
    "package-windows.ps1",
):
    assert local_packager not in bump_output

for retired in (
    "linux-release.yml",
    "macos-release.yml",
    "windows-build.yml",
    "manual-pdf.yml",
):
    assert not (source_root / ".github" / "workflows" / retired).exists(), (
        f"retired independent release publisher still exists: {retired}"
    )

workflow_name = re.search(r"^name:\s*(.+)$", release_workflow, re.MULTILINE)
assert workflow_name and workflow_name.group(1).strip() == workflows["release.yml"], (
    "release.yml display name drifted from the printed release checklist"
)
assert release_workflow.count(preflight_marker) == 1, (
    "release token preflight must appear exactly once"
)
for action, (revision, expected_count) in action_pins.items():
    refs = re.findall(rf"uses:\s*{re.escape(action)}@([^\s#]+)", release_workflow)
    assert refs == [revision] * expected_count, (
        f"{action} must use its audited commit SHA {expected_count} times: {refs}"
    )
assert not re.search(r"uses:\s*actions/[^@\s]+@v[0-9]+\b", release_workflow), (
    "release credentials must not be exposed to actions pinned by a floating major"
)
preflight_at = release_workflow.index(preflight_marker)
tag_check_at = release_workflow.index("- name: Verify tag matches VERSION")
assert preflight_at < tag_check_at, (
    "token preflight must run before release validation/build work"
)
preflight_block = release_workflow[preflight_at:tag_check_at]
for required in (
    "set -euo pipefail",
    "if: ${{ github.ref_type == 'tag' }}",
    "GH_TOKEN: ${{ secrets.RELEASES_REPO_TOKEN }}",
    "preflight_error=$(mktemp -t duskstudio-preflight.XXXXXX)",
    "trap 'rm -f \"$preflight_error\"' EXIT",
    'probe_tag="duskstudio-token-preflight-${GITHUB_RUN_ID}-${GITHUB_RUN_ATTEMPT}"',
    "if ! gh api --method POST",
    '"repos/${RELEASES_REPO}/releases/generate-notes"',
    '-f "tag_name=${probe_tag}"',
    '-f "target_commitish=main" >/dev/null 2>"$preflight_error"; then',
    "write-capability preflight for ${RELEASES_REPO} failed",
    'cat "$preflight_error" >&2',
    "exit 1",
):
    assert required in preflight_block, (
        f"release token preflight lost required check: {required}"
    )

jobs_text = release_workflow.split("\njobs:\n", 1)[1]
job_names = re.findall(r"^  ([a-z][a-z0-9-]*):$", jobs_text, re.MULTILINE)
assert set(job_names) == {"preflight", "supporters", "linux", "macos", "windows", "manual", "publish"}, (
    f"release workflow job set drifted: {job_names}"
)

def release_job(name):
    match = re.search(
        rf"(?ms)^  {re.escape(name)}:\n(?P<body>.*?)(?=^  [a-z][a-z0-9-]*:\n|\Z)",
        jobs_text,
    )
    assert match, f"release.yml lost the {name} job"
    return match.group("body")

artifact_contract = {
    "linux": ("release-linux-${{ matrix.arch }}", "dusk-studio-*-Linux-${{ matrix.arch }}.tar.xz"),
    "macos": ("release-macos", '"*.dmg"'),
    "windows": ("release-windows", '"*.msi"'),
    "manual": ("release-manual", "MANUAL.pdf"),
}
upload_artifact_ref = f"actions/upload-artifact@{action_pins['actions/upload-artifact'][0]}"
for job_name, (artifact_name, artifact_path) in artifact_contract.items():
    body = release_job(job_name)
    needs = "needs: preflight" if job_name == "manual" else "needs: [preflight, supporters]"
    assert needs in body, f"{job_name} must wait for {needs.split(': ', 1)[1]}"
    assert body.count(upload_artifact_ref) == 1, (
        f"{job_name} must stage exactly one release artifact"
    )
    for required in (
        f"name: {artifact_name}",
        f"path: {artifact_path}",
        "if-no-files-found: error",
        "retention-days: 1",
    ):
        assert required in body, f"{job_name} artifact contract lost: {required}"
    assert "gh release" not in body, f"{job_name} must never publish independently"

# One job fetches the supporters list and alone holds the Patreon secrets, and
# every platform build compiles its header, so all payloads credit the same list.
supporters_job = release_job("supporters")
for required in (
    "needs: preflight",
    "python3 scripts/update-patrons.py",
    'echo "live=false" >> "$GITHUB_OUTPUT"',
    'echo "live=true" >> "$GITHUB_OUTPUT"',
    "name: patreon-supporters",
    "if-no-files-found: error",
):
    assert required in supporters_job, f"supporters fetch lost: {required}"
patreon_names = ("ACCESS_TOKEN", "REFRESH_TOKEN", "CLIENT_ID", "CLIENT_SECRET")
patreon_secrets = re.findall(r"secrets\.PATREON_[A-Z_]+", release_workflow)
assert sorted(patreon_secrets) == sorted("secrets.PATREON_" + n for n in patreon_names) and all(
    "PATREON_" + n + ": ${{ secrets.PATREON_" + n + " }}" in supporters_job for n in patreon_names
), "only the supporters job may hold the Patreon secrets, each under its own name"
for job_name in ("linux", "macos", "windows"):
    body = release_job(job_name)
    assert "PATREON_" not in body and "update-patrons.py" not in body, (
        f"{job_name} must take the supporters header, not fetch the list itself"
    )
    for required in (
        "name: patreon-supporters",
        "if: ${{ needs.supporters.outputs.live == 'true' }}",
        'cp "${RUNNER_TEMP}/supporters/PatreonBackers.h" "${RUNNER_TEMP}/plugins/plugins/shared/PatreonBackers.h"',
    ):
        assert required in body, f"{job_name} lost the shared supporters header: {required}"

for job_name in ("linux", "macos", "windows"):
    body = release_job(job_name)
    app_configure = body.split("- name: Configure", 1)[1].split("- name: Build", 1)[0]
    assert "-DDUSKSTUDIO_ENABLE_NATIVE_UI=ON" in app_configure, (
        f"{job_name} release app must require the native UI"
    )
    assert "for option in DUSKSTUDIO_ENABLE_NATIVE_UI" in app_configure, (
        f"{job_name} release app must verify the native UI cache value"
    )

manual_job = release_job("manual")
for required in (
    "poppler-utils",
    "subject=$(LC_ALL=C pdfinfo MANUAL.pdf",
    '"Dusk Studio ${version} User Manual"',
):
    assert required in manual_job, f"manual version verification lost: {required}"
manual_builder = (source_root / "docs" / "build-pdf.sh").read_text(encoding="utf-8")
assert '--metadata=subject:"Dusk Studio ${VERSION} User Manual"' in manual_builder, (
    "manual builder must embed VERSION in PDF metadata"
)
assert "\\tracinglostchars=3" in manual_builder.splitlines(), (
    "manual builder must fail on a character its fonts lack, not leave a blank"
)
tsan_suppressions = (source_root / "tools" / "tsan_suppressions.txt").read_text(
    encoding="utf-8"
)
assert not any(
    re.search(r"\bdusk(?:studio)?::", line)
    for line in tsan_suppressions.splitlines()
    if line.strip() and not line.lstrip().startswith("#")
), "Dusk code must remain checked by TSan without project-specific suppressions"

macos_job = release_job("macos")
for required in (
    'for binary in "$APP/Contents/MacOS/DuskStudio" "$HELPER"',
    'otool -L "$binary"',
    'helper_output=$(env -i HOME="$HOME" "$HELPER" 2>&1)',
    "[[ $helper_rc -ne 64 ]]",
    "pass --ipc-stub, --ipc-host or --scan",
):
    assert required in macos_job, f"packaged macOS helper verification lost: {required}"

publish_job = release_job("publish")
for required in (
    "needs: [linux, macos, windows, manual]",
    f"actions/download-artifact@{action_pins['actions/download-artifact'][0]}",
    "pattern: release-*",
    "merge-multiple: true",
    "release fan-in must contain exactly the five expected payloads",
    "SHA256SUMS must contain exactly five entries",
    "sha256sum --check SHA256SUMS",
    "release directory must hold the six payloads before signing",
    "dist/SHA256SUMS.asc",
    "if: ${{ github.event_name == 'push' && github.ref_type == 'tag' }}",
    notes_marker,
    'gh release upload "$TAG" --repo "$RELEASES_REPO" --clobber dist/*',
    'scripts/verify-release-assets.sh "$TAG"',
):
    assert required in publish_job, f"fan-in publisher lost: {required}"
for payload_name in (
    '"dusk-studio-${version}-Linux-x86_64.tar.xz"',
    '"dusk-studio-${version}-Linux-aarch64.tar.xz"',
    '"dusk-studio-${version}-macOS-arm64.dmg"',
    '"dusk-studio-${version}-Windows-x64.msi"',
    '"MANUAL.pdf"',
):
    assert payload_name in publish_job, f"fan-in lost expected payload: {payload_name}"
assert publish_job.count("gh release create") == 1, (
    "the fan-in publisher must have one release-creation path"
)
assert publish_job.count("gh release upload") == 1, (
    "the fan-in publisher must upload the complete set in one command"
)
upload_at = publish_job.index('gh release upload "$TAG"')
verify_at = publish_job.index('scripts/verify-release-assets.sh "$TAG"')
publish_at = publish_job.index(
    'gh release edit "$TAG" --repo "$RELEASES_REPO" --draft=false'
)
assert publish_job[:upload_at].count("--draft") == 2, (
    "both new and retried releases must be drafts before upload"
)
assert upload_at < verify_at < publish_at, (
    "the release must remain draft until the uploaded six-asset set verifies"
)
# The guard is against per-job checksum fragments (SHA256SUMS.linux and the
# like) coming back. The detached signature is the one legitimate suffix.
_suffixes = {m for m in re.findall(r"SHA256SUMS\.(\w+)", release_workflow)}
assert _suffixes <= {"asc"}, (
    f"per-job checksum fragments must not return (found: {sorted(_suffixes)})"
)
assert "if: ${{ github.ref_type == 'tag' }}" not in publish_job, (
    "a workflow_dispatch targeting a tag must not publish"
)
PY

# --- release metadata checker ------------------------------------------------
# The tree itself must satisfy the checker in whichever state it is in, the
# checker must reject each way the four metadata files can disagree, and the
# tag workflow must run it against the tagged commit.
bash -n "$SOURCE_ROOT/scripts/release-metadata-check.sh"
bash -n "$SOURCE_ROOT/scripts/check-pins.sh"
"$SOURCE_ROOT/scripts/release-metadata-check.sh" --root "$SOURCE_ROOT" >/dev/null \
    || { echo "FAIL: release-metadata-check.sh rejects the source tree" >&2; exit 1; }

write_metadata_fixture() {
    local dir="$1" version="$2" heading="$3" app_version="$4" app_date="$5"
    mkdir -p "$dir/packaging"
    printf '%s\n' "$version" > "$dir/VERSION"
    printf '# Changelog\n\n## [%s\n\n- x\n\n## [0.0.1] - 2026-01-01\n\n- y\n' "$heading" \
        > "$dir/CHANGELOG.md"
    printf '<component>\n  <releases>\n    <release version="%s" date="%s">\n    </release>\n  </releases>\n</component>\n' \
        "$app_version" "$app_date" > "$dir/packaging/DuskStudio.appdata.xml"
    printf '<!-- summary-start -->\nSummary.\n<!-- summary-end -->\n\n    VERSION=%s   # this release\n' \
        "$version" > "$dir/packaging/RELEASE-NOTES.md"
}

metadata_expect() {
    local expect="$1" label="$2"
    shift 2
    if "$SOURCE_ROOT/scripts/release-metadata-check.sh" "$@" >/dev/null 2>&1; then
        [[ "$expect" == pass ]] || { echo "FAIL: metadata checker accepted: $label" >&2; exit 1; }
    else
        [[ "$expect" == fail ]] || { echo "FAIL: metadata checker rejected: $label" >&2; exit 1; }
    fi
}

META="$SCRATCH/metadata"
write_metadata_fixture "$META/dev" 0.0.1 "0.0.2] - Unreleased" 0.0.1 2026-01-01
metadata_expect pass "a development tree" --root "$META/dev"
metadata_expect fail "a development tree asked for a release date" --root "$META/dev" --date 2026-01-02
write_metadata_fixture "$META/dev-bumped" 0.0.2 "0.0.2] - Unreleased" 0.0.2 2026-01-01
metadata_expect fail "VERSION bumped under an unreleased heading" --root "$META/dev-bumped"
write_metadata_fixture "$META/ready" 0.0.2 "0.0.2] - 2026-01-02" 0.0.2 2026-01-02
metadata_expect pass "a release-ready tree" --root "$META/ready"
metadata_expect pass "a release-ready tree on its release day" --root "$META/ready" --tag v0.0.2 --date 2026-01-02
metadata_expect pass "a tag a day after the heading date" --root "$META/ready" --tag v0.0.2 --commit-date 2026-01-03
metadata_expect fail "a heading dated days before the tag" --root "$META/ready" --tag v0.0.2 --commit-date 2026-01-05
metadata_expect fail "a heading dated another day than the release" --root "$META/ready" --date 2026-01-03
metadata_expect fail "a tag that is not VERSION" --root "$META/ready" --tag v0.0.3
write_metadata_fixture "$META/app-date" 0.0.2 "0.0.2] - 2026-01-02" 0.0.2 2026-01-01
metadata_expect fail "AppStream dated differently from the changelog" --root "$META/app-date"
write_metadata_fixture "$META/app-version" 0.0.2 "0.0.2] - 2026-01-02" 0.0.1 2026-01-02
metadata_expect fail "AppStream behind VERSION" --root "$META/app-version"
write_metadata_fixture "$META/future" 0.0.2 "0.0.2] - 2999-01-01" 0.0.2 2999-01-01
metadata_expect fail "a heading dated in the future" --root "$META/future"
write_metadata_fixture "$META/no-summary" 0.0.2 "0.0.2] - 2026-01-02" 0.0.2 2026-01-02
printf '<!-- summary-start -->\n<!-- summary-end -->\n' > "$META/no-summary/packaging/RELEASE-NOTES.md"
metadata_expect fail "an empty release-notes summary" --root "$META/no-summary"
write_metadata_fixture "$META/notes-key" 0.0.2 "0.0.2] - 2026-01-02" 0.0.2 2026-01-02
printf '\n    VERSION=0.0.2   # this release\n' >> "$META/notes-key/packaging/RELEASE-NOTES.md"
metadata_expect pass "release notes fetching the key from this release" --root "$META/notes-key" --tag v0.0.2
printf '<!-- summary-start -->\nSummary.\n<!-- summary-end -->\n\n    VERSION=0.0.3   # this release\n' \
    > "$META/notes-key/packaging/RELEASE-NOTES.md"
metadata_expect pass "release notes written ahead of an untagged tree" --root "$META/notes-key"
metadata_expect fail "release notes fetching the key from another release" --root "$META/notes-key" --tag v0.0.2
write_metadata_fixture "$META/notes-no-key" 0.0.2 "0.0.2] - 2026-01-02" 0.0.2 2026-01-02
printf '<!-- summary-start -->\nSummary.\n<!-- summary-end -->\n' \
    > "$META/notes-no-key/packaging/RELEASE-NOTES.md"
metadata_expect pass "notes without the key fetch on an untagged tree" --root "$META/notes-no-key"
metadata_expect fail "notes carrying no key version at a tag" --root "$META/notes-no-key" --tag v0.0.2

"$PYTHON" - "$SOURCE_ROOT" <<'PY'
import re
import sys
from pathlib import Path

source_root = Path(sys.argv[1])
release_workflow = (source_root / ".github" / "workflows" / "release.yml").read_text(encoding="utf-8")
assert re.search(
    r"scripts/release-metadata-check\.sh --tag \S+ \\\n\s*--commit-date ",
    release_workflow,
), "the tag workflow must run the release metadata checker against the tag and its commit date"
assert re.search(
    r"\n        run: scripts/check-pins\.sh --cache-dir ",
    release_workflow,
), "the release workflow must refuse a donor or DAF pin that is behind what has been released"

# Configure examples in the maintainer guide leave the donor to DONOR_REV: an
# explicit DUSK_PLUGINS_PATH builds whatever that checkout holds, not the
# commit CI and releases build.
guide = (source_root / "docs" / "MAINTAINER-GUIDE.md").read_text(encoding="utf-8").splitlines()
configure_commands = []
for at, line in enumerate(guide):
    if not re.match(r"^\s*cmake -S \. -B build", line):
        continue
    command = [line.strip()]
    while command[-1].endswith("\\") and at + 1 < len(guide):
        at += 1
        command.append(guide[at].strip())
    configure_commands.append(" ".join(command))
assert configure_commands, "maintainer guide must show its configure commands"
overridden = [c for c in configure_commands if "DUSK_PLUGINS_PATH" in c]
assert not overridden, f"maintainer guide configure examples bypass DONOR_REV: {overridden}"
PY

# --- macOS install-stage signing identity -------------------------------------
# CPack's install stage re-signs every Mach-O it stages, and that is the
# signature the DMG ships. Run the real finalizer the way the release job's
# cpack step would, on both routes, with codesign stubbed, and require each
# staged dylib, helper and app to carry the identity the job imported.
"$PYTHON" - "$SOURCE_ROOT" "$SCRATCH/macos-signing" "$BASH" <<'PY'
import os
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path

source_root = Path(sys.argv[1])
scratch = Path(sys.argv[2])
bash = sys.argv[3]
IMPORTED = "0123456789ABCDEF0123456789ABCDEF01234567"
ENV_NAME = "DUSKSTUDIO_CODESIGN_IDENTITY"


class SigningMismatch(AssertionError):
    pass


def macos_steps(workflow):
    lines = workflow.split("\n")
    job_at = next(i for i, line in enumerate(lines) if re.fullmatch(r"  macos:\s*", line))
    job_end = next((i for i in range(job_at + 1, len(lines))
                    if re.fullmatch(r"  [a-z][a-z0-9-]*:\s*", lines[i])), len(lines))
    steps_at = next(i for i in range(job_at, job_end)
                    if re.fullmatch(r"\s+steps:\s*", lines[i]))
    first = next(i for i in range(steps_at + 1, job_end)
                 if re.match(r"\s*- ", lines[i]))
    dash = len(lines[first]) - len(lines[first].lstrip())
    starts = [i for i in range(first, job_end)
              if re.match(r" {%d}- " % dash, lines[i])]
    steps = []
    for at, start in enumerate(starts):
        end = starts[at + 1] if at + 1 < len(starts) else job_end
        body = [" " * (dash + 2) + lines[start][dash + 2:]] + lines[start + 1:end]
        step = {"keys": {}, "env": {}, "env_lines": {}, "run": ""}
        key_indent = dash + 2
        current = None
        for offset, line in enumerate(body):
            indent = len(line) - len(line.lstrip())
            data = line.strip() and not line.lstrip().startswith("#")
            if data and indent == key_indent:
                key, _, value = line.strip().partition(":")
                current = key
                step["keys"][key] = value.strip()
            elif data and indent > key_indent and current == "env":
                key, _, value = line.strip().partition(":")
                step["env"][key] = value.strip()
                step["env_lines"][key] = start + offset
            elif current == "run":
                step["run"] += line + "\n"
        steps.append(step)
    return steps


def evaluate(value, outputs):
    value = value.strip()
    if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
        value = value[1:-1]

    def expression(match):
        ref = re.fullmatch(r"steps\.([A-Za-z_][\w-]*)\.outputs\.([A-Za-z_][\w-]*)",
                           match.group(1).strip())
        return outputs.get(ref.groups(), "") if ref else ""

    return re.sub(r"\$\{\{(.*?)\}\}", expression, value)


def write_exe(path, text):
    path.write_text(text, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def staged_signatures(route, configured, env):
    root = scratch / route
    shutil.rmtree(root, ignore_errors=True)
    scripts = root / "scripts"
    stubs = root / "bin"
    app = root / "stage" / "DuskStudio.app"
    for directory in (scripts, stubs, app / "Contents" / "MacOS", app / "Contents" / "Frameworks"):
        directory.mkdir(parents=True)
    shutil.copy2(source_root / "scripts" / "finalize-macos-bundle.sh", scripts)
    write_exe(scripts / "bundle-macos-dylibs.sh", "#!/bin/sh\nexit 0\n")
    (scripts / "verify-macos-bundle.py").write_text("", encoding="utf-8")
    log = root / "codesign.log"
    write_exe(stubs / "codesign",
              "#!/bin/sh\nfor arg in \"$@\"; do printf '%s\\t' \"$arg\"; done >> '"
              + str(log) + "'\nprintf '\\n' >> '" + str(log) + "'\n")
    write_exe(stubs / "python3", "#!/bin/sh\nexit 0\n")
    (app / "Contents" / "Info.plist").write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" '
        '"http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
        '<plist version="1.0"><dict><key>CFBundleExecutable</key>'
        '<string>DuskStudio</string></dict></plist>\n', encoding="utf-8")
    write_exe(app / "Contents" / "MacOS" / "DuskStudio", "#!/bin/sh\nexit 0\n")
    write_exe(app / "Contents" / "MacOS" / "dusk-studio-plugin-host", "#!/bin/sh\nexit 0\n")
    for name in ("libsndfile.1.dylib", "libmp3lame.0.dylib"):
        (app / "Contents" / "Frameworks" / name).write_bytes(b"")
    entitlements = root / "DuskStudio.entitlements"
    entitlements.write_text("<plist/>\n", encoding="utf-8")

    child_env = {k: v for k, v in os.environ.items() if k != ENV_NAME}
    child_env.update(env)
    child_env["PATH"] = str(stubs) + os.pathsep + os.environ.get("PATH", "")
    result = subprocess.run(
        [bash, str(scripts / "finalize-macos-bundle.sh"), str(app), configured, str(entitlements)],
        env=child_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        universal_newlines=True)
    assert result.returncode == 0, f"finalize-macos-bundle.sh failed:\n{result.stdout}"

    signed = {}
    for line in log.read_text(encoding="utf-8").splitlines():
        args = line.split("\t")[:-1]
        if "--sign" not in args:
            continue
        target = Path(args[-1]).relative_to(app).as_posix()
        signed[target] = args
    expected = {
        "Contents/Frameworks/libsndfile.1.dylib",
        "Contents/Frameworks/libmp3lame.0.dylib",
        "Contents/MacOS/dusk-studio-plugin-host",
        ".",
    }
    assert set(signed) == expected, f"finalizer signed {sorted(signed)}, not {sorted(expected)}"
    return signed, entitlements


def check_route(workflow, route, outputs, expected_identity):
    steps = macos_steps(workflow)
    importers = [s for s in steps
                 if re.search(r'identity=.*>>\s*"?\$\{?GITHUB_OUTPUT\b', s["run"])]
    assert len(importers) == 1, "the macOS job must import exactly one signing identity"
    importer = steps.index(importers[0])
    step_id = importers[0]["keys"].get("id", "")
    assert step_id, "the identity import step needs an id its outputs can be read through"
    known = {(step_id, k): v for k, v in outputs.items()}

    configures = [s for s in steps
                  if re.search(r"cmake\s+-S\s+\.\s+-B\s+build(?![\w-])", s["run"])]
    assert len(configures) == 1, "the macOS job must configure the app once"
    configured = re.findall(r"-D%s=(?:\"([^\"]*)\"|'([^']*)'|(\S+))" % ENV_NAME, configures[0]["run"])
    assert len(configured) == 1, f"the app configure must set {ENV_NAME} once"
    configured = "".join(configured[0])

    packagers = [s for s in steps if re.search(r"\bcpack\b", s["run"])]
    assert len(packagers) == 1, "the macOS job must package the DMG in exactly one step"
    packager = steps.index(packagers[0])
    visible = known if packager > importer else {}
    env = {k: evaluate(v, visible) for k, v in packagers[0]["env"].items()}

    signed, entitlements = staged_signatures(route, configured, env)
    for target, args in signed.items():
        identity = args[args.index("--sign") + 1]
        if identity != expected_identity:
            raise SigningMismatch(
                f"{route} route: CPack's install stage signs {target} with {identity!r}, "
                f"not the imported {expected_identity!r}")
        assert args[args.index("--options") + 1] == "runtime", f"{target} lost hardened runtime"
        assert ("--timestamp" in args) == (expected_identity != "-"), (
            f"{route} route: {target} must carry a secure timestamp exactly when not ad hoc")
        if not target.endswith(".dylib"):
            assert args[args.index("--entitlements") + 1] == str(entitlements), (
                f"{target} lost the app entitlements")

    if "identity" in outputs:
        for step in steps[importer + 1:]:
            for value in re.findall(r"--sign\s+(\S+)", step["run"]):
                name = re.fullmatch(r"\"?\$\{?([A-Za-z_]\w*)\}?\"?", value)
                assert name, f"{step['keys'].get('name')} signs with a literal identity {value}"
                resolved = evaluate(step["env"].get(name.group(1), ""), known)
                if resolved != expected_identity:
                    raise SigningMismatch(
                        f"{step['keys'].get('name')} signs with {resolved!r}, "
                        f"not the imported identity")
    return steps, packagers[0]


workflow = (source_root / ".github" / "workflows" / "release.yml").read_text(encoding="utf-8")
signed_outputs = {"signed": "true", "identity": IMPORTED, "keychain": "/signing.keychain-db"}
steps, packager = check_route(workflow, "signed", signed_outputs, IMPORTED)
check_route(workflow, "unsigned", {"signed": "false"}, "-")

# The bug this guards: the cpack step without the imported identity, so the
# install stage signed the shipped code with the configure-time "-".
assert ENV_NAME in packager["env_lines"], f"the cpack step must pass {ENV_NAME}"
lines = workflow.split("\n")
del lines[packager["env_lines"][ENV_NAME]]
try:
    check_route("\n".join(lines), "old-bug", signed_outputs, IMPORTED)
except SigningMismatch:
    pass
else:
    raise AssertionError("the signing contract accepted a cpack step without the imported identity")

cmake_lists = (source_root / "CMakeLists.txt").read_text(encoding="utf-8")
assert cmake_lists.count("scripts/finalize-macos-bundle.sh") == 1, (
    "CPack's install stage must run the one bundle finalizer")
assert not re.search(r"ENV\s*\{\s*%s\s*\}" % ENV_NAME, cmake_lists), (
    f"the install stage must leave {ENV_NAME} from cpack's environment alone")
PY
