#!/usr/bin/env bash
# What GitHub's Windows machines cannot do: the real-input cases, with the win11
# guest's own mouse and keyboard, on the app GitHub built from this commit. The
# guest compiles nothing.
#
#   scripts/regress.sh hands-on windows [--run <windows-tests.yml run id>]
#
# The app and the fixture plug-ins come from the newest windows-tests.yml run of
# HEAD that has them, or from the run --run names. They go into a folder of
# their own in the guest, which the run removes when it ends, pass or fail.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/regress/common.sh
source "${REPO_ROOT}/scripts/regress/common.sh"
# shellcheck source=scripts/regress/real-input-host.sh
source "${REPO_ROOT}/scripts/regress/real-input-host.sh"
REGRESS_PLATFORM=windows

WIN_HOST="${DUSK_REGRESS_WIN_HOST:-marc@192.168.122.85}"
export DUSK_REGRESS_WIN_KEY="${DUSK_REGRESS_WIN_KEY:-${HOME}/.ssh/dusk_winvm}"
WIN_VM="${DUSK_REGRESS_WIN_VM:-win11}"
WIN_DIR='C:\Users\marc\dusk-hands-on'
REPO_SLUG="${DUSK_REGRESS_REPO:-dusk-audio/dusk-studio}"
SSH_OPTS=(-i "$DUSK_REGRESS_WIN_KEY" -o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=30)
RUN_ID=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --run)
            [[ "${2:-}" =~ ^[0-9]+$ ]] || regress_die "--run needs a workflow run id"
            RUN_ID="$2"
            shift 2
            ;;
        *) regress_die "unknown option '$1' for hands-on windows" ;;
    esac
done
regress_require ssh scp git gh virsh tar flock
regress_workstation_lock || exit 1
regress_host_lock windows shared || regress_die "could not take the windows host lock"
cd "$REPO_ROOT"
HEAD_SHA="$(git rev-parse HEAD)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/dusk-hands-on.XXXXXX")"
SENT=0

guest() { timeout --foreground "$1" ssh "${SSH_OPTS[@]}" "$WIN_HOST" "$2" </dev/null | tr -d '\r'; }

leave() {
    rm -rf "$WORK"
    ((SENT)) || return 0
    SENT=0
    [[ "$(guest 60 "Remove-Item -Recurse -Force '$WIN_DIR' -ErrorAction SilentlyContinue; Test-Path '$WIN_DIR'")" == False ]] \
        || { echo "error: $WIN_DIR is still in the guest" >&2; return 1; }
    echo "removed $WIN_DIR from the guest"
}
trap leave EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

leg_preflight() {
    local state desktop
    state="$(virsh -c "$DUSK_REGRESS_LIBVIRT_URI" domstate "$WIN_VM")"
    [[ "$state" == running ]] || { echo "error: the guest is not running (state: $state): virsh -c $DUSK_REGRESS_LIBVIRT_URI start $WIN_VM" >&2; return 1; }
    # The app has to run in a desktop session, and only a person can log in.
    desktop="$(guest 60 "(Get-Process explorer -ErrorAction SilentlyContinue | Measure-Object).Count; (Get-Process LogonUI -ErrorAction SilentlyContinue | Measure-Object).Count; (Get-Process DuskStudio -ErrorAction SilentlyContinue | Measure-Object).Count; Test-Path '$WIN_DIR'" | tr '\n' ' ')"
    read -r explorer locked running left <<<"$desktop"
    [[ "$explorer" =~ ^[1-9] ]] || { echo "error: nobody is logged in to the guest's desktop" >&2; return 1; }
    [[ "$locked" == 0 ]] || { echo "error: the guest's screen is locked" >&2; return 1; }
    [[ "$running" == 0 ]] || { echo "error: Dusk Studio already runs in the guest" >&2; return 1; }
    [[ "$left" == False ]] || { echo "error: $WIN_DIR is already in the guest: look inside it, then remove it" >&2; return 1; }
    echo "guest running, a desktop session is open"
}

leg_fetch() {
    local id
    for id in ${RUN_ID:-$(gh run list -R "$REPO_SLUG" --workflow windows-tests.yml --commit "$HEAD_SHA" --limit 5 --json databaseId --jq '.[].databaseId')}; do
        echo "run $id"
        rm -rf "${WORK:?}/build"
        if gh run download "$id" -R "$REPO_SLUG" -n duskstudio-windows-x64 -D "$WORK/build/app" \
            && gh run download "$id" -R "$REPO_SLUG" -n duskstudio-windows-fixtures -D "$WORK/build/fixtures"; then
            [[ -f "$WORK/build/app/DuskStudio.exe" ]] || { echo "error: run $id has no DuskStudio.exe" >&2; return 1; }
            return 0
        fi
    done
    echo "error: GitHub has no Windows build of ${HEAD_SHA}: push the commit and wait for the App (Windows) job" >&2
    return 1
}

leg_send() {
    SENT=1
    tar -C "$WORK/build" -cf "$WORK/build.tar" app fixtures
    [[ "$(guest 60 "New-Item -ItemType Directory '$WIN_DIR' | Out-Null; Test-Path '$WIN_DIR'")" == True ]] || return 1
    scp -q "${SSH_OPTS[@]}" "$WORK/build.tar" "$WIN_HOST:${WIN_DIR//\\//}/build.tar"
    [[ "$(guest 120 "tar -xf '$WIN_DIR\\build.tar' -C '$WIN_DIR'; Remove-Item '$WIN_DIR\\build.tar'; Test-Path '$WIN_DIR\\app\\DuskStudio.exe'")" == True ]]
}

leg_real_input() {
    real_input_host python3 windows "$WIN_HOST" "$WIN_DIR\\app\\DuskStudio.exe" "$WIN_DIR\\fixtures"
}

echo "Dusk Studio regression - hands-on windows"
echo "commit  $(git rev-parse --short HEAD)"
regress_leg preflight leg_preflight
regress_failed || regress_leg fetch-build leg_fetch
regress_failed || regress_leg send-build leg_send
if regress_failed; then
    regress_skip real-input "no app in the guest"
else
    real_input_leg leg_real_input
fi
regress_leg guest-clean leave
regress_summary "regress hands-on windows"
