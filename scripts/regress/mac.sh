#!/usr/bin/env bash
# macOS leg of the regression runner: drives the M3 Air build node over ssh.
# With --dmg or --release-run it hands over to mac-package.sh, which tests a
# release disk image instead of a source build; --window-activation-only goes
# there too, for those cases alone against the app already installed.
# --report is the macOS check of a pull request: the source leg with the window suite,
# and its result on GitHub as the check the branch rules ask for. GitHub's own Macs
# run no checks, because it often had none free for hours.
# --hands-on builds the app only and runs the real-input cases in the node's desktop
# session, with the node's own mouse and keyboard through Screen Sharing.
#
# The node is key-auth only and never uses sudo. Its toolchain lives in ~/bin
# and ~/tools. The configure helper supplies its build flags. There is no
# GNU timeout there, so remote deadlines
# are a poll loop over a completion marker.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

for arg in "$@"; do
    if [[ "$arg" == --dmg || "$arg" == --release-run || "$arg" == --window-activation-only ]]; then
        exec bash "${REPO_ROOT}/scripts/regress/mac-package.sh" "$@"
    fi
done

# shellcheck source=scripts/regress/common.sh
source "${REPO_ROOT}/scripts/regress/common.sh"
REGRESS_PLATFORM=mac

MAC_HOST="${DUSK_REGRESS_MAC_HOST:-marc@macbook-air.local}"
MAC_REPO="${DUSK_REGRESS_MAC_REPO:-src/dusk-studio}"
MAC_DAF="${DUSK_REGRESS_MAC_DAF:-src/DAF}"
MAC_CONFIGURE="${DUSK_REGRESS_MAC_CONFIGURE:-mac-configure.sh}"
MAC_BUILD_DIR="${DUSK_REGRESS_MAC_BUILD_DIR:-build}"
MAC_TEST_BUILD_DIR="${DUSK_REGRESS_MAC_TEST_BUILD_DIR:-build-tests}"
MAC_DEDICATED=0
if [[ -n "${DUSK_REGRESS_MAC_REPO:-}" ]]; then
    [[ -n "${DUSK_REGRESS_MAC_DAF:-}" && -n "${DUSK_REGRESS_MAC_CONFIGURE:-}" ]] \
        || regress_die "a dedicated Mac repository requires explicit DAF and configure-helper paths"
    MAC_DEDICATED=1
fi
JOBS="${DUSK_JOBS:-5}"
FREE_COLD_GB="${DUSK_REGRESS_MAC_FREE_COLD_GB:-$(regress_floor_cold "$REGRESS_MAC_TREE_GB")}"
FREE_WARM_GB="${DUSK_REGRESS_MAC_FREE_WARM_GB:-$(regress_floor_warm "$REGRESS_MAC_RUN_GB")}"
SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=30)
HANDS_ON=0
GUI=0
REPORT=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --hands-on)
            HANDS_ON=1
            shift
            ;;
        --gui-scenarios)
            GUI=1
            shift
            ;;
        --report)
            REPORT=1
            GUI=1
            shift
            ;;
        --host)
            [[ $# -ge 2 ]] || regress_die "--host needs user@host"
            MAC_HOST="$2"
            shift 2
            ;;
        *) regress_die "unknown option '$1' for the mac target" ;;
    esac
done
((HANDS_ON == 0 || GUI == 0)) || regress_die "hands-on runs the real-input cases only; --gui-scenarios and --report go with the mac target"

[[ "$FREE_COLD_GB" =~ ^[0-9]+$ && "$FREE_WARM_GB" =~ ^[0-9]+$ ]] \
    || regress_die "DUSK_REGRESS_MAC_FREE_COLD_GB and DUSK_REGRESS_MAC_FREE_WARM_GB are whole numbers of GB"
regress_require ssh git timeout flock
lock_mode=shared
if ((REPORT)); then lock_mode=exclusive; fi
regress_host_lock mac "$lock_mode" || regress_die "could not take the mac host lock"
cd "$REPO_ROOT"

HEAD_SHA="$(git rev-parse HEAD)"
HEAD_SHORT="$(git rev-parse --short "$HEAD_SHA")"
REMOTE_BRANCH="regress-${HEAD_SHORT}"

# The commit a squash merge makes has the same files as the pull request's last one,
# so the tree of a run that passed is kept and its next commit needs no run.
MAC_REPORT_ID="${HEAD_SHA:0:12}-${EPOCHSECONDS}-$$"
REPO_SLUG="${DUSK_REGRESS_REPO:-dusk-audio/dusk-studio}"
for MAC_CHECK in "${REGRESS_REQUIRED_CHECKS[@]}"; do [[ "$MAC_CHECK" != *macOS* ]] || break; done
[[ "$MAC_CHECK" == *macOS* ]] || regress_die "REGRESS_REQUIRED_CHECKS has no macOS check"
# 0 while GitHub shows this run as going on.
MAC_REPORTED=1
mac_report() {
    local description="Mac ${MAC_REPORT_ID}: $2"
    [[ ! -f "$MAC_CLAIM_LOST" ]] || return 1
    timeout --foreground -k 5 90 gh api --silent -X POST "repos/${REPO_SLUG}/statuses/${HEAD_SHA}" \
        -f "state=$1" -f "context=${MAC_CHECK}" -f "description=${description:0:140}" || return 1
    [[ "$1" == pending ]] || MAC_REPORTED=1
}
mac_latest() {
    timeout --foreground -k 5 90 gh api --paginate "repos/${REPO_SLUG}/commits/$1/status?per_page=100" \
        --jq '.statuses[] | [.context, .state, .description // ""] | @tsv' \
        | awk -F'\t' -v name="$MAC_CHECK" '$1 == name { print $2, $3 }'
}
# A later result can have come from another machine. Only resume an unfinished
# POST for the very run whose completed test results were saved here.
mac_can_reuse() {
    local tested="$1" run="$2" counts="$3" latest
    [[ "$tested" =~ ^[a-f0-9]{40}$ && "$run" == "${tested:0:12}-"* && "$counts" == *" restarts" ]] || return 1
    latest="$(mac_latest "$tested")" || regress_die "could not verify the last Mac result for $tested"
    if [[ "$tested" == "$HEAD_SHA" ]]; then
        [[ "$latest" == "success Mac $run: $counts;"* || "$latest" == "pending Mac $run: "* || "$latest" == "error Mac $run: "* ]]
    else
        [[ "$latest" == "success Mac $run: $counts;"* ]] || return 1
        latest="$(mac_latest "$HEAD_SHA")" || regress_die "could not verify the last Mac result for $HEAD_SHORT"
        [[ -z "$latest" || "$latest" == "success Mac $run: $counts;"* ]]
    fi
}
if ((REPORT)); then
    regress_require gh
    dirty="$(git status --porcelain)" || regress_die "could not check the working tree"
    [[ -z "$dirty" ]] || regress_die "GitHub gets the result of the commit, and these changes are not in it"
    gh api --silent "repos/${REPO_SLUG}/commits/${HEAD_SHA}" || regress_die "GitHub does not have ${HEAD_SHORT}; push it first"
    HEAD_TREE="$(git rev-parse "${HEAD_SHA}^{tree}")"
    MAC_PASSED="${XDG_CACHE_HOME:-$HOME/.cache}/dusk-regress/mac-passed.d/$HEAD_TREE"
fi
MAC_PREV_BRANCH=""
MAC_PREV_COMMIT=""
MAC_PREV_SUBMODULES=""
MAC_REMOTE_REPO=""
MAC_RUN_TOKEN="regress-${HEAD_SHORT:0:8}-$$"
MAC_RUN_STATE="$(mktemp "${TMPDIR:-/tmp}/dusk-mac-run.XXXXXX")"
MAC_RUN_BLOCKED="${MAC_RUN_STATE}.blocked"
# Touched when a call finds the run's claim gone: the checkout is another
# run's then, so this one neither restores it nor keeps its folder for that.
MAC_CLAIM_LOST="${MAC_RUN_STATE}.lost"
# Set once mac-preflight has claimed the node's checkout for this run; every
# later call first checks that the claim is still this run's.
MAC_CLAIMED=0

# A disconnected non-PTY ssh session can leave its build running. Keep an
# identifiable remote process group so cancellation can acknowledge its exit.
# Everything a run writes on the node outside the build trees goes in its own
# folder, ~/.cache/dusk-regress/<token>, which the run removes when it ends: a
# pid file while a call is in flight, and t/, the TMPDIR of every call. The
# single-instance tests bind TMPDIR/dusk-si-XXXXXX/dusk-studio/instance.sock,
# 41 characters past it, and macOS takes 103, so a longer folder leaves the
# node's own TMPDIR in place.
#
# claim_lock holds ~/.cache/dusk-regress/source-claim.lock on descriptor 9, for
# whoever reads or writes a checkout claim. The node has no flock(1), so perl
# takes the flock on the shell's own descriptor; the lock goes with the last
# process holding it, so a run that dies inside leaves nothing taken and there
# is no stale lock to break. claim_unlock removes the file while it still holds
# it, so a run that opened the old file finds it gone and opens the new one.
MAC_CLAIM_LOCK=$(cat <<'REMOTE'
claim_path() {
    local key
    key="$(printf '%s' "$1" | cksum | awk '{ print $1 }')" || return 1
    [[ -n "$key" ]] || return 1
    printf '%s' "$HOME/.cache/dusk-regress/source-claim-$key"
}
claim_lock() {
    local lock="$HOME/.cache/dusk-regress/source-claim.lock" rc
    while :; do
        exec 9>>"$lock" || return 1
        rc=0
        perl -MFcntl=:flock -e '
            open(my $fh, ">&=", 9) or exit 2;
            my $until = time + 30;
            until (flock($fh, LOCK_EX | LOCK_NB)) {
                exit 1 if time > $until;
                select(undef, undef, undef, 0.1);
            }
            my @held = stat($fh);
            my @named = stat($ARGV[0]);
            exit(@named && $held[0] == $named[0] && $held[1] == $named[1] ? 0 : 3);
        ' "$lock" || rc=$?
        ((rc == 3)) || return "$rc"
        exec 9>&-
    done
}
claim_unlock() {
    rm -f "$HOME/.cache/dusk-regress/source-claim.lock"
    exec 9>&-
}
REMOTE
)
MAC_SUPERVISOR=$(cat <<'REMOTE'
export -f claim_lock claim_unlock
set -euo pipefail
require_clean_dependency() {
    local changes
    if ! changes="$(git -C "$1" status --porcelain --untracked-files=all --ignore-submodules=none)" || [[ -n "$changes" ]]; then
        echo "error: cannot verify a clean dependency at $1" >&2
        return 1
    fi
}
export -f require_clean_dependency
token=$1
for key in REGRESS_SOURCE REGRESS_DAF REGRESS_CONFIGURE; do
    value=${!key}
    [[ "$value" == /* ]] || printf -v "$key" '%s' "$HOME/$value"
    export "$key"
done
# One checkout has one claim however its path is spelled.
if source_dir="$(cd "$REGRESS_SOURCE" 2>/dev/null && pwd -P)"; then
    REGRESS_SOURCE="$source_dir"
fi
for key in REGRESS_BUILD REGRESS_TEST_BUILD; do
    value=${!key}
    [[ "$value" == /* ]] || printf -v "$key" '%s' "$REGRESS_SOURCE/$value"
    export "$key"
done
umask 077
REGRESS_CLAIM="$(claim_path "$REGRESS_SOURCE")"
export REGRESS_CLAIM
claim_locked=0
if [[ "$REGRESS_CLAIMED" == 1 ]]; then
    claim_lock || { echo "error: could not lock the checkout claim before starting a call" >&2; exit 1; }
    claim_locked=1
    trap claim_unlock EXIT
    holder=""
    if [[ -f "$REGRESS_CLAIM" ]]; then read -r holder <"$REGRESS_CLAIM" || true; fi
    [[ "$holder" == "$token" ]] || {
        echo "error: this run no longer holds $REGRESS_SOURCE (its claim names '${holder:-nobody}'); stopping before it touches the checkout" >&2
        exit 76
    }
fi
slot="$HOME/.cache/dusk-regress/$token"
mkdir -p "$slot/t"
[[ ! -e "$slot/pid" ]] || exit 75
export REGRESS_RUN="$slot" REGRESS_TOKEN="$token"
printf '%s\n' "$REGRESS_SOURCE" >"$slot/source"
if ((${#slot} + 2 <= 62)); then export TMPDIR="$slot/t"; fi
cleanup() {
    rc=$?
    if ((claim_locked)); then claim_unlock; fi
    if ((rc == 0)); then
        rm -f "$slot/pid"
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
pgid=$(ps -o pgid= -p "$$")
pgid=${pgid//[[:space:]]/}
[[ "$pgid" == "$$" ]] || exit 70
printf '%s\n' "$$" >"$slot/pid"
touch "$slot"
if ((claim_locked)); then
    claim_locked=0
    claim_unlock
fi
bash -s
REMOTE
)
MAC_SUPERVISOR="${MAC_CLAIM_LOCK}
${MAC_SUPERVISOR}"

mac_cancel() {
    [[ -s "$MAC_RUN_STATE" ]] || return 0
    local command
    printf -v command 'exec bash -c %q dusk-cancel %q' '
set -euo pipefail
token=$1
slot="$HOME/.cache/dusk-regress/$token"
for ((attempt = 0; attempt < 30; ++attempt)); do
    [[ -s "$slot/pid" ]] && break
    sleep 0.1
done
read -r pid <"$slot/pid" || exit 75
[[ "$pid" =~ ^[0-9]+$ ]] || exit 75
group_alive() {
    ps -ax -o pgid=,stat= | awk -v group="$pid" '\''
        $1 == group && $2 !~ /^Z/ { found = 1 }
        END { exit !found }
    '\''
}
if group_alive; then
    pgid=$(ps -o pgid= -p "$pid")
    pgid=${pgid//[[:space:]]/}
    command=$(ps -ww -o command= -p "$pid")
    [[ "$pgid" == "$pid" && "$command" == *" dusk-regress $token" ]] || exit 75
    kill -TERM -- "-$pid" 2>/dev/null || true
fi
for ((attempt = 0; attempt < 100; ++attempt)); do
    if ! group_alive; then
        rm -f "$slot/pid"
        exit 0
    fi
    sleep 0.1
done
exit 75
' "$MAC_RUN_TOKEN"
    if timeout --foreground 30 ssh "${SSH_OPTS[@]}" "$MAC_HOST" "$command" </dev/null; then
        : >"$MAC_RUN_STATE"
    else
        touch "$MAC_RUN_BLOCKED"
        echo "error: remote runner cancellation was not acknowledged; leaving the Mac checkout in place" >&2
        return 1
    fi
}

mac_interrupt() {
    trap '' INT TERM
    mac_cancel || true
    exit 130
}
trap mac_interrupt INT TERM

DONOR_REV="$(git show "${HEAD_SHA}:DONOR_REV" | tr -d '[:space:]')"
[[ "$DONOR_REV" =~ ^[0-9a-f]{40}$ ]] || regress_die "DONOR_REV does not hold a valid commit"
MAC_DAF_REV="$(git show "${HEAD_SHA}:DAF_REV" | tr -d '[:space:]')"
[[ "$MAC_DAF_REV" =~ ^[0-9a-f]{40}$ ]] || regress_die "DAF_REV does not hold a valid commit"
MAC_RUST="$(git show "${HEAD_SHA}:RUST_TOOLCHAIN" | tr -d '[:space:]')"
[[ "$MAC_RUST" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || regress_die "RUST_TOOLCHAIN does not hold a Rust release"

# mac_run <deadline seconds> <<'REMOTE' ... REMOTE
mac_run() {
    [[ ! -f "$MAC_RUN_BLOCKED" ]] || return 75
    local deadline="$1" command status=0
    printf -v command 'exec env REGRESS_SOURCE=%q REGRESS_DAF=%q REGRESS_CONFIGURE=%q REGRESS_BUILD=%q REGRESS_TEST_BUILD=%q REGRESS_DAF_REV=%q REGRESS_DEDICATED=%q REGRESS_JOBS=%q REGRESS_COMMIT=%q REGRESS_DONOR=%q REGRESS_BRANCH=%q REGRESS_HOST=%q REGRESS_FREE_COLD_GB=%q REGRESS_FREE_WARM_GB=%q REGRESS_CLAIMED=%q REGRESS_RUST=%q REGRESS_REBUILD=%q bash -c %q dusk-regress %q' \
        "$MAC_REPO" "$MAC_DAF" "$MAC_CONFIGURE" "$MAC_BUILD_DIR" "$MAC_TEST_BUILD_DIR" \
        "$MAC_DAF_REV" "$MAC_DEDICATED" "$JOBS" "$HEAD_SHA" "$DONOR_REV" "$REMOTE_BRANCH" \
        "$MAC_HOST" "$FREE_COLD_GB" "$FREE_WARM_GB" "$MAC_CLAIMED" "$MAC_RUST" "${DUSK_REGRESS_REBUILD:-}" \
        "$MAC_SUPERVISOR" "$MAC_RUN_TOKEN"
    printf '%s\n' "$MAC_RUN_TOKEN" >"$MAC_RUN_STATE"
    timeout --foreground "$deadline" ssh "${SSH_OPTS[@]}" "$MAC_HOST" "$command" || status=$?
    # 76: the supervisor found the claim gone before it started anything.
    if ((status == 76)); then
        : >"$MAC_RUN_STATE"
        touch "$MAC_CLAIM_LOST"
    elif ((status != 0)); then
        mac_cancel || return 75
    else
        : >"$MAC_RUN_STATE"
    fi
    return "$status"
}

# Fails when the node's checkout is not back where the run found it, so the
# mac-restore row says so; the exit path tries again until it is.
MAC_RESTORED=0
restore_branch() {
    [[ -n "$MAC_PREV_BRANCH" ]] || return 0
    ((!MAC_RESTORED)) || return 0
    if [[ -f "$MAC_CLAIM_LOST" ]]; then
        echo "error: the checkout is not put back: this run lost its claim on it, so another run has it now" >&2
        return 1
    fi
    if [[ -f "$MAC_RUN_BLOCKED" ]]; then
        echo "error: the node's checkout stays on ${REMOTE_BRANCH}: a call there was never acknowledged" >&2
        return 1
    fi
    # The name comes from the node's own checkout and is spliced into a script
    # the remote bash interprets, so it travels as a bash-quoted word (%q): a
    # ref name may legally contain $, ;, &, | and quotes. abbrev-ref reports
    # HEAD for a detached checkout; that one goes back by commit, not by name.
    local checkout_args label
    if [[ "$MAC_PREV_BRANCH" == HEAD ]]; then
        checkout_args="--detach $(printf '%q' "$MAC_PREV_COMMIT")"
        label="detached ${MAC_PREV_COMMIT:0:12}"
    else
        checkout_args="$(printf '%q' "$MAC_PREV_BRANCH")"
        label="$MAC_PREV_BRANCH"
    fi
    printf '\n--- restoring %s to %s ---\n' "$MAC_HOST" "$label"
    if ! mac_run 600 <<REMOTE; then
set -euo pipefail
cd "\$REGRESS_SOURCE"
git checkout -q ${checkout_args}
git branch -q -D "${REMOTE_BRANCH}" 2>/dev/null || true
$(declare -f regress_drop_added_submodules)
regress_drop_added_submodules "\$REGRESS_COMMIT"
while read -r path sha; do
    [[ -n "\$path" ]] || continue
    git -C "\$path" checkout -q --detach "\$sha" \
        || echo "warn: could not restore submodule \$path to \$sha"
done <<'SUBMODULES'
${MAC_PREV_SUBMODULES}
SUBMODULES
git rev-parse --abbrev-ref HEAD
git submodule status
REMOTE
        echo "error: could not restore ${MAC_HOST} to ${label}" >&2
        return 1
    fi
    MAC_RESTORED=1
}
# Removes the run's folder on the node. Not while a call there is
# unacknowledged: whatever it started may still be writing to it.
MAC_TORN_DOWN=0
# mac_teardown [release]: with release, the run's claim on the checkout goes
# too, which only the exit does: a restore retried there still needs it. The
# status board calls the Air free once no claim is left.
mac_teardown() {
    local release="${1:-0}" command rc=0
    ((!MAC_TORN_DOWN || release)) || return 0
    if [[ -f "$MAC_RUN_BLOCKED" ]]; then
        echo "error: ~/.cache/dusk-regress/${MAC_RUN_TOKEN} stays on the node, and with it the run's claim on the checkout: a call there was never acknowledged" >&2
        return 1
    fi
    printf -v command 'exec bash -c %q dusk-teardown %q %q %q' "${MAC_CLAIM_LOCK}"'
run="$HOME/.cache/dusk-regress/$1"
if [[ "$2" == 0 && "$3" == 1 ]]; then
    claim_lock || exit 1
    trap claim_unlock EXIT
    source_dir="$(cat "$run/source")" || exit 76
    claim="$(claim_path "$source_dir")" || exit 76
    read -r holder <"$claim" && [[ "$holder" == "$1" ]] || exit 76
    echo reporting >>"$claim" || exit 1
fi
if [[ -d "$run" ]]; then
    [[ ! -e "$run/pid" ]] || { echo "error: $run has a pid file, so a call there may still run" >&2; exit 75; }
    rm -rf "$run"
    [[ ! -e "$run" ]] || exit 1
fi
[[ "$2" == 1 ]] || exit 0
claims=("$HOME"/.cache/dusk-regress/source-claim-*)
[[ -f "${claims[0]}" ]] || exit 0
claim_lock || { echo "error: could not take the claim lock within 30 s; the claim of this run stays" >&2; exit 1; }
for claim in "${claims[@]}"; do
    [[ -f "$claim" ]] || continue
    holder=""
    read -r holder <"$claim" || true
    [[ "$holder" != "$1" ]] || rm -f "$claim"
done
claim_unlock
' "$MAC_RUN_TOKEN" "$release" "$REPORT"
    timeout --foreground 120 ssh "${SSH_OPTS[@]}" "$MAC_HOST" "$command" </dev/null || rc=$?
    if ((rc == 76)); then touch "$MAC_CLAIM_LOST"; fi
    ((rc == 0)) || return 1
    MAC_TORN_DOWN=1
}
# While the checkout is not back, the run keeps its folder and claim, so no
# other run takes the checkout from under the retry at exit. A run that lost
# its claim has nothing to keep them for. A restore retried here runs through
# mac_run, which makes the run's folder again, so the teardown runs again after.
restore_pending() {
    [[ -n "$MAC_PREV_BRANCH" ]] && ((!MAC_RESTORED)) && [[ ! -f "$MAC_CLAIM_LOST" ]]
}
# The copy of the output and the feed that follows it end by themselves once the
# output is over. A helper that hangs with the output open, or a node that stopped
# reading, would put that off for good.
mac_board_end() {
    [[ -n "$MAC_BOARD_PID" ]] || return 0
    exec >&3 3>&-
    local attempt
    for ((attempt = 0; attempt < 100; ++attempt)); do
        kill -0 "$MAC_COPY_PID" 2>/dev/null || kill -0 -- "-$MAC_BOARD_PID" 2>/dev/null || return 0
        sleep 0.1
    done
    kill -KILL -- "$MAC_COPY_PID" "-$MAC_BOARD_PID" 2>/dev/null || true
}
MAC_SUMMARISED=0
mac_summary() {
    MAC_SUMMARISED=1
    regress_summary "regress mac"
}
mac_cleanup() {
    ((MAC_SUMMARISED)) || printf '\nregress mac: stopped\n'
    ((MAC_REPORTED)) || mac_report error "The run on the Mac stopped before its end" || true
    if restore_pending; then
        restore_branch || true
        MAC_TORN_DOWN=0
    fi
    if restore_pending; then
        echo "error: ~/.cache/dusk-regress/${MAC_RUN_TOKEN} and the run's claim stay on the node: its checkout is not back where the run found it. Put it back by hand, then scripts/regress.sh clean mac removes both; until then the claim keeps other runs off the checkout for ten minutes after the folder was last written" >&2
    else
        mac_teardown 1 || true
    fi
    mac_board_end
    rm -f "$MAC_RUN_STATE" "$MAC_RUN_BLOCKED" "$MAC_CLAIM_LOST" "$MAC_BOARD_LOG"
}
MAC_COPY_PID=""
MAC_BOARD_PID=""
MAC_BOARD_LOG="${MAC_RUN_STATE}.log"
trap mac_cleanup EXIT

# Two source runs in one checkout move it under each other, so a run claims the
# checkout here, before it pushes or checks anything out, and refuses one that
# another live run holds. The claim is a file naming the run's folder, read and
# written only under claim_lock, so of two runs started in the same second the
# second finds the first's claim. A holder is live while its folder's pid names
# a live process group, whose leader still runs that run or has gone while
# what it started runs on, or while its folder was written in the last 600 s,
# which covers the gap between two calls; ages come from stat, since BSD find
# -mmin rounds up. A run from an older runner writes no claim (nor a source
# file in its folder) and counts only while a call of it is in flight.
leg_preflight() {
    local MAC_TEST_BUILD_DIR="$MAC_TEST_BUILD_DIR"
    ((HANDS_ON == 0)) || MAC_TEST_BUILD_DIR="$MAC_BUILD_DIR"
    mac_run 180 <<'REMOTE'
set -euo pipefail
export PATH="$HOME/bin:$PATH"
echo "macOS $(sw_vers -productVersion), $(uname -m)"
base="$HOME/.cache/dusk-regress"
group_alive() {
    ps -ax -o pgid=,stat= | awk -v group="$1" '$1 == group && $2 !~ /^Z/ { found = 1 } END { exit !found }'
}
age() {
    local m
    m="$(stat -c %Y "$1" 2>/dev/null || stat -f %m "$1" 2>/dev/null)" || return 1
    [[ "$m" =~ ^[0-9]+$ ]] || return 1
    echo $(($(date +%s) - m))
}
running_in() {
    local pid="" command
    [[ -s "$1/pid" ]] && read -r pid <"$1/pid"
    [[ "$pid" =~ ^[0-9]+$ ]] && group_alive "$pid" || return 1
    command="$(ps -ww -o command= -p "$pid" 2>/dev/null || true)"
    [[ -z "$command" || "$command" == *" dusk-regress ${1##*/}" ]] && echo "$pid"
}
claim_lock || { echo "error: could not take $base/source-claim.lock within 30 s" >&2; exit 1; }
trap claim_unlock EXIT
for other in "$base"/regress-*; do
    [[ -d "$other" && "$other" != "$REGRESS_RUN" && ! -f "$other/source" ]] || continue
    if pid="$(running_in "$other")"; then
        echo "error: a run of an older runner is live on the node: ${other##*/} (process group $pid); this run leaves the checkout alone" >&2
        exit 1
    fi
done
holder=""
if [[ -f "$REGRESS_CLAIM" ]]; then read -r holder <"$REGRESS_CLAIM" || true; fi
if [[ -n "$holder" && "$holder" != "$REGRESS_TOKEN" ]]; then
    holder_age="$(age "$base/$holder" || echo 999999)"
    # The final GitHub status follows the cleanup check, when the run folder
    # is gone. Keep the claim until exit, with the same timeout on a crash.
    if grep -qx reporting "$REGRESS_CLAIM"; then
        holder_age="$(age "$REGRESS_CLAIM" || echo 999999)"
    fi
    if pid="$(running_in "$base/$holder")" || ((holder_age <= 600)); then
        echo "error: another source run holds $REGRESS_SOURCE: $holder (${pid:+process group $pid, }last active ${holder_age} s ago); this run leaves the checkout alone" >&2
        exit 1
    fi
    echo "taking over the claim of $holder, whose run is gone"
fi
printf '%s\n' "$REGRESS_TOKEN" >"$REGRESS_CLAIM"
claim_unlock
trap - EXIT
echo "claimed $REGRESS_SOURCE for this run"
cd "$REGRESS_SOURCE"
require_clean_dependency "$REGRESS_DAF"
for dir in "$REGRESS_BUILD" "$REGRESS_TEST_BUILD"; do
    donor="$dir/_deps/dusk-plugins"
    [[ ! -e "$donor/.git" ]] || require_clean_dependency "$donor"
done
if [[ "$REGRESS_DEDICATED" == 1 ]]; then
    [[ "$(git config --bool dusk.validationWorktree || true)" == true ]] || {
        echo "error: dedicated Mac source is not marked as a validation worktree" >&2
        exit 1
    }
    [[ -x "$REGRESS_CONFIGURE" ]] || {
        echo "error: dedicated configure helper is not executable: $REGRESS_CONFIGURE" >&2
        exit 1
    }
    [[ "$(git -C "$REGRESS_DAF" rev-parse HEAD)" == "$REGRESS_DAF_REV" ]] || {
        echo "error: dedicated DAF does not match $REGRESS_DAF_REV" >&2
        exit 1
    }
fi
# Submodule pointers are handled separately (they get synced to the pushed
# commit and put back afterwards), so they must not count as local dirt. Edits
# inside a submodule's own worktree would be lost by that sync, so they do.
if [[ -n "$(git status --porcelain --ignore-submodules=all)" ]]; then
    echo "error: $REGRESS_HOST:$REGRESS_SOURCE has local modifications; commit or clean it first" >&2
    git status --short --ignore-submodules=all >&2
    exit 1
fi
if [[ -n "$(git submodule foreach --recursive --quiet 'git status --porcelain' 2>/dev/null)" ]]; then
    echo "error: $REGRESS_HOST:$REGRESS_SOURCE has modified submodule worktrees; commit or clean them first" >&2
    git submodule foreach --recursive --quiet 'git status --short | sed "s|^|  $path: |"' >&2
    exit 1
fi
free_kb="$(df -k "$HOME" | awk 'NR == 2 { print $4 }')"
kind=warm
want="$REGRESS_FREE_WARM_GB"
if [[ ! -f "$REGRESS_BUILD/CMakeCache.txt" || ! -f "$REGRESS_TEST_BUILD/CMakeCache.txt" ]]; then
    kind=cold
    want="$REGRESS_FREE_COLD_GB"
fi
free_gb="$(awk -v k="$free_kb" 'BEGIN { printf "%.1f", k / 1048576 }')"
if ((free_kb < want * 1048576)); then
    echo "error: $HOME has $free_gb GB free; a $kind run needs $want GB" >&2
    exit 1
fi
echo "$HOME has $free_gb GB free; a $kind run needs $want GB"
# AccessKit is built with the Rust release in RUST_TOOLCHAIN, through rustup.
rustup="$HOME/.cargo/bin/rustup"
if ! rust="$(RUSTUP_AUTO_INSTALL=0 "$rustup" run "$REGRESS_RUST" rustc --version 2>/dev/null)"; then
    echo "error: Rust $REGRESS_RUST is not installed on the node; run: $rustup toolchain install $REGRESS_RUST --profile minimal" >&2
    exit 1
fi
echo "$rust"
echo "tests write to ${TMPDIR:-the default TMPDIR of the node}"
echo "regress:source $(pwd -P)"
echo "regress:branch $(git rev-parse --abbrev-ref HEAD)"
echo "regress:commit $(git rev-parse HEAD)"
git submodule status | awk '{ gsub(/^[-+U]/, "", $1); print "regress:submodule", $2, $1 }'
REMOTE
}

leg_push() {
    git push --force "ssh://${MAC_HOST}${MAC_REMOTE_REPO}" \
        "${HEAD_SHA}:refs/heads/${REMOTE_BRANCH}"
}

leg_checkout() {
    mac_run 900 <<'REMOTE'
set -euo pipefail
cd "$REGRESS_SOURCE"
git checkout -q "$REGRESS_BRANCH"
[[ "$(git rev-parse HEAD)" == "$REGRESS_COMMIT" ]] || {
    echo "error: mac checkout $(git rev-parse HEAD) != pushed $REGRESS_COMMIT" >&2; exit 1; }
git submodule update --init --recursive
git log --oneline -1
git submodule status
REMOTE
}

# A dedicated DAF checkout is only verified; the legacy node's is moved to
# DAF_REV and left there.
leg_daf() {
    mac_run 900 <<'REMOTE'
set -euo pipefail
cd "$REGRESS_DAF"
require_clean_dependency "$REGRESS_DAF"
before="$(git rev-parse HEAD)"
if [[ "$REGRESS_DEDICATED" != 1 && "$before" != "$REGRESS_DAF_REV" ]]; then
    git cat-file -e "$REGRESS_DAF_REV^{commit}" 2>/dev/null \
        || git fetch -q origin "$REGRESS_DAF_REV"
    git -c advice.detachedHead=false checkout -q --detach "$REGRESS_DAF_REV"
fi
[[ "$(git rev-parse HEAD)" == "$REGRESS_DAF_REV" ]] || {
    echo "error: DAF is at $(git rev-parse HEAD), DAF_REV is $REGRESS_DAF_REV" >&2; exit 1; }
echo "DAF $REGRESS_DAF_REV (was $before)"
REMOTE
}

# Configure fetches the donor at DONOR_REV into each tree's _deps. A cached
# DUSK_PLUGINS_PATH would build whatever that checkout holds instead, and a
# failure would then read as a Dusk Studio regression.
leg_donor_check() {
    # A hands-on run configures and builds the app's tree alone.
    local MAC_TEST_BUILD_DIR="$MAC_TEST_BUILD_DIR"
    ((HANDS_ON == 0)) || MAC_TEST_BUILD_DIR="$MAC_BUILD_DIR"
    mac_run 120 <<'REMOTE'
set -euo pipefail
rc=0
trees=("$REGRESS_BUILD")
[[ "$REGRESS_TEST_BUILD" == "$REGRESS_BUILD" ]] || trees+=("$REGRESS_TEST_BUILD")
for dir in "${trees[@]}"; do
    cached="$(sed -n 's/^DUSK_PLUGINS_PATH:[^=]*=//p' "$dir/CMakeCache.txt" | head -1)"
    if [[ -n "$cached" ]]; then
        echo "error: $dir builds the donor from DUSK_PLUGINS_PATH='$cached', not DONOR_REV" >&2
        rc=1
        continue
    fi
    require_clean_dependency "$dir/_deps/dusk-plugins"
    head="$(git -C "$dir/_deps/dusk-plugins" rev-parse HEAD 2>/dev/null || true)"
    if [[ "$head" != "$REGRESS_DONOR" ]]; then
        echo "error: $dir/_deps/dusk-plugins is at '${head:-nothing}', DONOR_REV is $REGRESS_DONOR" >&2
        rc=1
        continue
    fi
    echo "$dir: donor at DONOR_REV ${REGRESS_DONOR:0:8}"
done
exit "$rc"
REMOTE
}

leg_configure_app() {
    mac_run 1800 <<'REMOTE'
set -euo pipefail
bash "$REGRESS_SOURCE/scripts/regress/mac/configure.sh" "$REGRESS_BUILD" "-DDAF_PATH=$REGRESS_DAF" -UDUSK_PLUGINS_PATH
REMOTE
}

leg_configure_tests() {
    mac_run 1800 <<'REMOTE'
set -euo pipefail
bash "$REGRESS_SOURCE/scripts/regress/mac/configure.sh" "$REGRESS_TEST_BUILD" "-DDAF_PATH=$REGRESS_DAF" -UDUSK_PLUGINS_PATH -DDUSKSTUDIO_BUILD_TESTS=ON
REMOTE
}

leg_build_app() {
    mac_run 5400 <<'REMOTE' || return 1
set -euo pipefail
export PATH="$HOME/bin:$PATH"
cd "$REGRESS_SOURCE"
cmake --build "$REGRESS_BUILD" ${REGRESS_REBUILD:+--clean-first} -j"$REGRESS_JOBS"
REMOTE
    # Recheck the claim before launching anything the build produced.
    mac_run 120 <<'REMOTE'
set -euo pipefail
export PATH="$HOME/bin:$PATH"
cd "$REGRESS_SOURCE"
app="$REGRESS_BUILD/DuskStudio_artefacts/Release/DuskStudio.app/Contents/MacOS"
for binary in "$app/DuskStudio" "$app/dusk-studio-plugin-host"; do
    otool -l "$binary" | grep -E 'minos +11\.0' >/dev/null || {
        echo "error: $binary does not run on macOS 11" >&2; exit 1; }
done
"$app/DuskStudio" --version
REMOTE
}

leg_build_tests() {
    mac_run 5400 <<'REMOTE'
set -euo pipefail
export PATH="$HOME/bin:$PATH"
cd "$REGRESS_SOURCE"
if [[ "$REGRESS_BUILD" -ef "$REGRESS_TEST_BUILD" ]]; then unset REGRESS_REBUILD; fi
cmake --build "$REGRESS_TEST_BUILD" ${REGRESS_REBUILD:+--clean-first} --target dusk-studio-tests -j"$REGRESS_JOBS"
REMOTE
}

leg_ctest() {
    mac_run 1800 <<'REMOTE'
set -euo pipefail
export PATH="$HOME/bin:$PATH"
cd "$REGRESS_SOURCE"
ctest --test-dir "$REGRESS_TEST_BUILD" --no-tests=error --output-on-failure --parallel 4
REMOTE
}

# No GNU timeout on the node, so the self-test runs behind a marker-file poll.
leg_selftest() {
    mac_run 600 <<'REMOTE'
set -euo pipefail
BIN="$REGRESS_BUILD/DuskStudio_artefacts/Release/DuskStudio.app/Contents/MacOS/DuskStudio"
[[ -x "$BIN" ]] || { echo "error: self-test binary missing: $BIN" >&2; exit 1; }
export DUSKSTUDIO_CLAP_STATE_FIXTURE="$REGRESS_TEST_BUILD/dusk-studio-multi-bus-clap-fixture.clap"
[[ -f "$DUSKSTUDIO_CLAP_STATE_FIXTURE" ]] || { echo "error: missing Clone Track fixture" >&2; exit 1; }
RC_FILE="$(mktemp -t duskstudio-selftest-rc)"
LOG_FILE="$(mktemp -t duskstudio-selftest-log)"
PID_FILE="$(mktemp -t duskstudio-selftest-pid)"
CHILD=""
# However the remote shell ends - done, timed out, or dropped with the ssh
# session - the app goes and so do its files.
cleanup() {
    APP_PID="$(cat "$PID_FILE" 2>/dev/null || true)"
    if [[ -n "$APP_PID" && ! -f "$RC_FILE" ]]; then kill -9 "$APP_PID" 2>/dev/null || true; fi
    if [[ -n "$CHILD" ]]; then wait "$CHILD" 2>/dev/null || true; fi
    rm -f "$RC_FILE" "$LOG_FILE" "$PID_FILE"
}
trap cleanup EXIT
trap 'exit 129' HUP INT TERM
rm -f "$RC_FILE"
# The subshell records the app's own pid: killing the subshell alone would
# orphan a hung DuskStudio.
(
    set +e
    DUSKSTUDIO_RUN_SELFTEST=1 "$BIN" >"$LOG_FILE" 2>&1 &
    APP=$!
    echo "$APP" >"$PID_FILE"
    wait "$APP"
    APP_RC=$?
    echo "$APP_RC" >"$RC_FILE"
) &
CHILD=$!
WAITED_FROM=$SECONDS
while [[ ! -f "$RC_FILE" ]]; do
    if (( SECONDS - WAITED_FROM >= 420 )); then
        APP_PID="$(cat "$PID_FILE" 2>/dev/null || true)"
        [[ -n "$APP_PID" ]] && kill -9 "$APP_PID" 2>/dev/null || true
        wait "$CHILD" 2>/dev/null || true
        echo "error: self-test still running after 420 s" >&2
        sed 's/^/  /' "$LOG_FILE" >&2
        exit 124
    fi
    sleep 0.2
done
wait "$CHILD" 2>/dev/null || true
RC="$(cat "$RC_FILE")"
grep -E '^\[(PASS|FAIL|SKIP|OK)\]|^Total' "$LOG_FILE" || sed 's/^/  /' "$LOG_FILE"
if [[ "$RC" == 0 ]]; then
    grep -q '^\[OK\] Clone track native insert:' "$LOG_FILE" && grep -Fxq '=== End of Self-Test ===' "$LOG_FILE" || {
        echo "error: incomplete self-test or no Clone Track result" >&2; exit 1; }
    if grep -q '^\[FAIL\]' "$LOG_FILE"; then exit 1; fi
fi
exit "$RC"
REMOTE
}

leg_ipc_selftest() {
    mac_run 180 <<'REMOTE'
set -euo pipefail
perl -e 'alarm shift @ARGV; exec @ARGV' 90 env DUSKSTUDIO_RUN_IPC_SELFTEST=1 \
    "$REGRESS_BUILD/DuskStudio_artefacts/Release/DuskStudio.app/Contents/MacOS/DuskStudio"
REMOTE
}

mac_screen_locked() {
    ssh "${SSH_OPTS[@]}" "$MAC_HOST" 'ioreg -n Root -d1 | grep -q "CGSSessionScreenIsLocked\"=Yes"'
}

mac_unlock_screen() {
    mac_screen_locked || return 0
    "${DUSK_REGRESS_VNC_PYTHON:-${XDG_DATA_HOME:-$HOME/.local/share}/dusk-regress/vnc/bin/python}" \
        "${REPO_ROOT}/scripts/regress/mac/vnc.py" --host "${MAC_HOST##*@}" --user "${MAC_HOST%%@*}" unlock 2>/dev/null || true
    ! mac_screen_locked
}

# The node's own screen shows the run, through mac/status-board.js. The board reads
# the run's own feed there, board/<token>.feed: the lines of this script's output
# that say how far it is, each behind the second it came at. A feed that breaks off
# before the runner has said how the run ended says so in its last line. An attempt
# that ended in its preflight leaves the screen to a run that still holds its
# checkout, and only a run that needs the desktop keeps the screen from locking.
mac_board_feed() {
    local command
    ssh "${SSH_OPTS[@]}" "$MAC_HOST" 'mkdir -p ~/.cache/dusk-regress/board && cat >~/.cache/dusk-regress/board/status-board.js' \
        <"${REPO_ROOT}/scripts/regress/mac/status-board.js" || return 0
    printf -v command 'exec bash -c %q dusk-board %q %q %q' '
cd ~/.cache/dusk-regress/board || exit
[[ "$2" == 0 ]] || ! grep -qvx "$1" ../source-claim-* || exit 0
for old in *.feed; do [[ -d "../${old%.feed}" ]] || rm -f "$old"; done
pkill -f "^osascript .*status-board.js "
: >"$1.feed"
nohup osascript -l JavaScript status-board.js "${PWD%/board}" "$1" >board.log 2>&1 &
if [[ "$3" == 1 ]]; then caffeinate -d -i -u -s -w $$ & fi
cat >>"$1.feed"
grep -q " regress mac: " "$1.feed" || echo "$(date +%s) regress mac: lost" >>"$1.feed"
' "$MAC_RUN_TOKEN" "$preflight_rc" "$((HANDS_ON || GUI))"
    {
        printf '%s commit %s\n%s plan %s\n' "$EPOCHSECONDS" "$HEAD_SHORT" "$EPOCHSECONDS" "$1"
        tail -n +1 -s 0.2 -f --pid="$MAC_COPY_PID" "$MAC_BOARD_LOG" \
            | grep --line-buffered -E '^--- [a-z-]+ ---$|^\[(PASS|FAIL|SKIP|WARN)\] [a-z-]+ +[0-9]+s|^\[[0-9]+/[0-9]+\]|^ *[0-9]+/[0-9]+ Test |^regress mac: ' \
            | while IFS= read -r line; do printf '%s %s\n' "$EPOCHSECONDS" "${line:0:80}"; done
    } | ssh "${SSH_OPTS[@]}" "$MAC_HOST" "$command"
}
# The run never waits for the board: the copy of its output only writes a file here,
# and the feed follows that file at the node's pace, in a process group of its own so
# that all of it can be stopped. Neither holds the host lock, and the feed does not
# hold the run's own output. The copy outlives a Ctrl-C (tee -i: bash does not pass on
# an ignored INT here), or the clean-up would end at its first line.
mac_board_start() {
    : >"$MAC_BOARD_LOG"
    exec 3>&1
    exec > >(trap '' INT TERM HUP; regress_host_unlock; exec tee -ip "$MAC_BOARD_LOG" >&3 3>&-)
    MAC_COPY_PID=$!
    set -m
    (regress_host_unlock; mac_board_feed "$1") </dev/null >/dev/null 2>&1 3>&- &
    MAC_BOARD_PID=$!
    set +m
    disown "$MAC_BOARD_PID" 2>/dev/null || true
}

# leg_suite <window|engine> <seconds>. The fixtures come out of the test tree: every
# fixture target is a dependency of dusk-studio-tests.
leg_suite() {
    local awake=""
    if [[ "$1" == window ]]; then
        mac_unlock_screen || { echo "error: the Mac's screen is locked and did not unlock" >&2; return 1; }
        awake='caffeinate -d -i -u -s -w $$ &'
    fi
    mac_run "$(($2 + 300))" <<REMOTE
set -euo pipefail
export PATH="\$HOME/bin:\$PATH"
cd "\$REGRESS_SOURCE"
${awake}
DUSK_REGRESS_GUI_BUDGET=$2 bash scripts/regress/mac-suite.sh \\
    "\$REGRESS_BUILD/DuskStudio_artefacts/Release/DuskStudio.app/Contents/MacOS/DuskStudio" \\
    "\$REGRESS_TEST_BUILD:\$REGRESS_SOURCE/tests/fixtures" $1 "\$REGRESS_RUN/$1-suite"
REMOTE
}
# The status holds 140 characters. Keep the details of both suites for release.
MAC_RETRIES=0
MAC_RESTARTS=0
MAC_WARNINGS=()
MAC_PROMPT_LOG=""
# mac_suite_leg <leg> <window|engine> <seconds>
mac_suite_leg() {
    printf '\n--- %s ---\n' "$1"
    local start=$SECONDS log rc=0 note line
    log="$(mktemp "${TMPDIR:-/tmp}/duskstudio-mac-$2-suite.XXXXXX")"
    leg_suite "$2" "$3" 2>&1 | tee "$log" || rc=$?
    note="$(sed -n 's/^=== scenarios: \(.*\) ===$/\1/p' "$log" | tail -1)"
    if [[ -z "$note" ]]; then note="no result"; rc=1; fi
    if [[ "$2" == window && -n "$MAC_PROMPT_LOG" ]]; then
        sed -n 's/^\[PERMISSION\] //p' "$log" >>"$MAC_PROMPT_LOG" || rc=1
    fi
    while IFS= read -r line; do
        case "$line" in
            "[UNSTEADY] "*) ((++MAC_RETRIES)) ;;
            "[RESTARTED] "*) ((++MAC_RESTARTS)) ;;
            *) continue ;;
        esac
        MAC_WARNINGS+=("$2: $line")
        note+=", $line"
    done <"$log"
    if ((rc == 0)); then
        rm -f "$log"
        regress_record "$1" PASS "$((SECONDS - start))" "$note"
    else
        regress_record "$1" FAIL "$((SECONDS - start))" "${note}; kept in ${log}"
    fi
}

# shellcheck source=scripts/regress/real-input-host.sh
source "${REPO_ROOT}/scripts/regress/real-input-host.sh"
mac_desktop() {
    [[ ! -e "$MAC_CLAIM_LOST" && ! -e "$MAC_RUN_BLOCKED" ]] || return 1
    mac_run 45 <<'REMOTE' || return 1
set -euo pipefail
cd "$REGRESS_SOURCE"
[[ "$(git rev-parse HEAD)" == "$REGRESS_COMMIT" ]]
REMOTE
    local python="${DUSK_REGRESS_VNC_PYTHON:-${XDG_DATA_HOME:-$HOME/.local/share}/dusk-regress/vnc/bin/python}"
    [[ -x "$python" ]] || python=python3
    local build="$MAC_BUILD_DIR"
    [[ "$build" == /* ]] || build="${MAC_REMOTE_REPO}/${build}"
    local rc=0 log
    real_input_host "$python" mac "$MAC_HOST" \
        "${build}/DuskStudio_artefacts/Release/DuskStudio.app" \
        "${MAC_REMOTE_REPO}/tests/fixtures" "$@" || rc=$?
    if [[ -s "$REAL_INPUT_WORK/prompts.log" ]]; then
        log="$(mktemp "${TMPDIR:-/tmp}/dusk-mac-prompts.${HEAD_SHORT}.XXXXXX")" || return 1
        cp "$REAL_INPUT_WORK/prompts.log" "$log" || return 1
        MAC_PROMPT_LOG="$log"
        echo "Mac permission log: $log"
    elif ((rc == 0)); then
        echo "error: missing Mac permission log" >&2
        return 1
    fi
    return "$rc"
}
# macOS asks once for each build whether it may use the microphone, and without a yes
# the cases that record have no input.
leg_microphone() {
    REAL_INPUT_WORK="$(mktemp -d "${TMPDIR:-/tmp}/dusk-mac-microphone.XXXXXX")"
    mac_desktop --microphone-only || { echo "see ${REAL_INPUT_WORK}" >&2; return 1; }
    rm -rf "$REAL_INPUT_WORK"
}

echo "Dusk Studio regression - mac"
echo "node    $MAC_HOST"
echo "commit  ${HEAD_SHORT} -> ${REMOTE_BRANCH}"
echo "donor   ${DONOR_REV}"
echo "jobs    -j${JOBS}"

printf '\n--- mac-preflight ---\n'
preflight_start=$SECONDS
preflight_out=""
preflight_rc=0
preflight_out="$(leg_preflight)" || preflight_rc=$?
# Not for a run that was refused the checkout: the board belongs to the run that has it.
if grep -q '^claimed ' <<<"$preflight_out"; then
    if ((REPORT)); then
        if ((preflight_rc == 0)) && [[ -z "${DUSK_REGRESS_REBUILD:-}" && -f "$MAC_PASSED" ]] &&
                read -r tested run counts <"$MAC_PASSED" && mac_can_reuse "$tested" "$run" "$counts"; then
            mac_teardown || regress_die "could not retain the Mac checkout for the cached report"
            MAC_REPORT_ID="$run"
            mac_report success "${counts}; same files as ${tested:0:12}"
            echo "regress mac: ${HEAD_SHORT} has the files of ${tested:0:12}, which passed; GitHub has the result"
            MAC_SUMMARISED=1
            exit 0
        fi
        MAC_REPORTED=0
        rm -f "$MAC_PASSED"
        mac_report pending "Running on the Mac"
    fi
    if ((HANDS_ON)); then
        mac_board_start "push-head build-app real-input mac-restore"
    elif ((GUI)); then
        mac_board_start "push-head build-app build-tests ctest selftest scenarios ipc-selftest microphone scenarios-gui mac-restore"
    else
        mac_board_start "push-head build-app build-tests ctest selftest scenarios mac-restore"
    fi
fi
printf '%s\n' "$preflight_out"
if ((preflight_rc == 0)); then
    MAC_CLAIMED=1
    MAC_REMOTE_REPO="$(sed -n 's/^regress:source //p' <<<"$preflight_out" | head -1)"
    MAC_PREV_BRANCH="$(sed -n 's/^regress:branch //p' <<<"$preflight_out" | head -1)"
    MAC_PREV_COMMIT="$(sed -n 's/^regress:commit //p' <<<"$preflight_out" | head -1)"
    MAC_PREV_SUBMODULES="$(sed -n 's/^regress:submodule //p' <<<"$preflight_out")"
    [[ -n "$MAC_REMOTE_REPO" && -n "$MAC_PREV_BRANCH" && -n "$MAC_PREV_COMMIT" ]] \
        || regress_die "preflight did not report the source directory, branch and commit"
    regress_record "mac-preflight" "PASS" "$((SECONDS - preflight_start))" \
        "was on ${MAC_PREV_BRANCH}"
else
    regress_record "mac-preflight" "FAIL" "$((SECONDS - preflight_start))" \
        "exit ${preflight_rc}"
    ((MAC_REPORTED)) || mac_report failure "Did not pass on the Mac: mac-preflight"
    mac_summary || true
    exit 1
fi

# A board is no reason to unlock the screen; a run that needs the desktop is.
if ((HANDS_ON || GUI)); then mac_unlock_screen; else ! mac_screen_locked; fi \
    || regress_note "the Mac's screen is locked, so its status board stays hidden"

# A failed checkout or build can leave a runnable binary from a different commit.
build_leg() {
    if regress_failed; then
        regress_skip "$1" "an earlier build step failed"
    else
        regress_leg "$@"
    fi
}
build_leg "push-head" leg_push
build_leg "mac-checkout" leg_checkout
build_leg "daf-revision" leg_daf
build_leg "configure-app" leg_configure_app
((HANDS_ON)) || build_leg "configure-tests" leg_configure_tests
build_leg "donor-check" leg_donor_check
build_leg "build-app" leg_build_app
((HANDS_ON)) || build_leg "build-tests" leg_build_tests
if regress_failed; then
    regress_skip "tests" "the build of ${HEAD_SHORT} did not complete"
elif ((HANDS_ON)); then
    real_input_leg mac_desktop
else
    regress_leg "ctest" leg_ctest
    regress_leg "selftest" leg_selftest
    mac_suite_leg scenarios engine 900

    if ((GUI)); then
        regress_leg "ipc-selftest" leg_ipc_selftest
        regress_leg "microphone" leg_microphone
        if [[ "${REGRESS_LEG_STATUS[-1]}" == PASS ]]; then
            mac_suite_leg scenarios-gui window 2700
        else
            regress_skip "scenarios-gui" "microphone access was not confirmed"
        fi
    else
        regress_skip "ipc-selftest" "--report and --gui-scenarios run it"
        regress_skip "scenarios-gui" "--report and --gui-scenarios run it"
    fi
fi

regress_leg "mac-restore" restore_branch

# The warm trees stay and the run's folder goes, pass or fail, and their sizes
# and the node's free space end the table.
leg_footprint() {
    mac_run 600 <<'REMOTE'
set -euo pipefail
for dir in "$REGRESS_BUILD" "$REGRESS_TEST_BUILD"; do
    [[ -d "$dir" ]] && echo "regress:tree $(du -sk "$dir" | cut -f1) ${dir##*/}"
done
echo "regress:run $(du -sk "$REGRESS_RUN" | cut -f1)"
echo "regress:free $(df -k "$HOME" | awk 'NR == 2 { print $4 }')"
REMOTE
}
mac_footprint_leg() {
    printf '\n--- footprint ---\n'
    local start=$SECONDS out rc=0 trees="" kb name run_kb free_kb
    out="$(leg_footprint 2>&1)" || rc=$?
    grep -v '^regress:' <<<"$out" || true
    while read -r kb name; do
        trees="${trees}${trees:+, }${name} $(regress_gb "$((kb * 1024))")"
    done < <(sed -n 's/^regress:tree //p' <<<"$out")
    run_kb="$(sed -n 's/^regress:run //p' <<<"$out")"
    free_kb="$(sed -n 's/^regress:free //p' <<<"$out")"
    if restore_pending; then
        regress_record footprint FAIL "$((SECONDS - start))" "the run's folder is kept: the checkout is not back yet, and the exit tries again"
    elif ((rc != 0)) || [[ ! "$free_kb" =~ ^[0-9]+$ ]]; then
        mac_teardown || true
        regress_record footprint FAIL "$((SECONDS - start))" "exit ${rc}"
    elif ! mac_teardown; then
        regress_record footprint FAIL "$((SECONDS - start))" "the run's folder ~/.cache/dusk-regress/${MAC_RUN_TOKEN} was not removed"
    else
        regress_record footprint PASS "$((SECONDS - start))" \
            "warm trees ${trees:-none}; run folder $(regress_gb "$((${run_kb:-0} * 1024))") removed; $(regress_gb "$((free_kb * 1024))") free"
    fi
}
mac_footprint_leg

# A leg that was skipped proved nothing, so it does not count as passed here.
leg_report() {
    local i not_passed="" window=""
    for i in "${!REGRESS_LEG_NAME[@]}"; do
        [[ "${REGRESS_LEG_STATUS[$i]}" == PASS ]] || not_passed+="${not_passed:+, }${REGRESS_LEG_NAME[$i]}"
        [[ "${REGRESS_LEG_NAME[$i]}" != scenarios-gui ]] || window="${REGRESS_LEG_NOTE[$i]%%, \[*}"
    done
    if [[ -n "$not_passed" ]]; then
        mac_report failure "Did not pass on the Mac: ${not_passed}"
        return
    fi
    local counts="$MAC_RETRIES on second try, $MAC_RESTARTS restarts" saved
    mkdir -p "${MAC_PASSED%/*}" || return 1
    saved="$(mktemp "${MAC_PASSED}.XXXXXX")" || return 1
    if ! printf '%s\n' "$HEAD_SHA $MAC_REPORT_ID $counts" "${MAC_WARNINGS[@]}" >"$saved" || ! mv -f "$saved" "$MAC_PASSED"; then
        rm -f "$saved"
        return 1
    fi
    mac_report success "${counts}; $((SECONDS / 60)) min; window cases: ${window}" \
        || { echo "error: GitHub did not take the result; run this again, it only sends it" >&2; return 1; }
}
if ((REPORT)); then regress_leg "report" leg_report; fi

mac_summary
