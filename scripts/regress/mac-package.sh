#!/usr/bin/env bash
# macOS package leg: installs a release DMG on the M3 Air the way a user does,
# into /Applications, and runs the scenario suites and the window-activation
# cases (mac-window-activation.sh) against the installed app. Reached through
# scripts/regress.sh mac --dmg <path> | --release-run <id>, or with
# --window-activation-only for those cases alone against whatever is installed.
#
# The microphone probe and GUI suite use the same supervised app launchers
# as the source build. A separate watcher only records the system's privacy
# decisions. The suites run in a private HOME and any folder prompt fails the
# leg. The fixtures come from a worktree of the node's checkout at the
# commit the package was built from, so the checkout
# itself is never touched. /bin/bash on the node is 3.2: the remote scripts
# avoid mapfile, associative arrays and GNU options.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/regress/common.sh
source "${REPO_ROOT}/scripts/regress/common.sh"
source "${REPO_ROOT}/scripts/regress/real-input-host.sh"
REGRESS_PLATFORM=mac

MAC_HOST="${DUSK_REGRESS_MAC_HOST:-marc@macbook-air.local}"
MAC_REPO="src/dusk-studio"
MAC_TREE="src/dusk-studio-regress"
JOBS="${DUSK_JOBS:-5}"
REPO_SLUG="dusk-audio/dusk-studio"
ENGINE_TIMEOUT=900
GUI_TIMEOUT=1800
FREE_GB="${DUSK_REGRESS_MAC_FREE_PACKAGE_GB:-$(regress_floor_warm "$REGRESS_MAC_PACKAGE_GB")}"
SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=30)

DMG=""
RELEASE_RUN=""
WA_ONLY=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --dmg)
            [[ $# -ge 2 ]] || regress_die "--dmg needs a path"
            DMG="$2"
            shift 2
            ;;
        --release-run)
            [[ $# -ge 2 ]] || regress_die "--release-run needs a workflow run id"
            RELEASE_RUN="$2"
            shift 2
            ;;
        --host)
            [[ $# -ge 2 ]] || regress_die "--host needs user@host"
            MAC_HOST="$2"
            shift 2
            ;;
        --window-activation-only)
            WA_ONLY=1
            shift
            ;;
        *) regress_die "unknown option '$1' for the mac package leg" ;;
    esac
done

if ((WA_ONLY)); then
    [[ -z "$DMG" && -z "$RELEASE_RUN" ]] || regress_die "--window-activation-only tests the app already installed; it takes no package"
else
    [[ -n "$DMG" || -n "$RELEASE_RUN" ]] || regress_die "the mac package leg needs --dmg <path> or --release-run <run id>"
    [[ -z "$DMG" || -z "$RELEASE_RUN" ]] || regress_die "--dmg and --release-run both name the package; pass one"
fi
if [[ -n "$DMG" ]]; then
    [[ -f "$DMG" ]] || regress_die "no such disk image: $DMG"
    DMG="$(cd "$(dirname "$DMG")" && pwd)/$(basename "$DMG")"
fi
[[ "$FREE_GB" =~ ^[0-9]+$ ]] || regress_die "DUSK_REGRESS_MAC_FREE_PACKAGE_GB is a whole number of GB"
regress_require ssh scp git timeout flock
regress_host_lock mac exclusive || regress_die "could not take the mac host lock"
if [[ -n "$RELEASE_RUN" ]]; then
    regress_require gh
    regress_require_release_run "$REPO_SLUG" "$RELEASE_RUN"
fi

MAC_VNC_HOST="${DUSK_REGRESS_MAC_VNC_HOST:-${MAC_HOST#*@}}"
MAC_VNC_USER="$USER"
[[ "$MAC_HOST" == *@* ]] && MAC_VNC_USER="${MAC_HOST%@*}"
VNC_PYTHON="${DUSK_REGRESS_VNC_PYTHON:-${XDG_DATA_HOME:-$HOME/.local/share}/dusk-regress/vnc/bin/python}"
[[ -x "$VNC_PYTHON" ]] || VNC_PYTHON=python3
VNC_PY="${REPO_ROOT}/scripts/regress/mac/vnc.py"

cd "$REPO_ROOT"

STAMP="$(date +%Y%m%d-%H%M%S)"
RUN_DIR="${TMPDIR:-/tmp}/dusk-regress-mac-${STAMP}"
((WA_ONLY)) && RUN_DIR="${TMPDIR:-/tmp}/dusk-wa-mac-${STAMP}"
REMOTE_RUN="dusk-regress-pkg/${STAMP}"
mkdir -m 700 "$RUN_DIR"

MAC_HOME=""
SOURCE_SHA=""
PACKAGE_VERSION=""
WATCH_SINCE=""
WATCH_PID=""
REMOTE_BRANCH=""

# Every remote script starts with its inputs as bash-quoted assignments, then
# this library, so the scripts themselves can be quoted heredocs.
read -r -d '' REMOTE_LIB <<'LIB' || true
export PATH="$HOME/bin:$HOME/tools/cmake/CMake.app/Contents/bin:$PATH"
APP=/Applications/DuskStudio.app
BIN="$APP/Contents/MacOS/DuskStudio"
FIXTURE_DIR="$HOME/$TREE/build-tests:$HOME/$TREE/tests/fixtures"

# sandbox <dir>: SANDBOX_ENV becomes a private HOME, XDG base directories,
# runtime dir, temp dir, config dir and music dir, all under <dir>.
sandbox() {
    local d="$1"
    mkdir -p -m 700 "$d" "$d/home" "$d/config" "$d/runtime" "$d/music" "$d/tmp" || return 1
    SANDBOX_ENV=(
        "HOME=$d/home"
        "TMPDIR=$d/tmp"
        "XDG_CONFIG_HOME=$d/config"
        "XDG_DATA_HOME=$d/home/.local/share"
        "XDG_CACHE_HOME=$d/home/.cache"
        "XDG_STATE_HOME=$d/home/.local/state"
        "XDG_RUNTIME_DIR=$d/runtime"
        "DUSKSTUDIO_CONFIG_DIR=$d/home/.config/Dusk Studio"
        "DUSKSTUDIO_MUSIC_DIR=$d/music"
    )
}

# open_app <dir> <VAR=value...>: starts the installed app in the desktop
# session, sandboxed under <dir>, and prints its pid.
open_app() {
    local d="$1" before pid="" i kv
    shift
    sandbox "$d" || return 1
    local -a args=(-n)
    for kv in "${SANDBOX_ENV[@]}" "$@"; do args+=(--env "$kv"); done
    before="$(pgrep -f "$BIN" | sort)"
    open "${args[@]}" --stdout "$d/stdout.log" --stderr "$d/stderr.log" "$APP" || return 1
    for i in $(seq 1 60); do
        pid="$(pgrep -f "$BIN" | sort | comm -13 <(printf '%s\n' "$before") - | head -1)"
        [[ -n "$pid" ]] && break
        sleep 0.5
    done
    [[ -n "$pid" ]] || { echo "error: open started no $BIN" >&2; return 1; }
    echo "$pid" >>"$HOME/$RUN/pids"
    echo "$pid"
}
LIB

# mac_run <deadline> [VAR=value...] <<'REMOTE' ... REMOTE
mac_run() {
    local deadline="$1" kv
    shift
    {
        printf 'set -uo pipefail\n'
        printf 'RUN=%q\nTREE=%q\n' "$REMOTE_RUN" "$MAC_TREE"
        for kv in "$@"; do printf '%s=%q\n' "${kv%%=*}" "${kv#*=}"; done
        printf '%s\n' "$REMOTE_LIB"
        cat
    } | timeout "$deadline" ssh "${SSH_OPTS[@]}" "$MAC_HOST" 'bash -s'
}

vnc() {
    "$VNC_PYTHON" "$VNC_PY" --host "$MAC_VNC_HOST" --user "$MAC_VNC_USER" "$@"
}

# ---------------------------------------------------------------- teardown

remote_cleanup() {
    stop_watcher
    mac_run 120 <<'REMOTE' && return 0
[[ -d "$HOME/$RUN" ]] || exit 0
# A disconnected SSH session can leave the window launcher running. Let it
# reap both its own children before the desktop and run folder are released.
rm -f "$HOME/$RUN/started" || exit 1
SECONDS=0
while [[ -d "$HOME/$RUN/gui-active" ]]; do
    ((SECONDS < 25)) || { echo "error: packaged window launcher did not stop" >&2; exit 1; }
    sleep 0.1
done
while read -r pid; do
    [[ -n "$pid" && "$(ps -p "$pid" -o command= 2>/dev/null)" == "$BIN"* ]] && kill -9 "$pid" 2>/dev/null
done <"$HOME/$RUN/pids"
for pid in $(sort -u "$HOME/$RUN/other-pids" 2>/dev/null); do
    [[ "$(ps -p "$pid" -o comm= 2>/dev/null)" == *Calculator ]] && kill "$pid" 2>/dev/null
done
# A killed instance leaves its single-instance socket behind; drop it when the
# window-activation leg found none there.
if [[ -f "$HOME/$RUN/wa/slot-was-free" ]]; then
    sleep 1
    pgrep -f "$BIN" >/dev/null || rm -f "$(getconf DARWIN_USER_TEMP_DIR)dusk-studio/instance.sock"
fi
[[ -f "$HOME/$RUN/caffeinate.pid" ]] && kill "$(cat "$HOME/$RUN/caffeinate.pid")" 2>/dev/null
[[ -d "$HOME/$RUN/mnt" ]] && hdiutil detach -force -quiet "$HOME/$RUN/mnt" 2>/dev/null
rm -rf "$HOME/$RUN"
rmdir "$HOME/dusk-regress-pkg" 2>/dev/null
[[ ! -e "$HOME/$RUN" ]]
REMOTE
    echo "warning: could not clean up ${MAC_HOST}:~/${REMOTE_RUN}" >&2
    return 1
}

# The fixture worktree's build-tests is the warm tree a package run keeps; the
# run's node folder goes before the table, and its size and the node's free
# space end it.
pkg_footprint_leg() {
    printf '\n--- footprint ---\n'
    local start=$SECONDS out rc=0 tree_kb run_kb free_kb removed=1
    run_kb="$(mac_run 300 <<'REMOTE'
du -sk "$HOME/$RUN" 2>/dev/null | cut -f1
REMOTE
)" || true
    remote_cleanup || removed=0
    out="$(mac_run 300 <<'REMOTE'
[[ -d "$HOME/$TREE/build-tests" ]] && echo "regress:tree $(du -sk "$HOME/$TREE/build-tests" | cut -f1)"
echo "regress:free $(df -k "$HOME" | awk 'NR == 2 { print $4 }')"
REMOTE
)" || rc=$?
    tree_kb="$(sed -n 's/^regress:tree //p' <<<"$out")"
    free_kb="$(sed -n 's/^regress:free //p' <<<"$out")"
    if ((rc != 0)) || [[ ! "$free_kb" =~ ^[0-9]+$ ]]; then
        regress_record footprint FAIL "$((SECONDS - start))" "exit ${rc}"
    elif ((!removed)); then
        regress_record footprint FAIL "$((SECONDS - start))" "the node folder ~/${REMOTE_RUN} was not removed"
    else
        regress_record footprint PASS "$((SECONDS - start))" \
            "warm tree ~/${MAC_TREE}/build-tests $(regress_gb "$((${tree_kb:-0} * 1024))"); ~/${REMOTE_RUN} $(regress_gb "$((${run_kb:-0} * 1024))") removed; $(regress_gb "$((free_kb * 1024))") free"
    fi
}

stop_watcher() {
    [[ -n "$WATCH_PID" ]] || return 0
    kill "$WATCH_PID" 2>/dev/null || true
    wait "$WATCH_PID" 2>/dev/null || true
    WATCH_PID=""
}

trap regress_run_exit_hooks EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# ---------------------------------------------------------------- legs

# The node's screen locks after about 20 minutes idle, which stalls a GUI run,
# so caffeinate runs for the whole leg (bounded, in case the cleanup never runs).
leg_preflight() {
    local out rc=0
    out="$(mac_run 120 FREE_GB="$FREE_GB" <<'REMOTE'
echo "macOS $(sw_vers -productVersion), $(uname -m)"
running="$(pgrep -f "$BIN" || true)"
if [[ -n "$running" ]]; then
    echo "error: $BIN is already running (pid $(echo $running)); quit it before replacing the app" >&2
    exit 1
fi
free_kb="$(df -k "$HOME" | awk 'NR == 2 { print $4 }')"
free_gb="$(awk -v k="$free_kb" 'BEGIN { printf "%.1f", k / 1048576 }')"
if ((free_kb < FREE_GB * 1048576)); then
    echo "error: $HOME has $free_gb GB free; a package run needs $FREE_GB GB" >&2
    exit 1
fi
echo "$HOME has $free_gb GB free; a package run needs $FREE_GB GB"
mkdir -p "$HOME/$RUN" || exit 1
touch "$HOME/$RUN/pids" "$HOME/$RUN/started"
echo 'dusk-regress package run folder; removed when the run ends, or by scripts/regress.sh clean mac' \
    >"$HOME/$RUN/.dusk-regress-run"
nohup caffeinate -d -i -u -s -t 14400 >/dev/null 2>&1 &
echo $! >"$HOME/$RUN/caffeinate.pid"
echo "regress:home $HOME"
# A prompt left up by an earlier, interrupted launch blocks this build's
# launches without being raised again, so the watcher looks back that far.
echo "regress:since $(date -v-15M '+%Y-%m-%d %H:%M:%S')"
REMOTE
)" || rc=$?
    printf '%s\n' "$out"
    ((rc == 0)) || return "$rc"
    MAC_HOME="$(sed -n 's/^regress:home //p' <<<"$out")"
    WATCH_SINCE="$(sed -n 's/^regress:since //p' <<<"$out")"
    [[ -n "$MAC_HOME" && -n "$WATCH_SINCE" ]] || {
        echo "error: the node did not report its home directory and clock" >&2
        return 1
    }
}

screen_locked() {
    mac_run 60 <<'REMOTE'
ioreg -n Root -d1 -a | grep -A1 CGSSessionScreenIsLocked | grep -q '<true/>'
REMOTE
}

leg_screen() {
    if ! screen_locked; then
        echo "the desktop session is unlocked"
        return 0
    fi
    echo "the desktop session is locked; unlocking it over Screen Sharing"
    vnc unlock --cap "${RUN_DIR}/unlock.png" || return 1
    if screen_locked; then
        echo "error: still locked after the unlock attempt; see ${RUN_DIR}/unlock.png" >&2
        return 1
    fi
}

leg_package_fetch() {
    gh run view "$RELEASE_RUN" -R "$REPO_SLUG" \
        --json workflowName,headBranch,headSha,status,conclusion \
        --template '{{.workflowName}} run on {{.headBranch}} at {{.headSha}}: {{.status}} {{.conclusion}}{{"\n"}}' \
        || return 1
    SOURCE_SHA="$(gh run view "$RELEASE_RUN" -R "$REPO_SLUG" --json headSha --jq .headSha)" || return 1
    mkdir -p "${RUN_DIR}/artifact"
    gh run download "$RELEASE_RUN" -R "$REPO_SLUG" -n release-macos -D "${RUN_DIR}/artifact" || return 1
    DMG="$(find "${RUN_DIR}/artifact" -name 'dusk-studio-*-macOS-*.dmg' | head -1)"
    [[ -n "$DMG" ]] || {
        echo "error: the release-macos artifact holds no disk image" >&2
        return 1
    }
    echo "disk image: ${DMG}"
}

leg_dmg_install() {
    local name
    name="$(basename "$DMG")"
    if [[ ! "$name" =~ ^dusk-studio-([0-9]+\.[0-9]+\.[0-9]+)-macOS-arm64\.dmg$ ]]; then
        echo "error: not a release disk image name (dusk-studio-X.Y.Z-macOS-arm64.dmg): ${name}" >&2
        return 1
    fi
    PACKAGE_VERSION="${BASH_REMATCH[1]}"
    scp -q "${SSH_OPTS[@]}" "$DMG" "${MAC_HOST}:${REMOTE_RUN}/${name}" || return 1
    mac_run 600 DMG_NAME="$name" VERSION="$PACKAGE_VERSION" <<'REMOTE'
set -e
cd "$HOME/$RUN"
mkdir -p mnt
# The image carries a licence agreement: hdiutil waits for an answer, and its
# own status is the one that counts, not the SIGPIPEd yes's.
set +o pipefail
yes | hdiutil attach -nobrowse -readonly -noverify -noautoopen -mountpoint "$HOME/$RUN/mnt" "$DMG_NAME" >/dev/null
set -o pipefail
trap 'hdiutil detach -quiet "$HOME/$RUN/mnt" 2>/dev/null || hdiutil detach -force -quiet "$HOME/$RUN/mnt" 2>/dev/null || true' EXIT
src="$HOME/$RUN/mnt/DuskStudio.app"
[[ -x "$src/Contents/MacOS/DuskStudio" ]] || { echo "error: the image has no DuskStudio.app at its root:" >&2; ls "$HOME/$RUN/mnt" >&2; exit 1; }
got="$(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$src/Contents/Info.plist")"
[[ "$got" == "$VERSION" ]] || { echo "error: the image's app says version $got, its name says $VERSION" >&2; exit 1; }
if [[ -e "$APP" ]]; then
    echo "replacing $APP $(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$APP/Contents/Info.plist" 2>/dev/null || echo '(unreadable)')"
    rm -rf "$APP"
fi
ditto "$src" "$APP"
xattr -dr com.apple.quarantine "$APP" 2>/dev/null || true
cmp -s "$src/Contents/MacOS/DuskStudio" "$BIN" || { echo "error: $BIN differs from the image's copy" >&2; exit 1; }
codesign --verify --deep --strict "$APP" || { echo "error: $APP does not pass codesign --verify" >&2; exit 1; }
codesign -dv "$APP" 2>&1 | grep -E '^(Identifier|Signature|TeamIdentifier)=' | sed 's/^/  /'
echo "installed $APP $got"
REMOTE
}

leg_fixture_source() {
    local rc=0
    git cat-file -e "${SOURCE_SHA}^{commit}" 2>/dev/null \
        || git fetch -q origin "$SOURCE_SHA" || return 1
    REMOTE_BRANCH="regress-pkg-${SOURCE_SHA:0:12}"
    git push -q --force "ssh://${MAC_HOST}${MAC_HOME}/${MAC_REPO}" \
        "${SOURCE_SHA}:refs/heads/${REMOTE_BRANCH}" || return 1
    # add -f takes over the regress tree's own registration when its directory
    # has gone; a prune would reach every other worktree of the checkout too.
    mac_run 1800 REPO="$MAC_REPO" SHA="$SOURCE_SHA" <<'REMOTE' || rc=$?
set -e
repo="$HOME/$REPO"
tree="$HOME/$TREE"
if [[ -e "$tree/.git" ]]; then
    changes="$(git -C "$tree" status --porcelain --untracked-files=all --ignore-submodules=none)"
    [[ -z "$changes" ]] || { echo "error: $tree has local changes" >&2; exit 1; }
    git -C "$tree" checkout -q --detach "$SHA"
else
    git -C "$repo" worktree add -q -f --detach "$tree" "$SHA"
fi
cd "$tree"
[[ "$(git rev-parse HEAD)" == "$SHA" ]] || { echo "error: $tree is at $(git rev-parse HEAD), not $SHA" >&2; exit 1; }
git submodule sync -q --recursive
git submodule update -q --init --recursive
git log --oneline -1
REMOTE
    delete_remote_branch || rc=1
    return "$rc"
}

delete_remote_branch() {
    [[ -n "$REMOTE_BRANCH" ]] || return 0
    if ! git push -q "ssh://${MAC_HOST}${MAC_HOME}/${MAC_REPO}" --delete "$REMOTE_BRANCH"; then
        echo "error: could not delete ${REMOTE_BRANCH} from ${MAC_HOST}:~/${MAC_REPO}" >&2
        return 1
    fi
    REMOTE_BRANCH=""
}

# ~/mac-configure.sh carries the node's toolchain flags but configures the
# main checkout, so it runs with its cd pointed at the worktree instead.
leg_configure_fixtures() {
    mac_run 1800 <<'REMOTE'
set -euo pipefail
export REGRESS_SOURCE="$HOME/$TREE" REGRESS_DAF="$HOME/src/DAF" REGRESS_CONFIGURE="$HOME/$RUN/configure"
cd "$REGRESS_SOURCE"
configure="$REGRESS_SOURCE/scripts/regress/mac/configure.sh"
[[ -f "$configure" ]] || { echo "error: the package source has no $configure" >&2; exit 1; }
want="$(tr -d '[:space:]' <DAF_REV)"
[[ "$want" =~ ^[0-9a-f]{40}$ && "$(git -C "$REGRESS_DAF" rev-parse HEAD)" == "$want" ]] || {
    echo "error: $REGRESS_DAF must be at DAF_REV $want" >&2; exit 1; }
for dependency in "$REGRESS_DAF" build-tests/_deps/dusk-plugins; do
    [[ -d "$dependency" ]] || continue
    changes="$(git -C "$dependency" status --porcelain --untracked-files=all --ignore-submodules=none)"
    [[ -z "$changes" ]] || { echo "error: $dependency has local changes" >&2; exit 1; }
done
sed 's|^cd ~/src/dusk-studio$|cd "$REGRESS_SOURCE"|' "$HOME/mac-configure.sh" >"$REGRESS_CONFIGURE"
grep -qxF 'cd "$REGRESS_SOURCE"' "$REGRESS_CONFIGURE" || {
    echo "error: ~/mac-configure.sh no longer has the 'cd ~/src/dusk-studio' line this leg retargets" >&2
    exit 1
}
chmod 700 "$REGRESS_CONFIGURE"
bash "$configure" "$REGRESS_SOURCE/build-tests" "-DDAF_PATH=$REGRESS_DAF" -UDUSK_PLUGINS_PATH -DDUSKSTUDIO_BUILD_TESTS=ON
REMOTE
}

leg_donor_check() {
    mac_run 120 <<'REMOTE'
set -euo pipefail
cd "$HOME/$TREE" || exit 1
want="$(tr -d '[:space:]' <DONOR_REV)"
cached="$(sed -n 's/^DUSK_PLUGINS_PATH:[^=]*=//p' build-tests/CMakeCache.txt | head -1)"
if [[ -n "$cached" ]]; then
    echo "error: build-tests builds the donor from DUSK_PLUGINS_PATH='$cached', not DONOR_REV" >&2
    exit 1
fi
changes="$(git -C build-tests/_deps/dusk-plugins status --porcelain --untracked-files=all --ignore-submodules=none)"
[[ -z "$changes" ]] || { echo "error: the donor has local changes" >&2; exit 1; }
head="$(git -C build-tests/_deps/dusk-plugins rev-parse HEAD 2>/dev/null || true)"
if [[ ! "$want" =~ ^[0-9a-f]{40}$ || "$head" != "$want" ]]; then
    echo "error: build-tests/_deps/dusk-plugins is at '${head:-nothing}', DONOR_REV is $want" >&2
    exit 1
fi
echo "build-tests: donor at DONOR_REV ${want:0:8}"
REMOTE
}

# Only the fixture targets: the test binary says nothing about the package.
leg_build_fixtures() {
    mac_run 5400 JOBS="$JOBS" <<'REMOTE'
cd "$HOME/$TREE" || exit 1
targets="$(cmake --build build-tests --target help 2>/dev/null | grep -oE 'dusk-studio-[A-Za-z0-9_-]+-fixture' | sort -u | tr '\n' ' ')"
[[ "$targets" == *"dusk-studio-file-state-lv2-fixture "* ]] || {
    echo "error: build-tests declares no LV2 file-state fixture target" >&2; exit 1; }
echo "fixture targets: $targets"
# shellcheck disable=SC2086
cmake --build build-tests --target $targets -j"$JOBS"
REMOTE
}

# The fixture table the app resolves against, read from the worktree's source
# and resolved against the same roots the suites get.
mac_fixture_leg() {
    printf '\n--- scenario-fixtures ---\n'
    local out logical path missing="" count=0
    local -A resolved=()
    out="$(mac_run 120 <<'REMOTE'
table="$HOME/$TREE/src/engine/scenario/ScenarioFixtures.cpp"
sed -E -n 's/^[[:space:]]*\{[[:space:]]*"([^"]+)",[[:space:]]*"([^"]+)"[[:space:]]*\},.*/\1 \2/p' "$table" |
while read -r logical relative; do
    found=-
    for root in "$HOME/$TREE/build-tests" "$HOME/$TREE/tests/fixtures"; do
        path="$root/$relative"
        [[ -e "$path" ]] || continue
        if [[ "$relative" == *.lv2 ]]; then
            binary="$(sed -n 's/.*lv2:binary <\([^>]*\)>.*/\1/p' "$path/manifest.ttl" | head -1)"
            [[ -n "$binary" && -s "$path/$binary" ]] || continue
        fi
        found="$path"
        break
    done
    echo "fixture $logical $found"
done
REMOTE
)" || out=""
    while read -r _ logical path; do
        [[ -n "$logical" ]] || continue
        if [[ -z "${resolved[$logical]:-}" || "${resolved[$logical]}" == - ]]; then
            resolved[$logical]="$path"
        fi
    done < <(grep '^fixture ' <<<"$out")
    if ((${#resolved[@]} == 0)); then
        regress_record "scenario-fixtures" FAIL 0 "no fixture table read from the worktree"
        return 0
    fi
    for logical in $(printf '%s\n' "${!resolved[@]}" | sort); do
        count=$((count + 1))
        if [[ "${resolved[$logical]}" != - ]]; then
            regress_note "${logical}: ${resolved[$logical]}"
        else
            regress_note "${logical}: not found under the worktree's build-tests or tests/fixtures"
            missing="${missing}${missing:+, }${logical}"
        fi
    done
    if [[ -n "$missing" ]]; then
        regress_record "scenario-fixtures" FAIL 0 "unresolved: ${missing}"
    else
        regress_record "scenario-fixtures" PASS 0 "all ${count} resolve"
    fi
}

# ---------------------------------------------------------------- prompts

# Record prompts even when an app exits before the next poll. The PID-bound
# permission helper is the only process allowed to answer one.
prompt_watch() {
    local log="${RUN_DIR}/prompts.log" since="$WATCH_SINCE" out line msg service value now pids pid last=0
    local -A service_of=() answered=() closed=() alive=()
    while :; do
        [[ ! -f "${RUN_DIR}/prompts.finish" ]] || last=1
        pids=""
        for msg in "${!service_of[@]}"; do
            [[ -n "${answered[$msg]:-}${closed[$msg]:-}" ]] || pids="${pids} ${msg%%.*}"
        done
        out="$(mac_run 60 SINCE="$since" PIDS="$pids" <<'REMOTE'
lines="$(log show --start "$SINCE" --style compact \
    --predicate 'process == "tccd" AND (eventMessage CONTAINS "AUTHREQ_PROMPTING" OR eventMessage CONTAINS "AUTHREQ_RESULT")' \
    2>/dev/null)" || exit 1
printf '%s\n' "$lines"
for pid in $PIDS $(sed -n 's/.*AUTHREQ_PROMPTING: msgID=\([0-9]*\)\..*/\1/p' <<<"$lines" | sort -u); do
    ps -p "$pid" >/dev/null 2>&1 && echo "regress:alive $pid"
done
echo "regress:since $(date -v-60S '+%Y-%m-%d %H:%M:%S')"
REMOTE
)" || out=""
        while IFS= read -r line; do
            if [[ "$line" =~ AUTHREQ_PROMPTING:\ msgID=([0-9.]+),\ service=([A-Za-z]+), ]] \
                && [[ "$line" == *"binary_path=/Applications/DuskStudio.app/"* ]]; then
                msg="${BASH_REMATCH[1]}"
                service="${BASH_REMATCH[2]}"
                if [[ -z "${service_of[$msg]:-}" ]]; then
                    service_of[$msg]="$service"
                    echo "seen ${msg} ${service}" >>"$log"
                fi
            elif [[ "$line" =~ AUTHREQ_RESULT:\ msgID=([0-9.]+),\ authValue=([0-9]+) ]]; then
                msg="${BASH_REMATCH[1]}"
                value="${BASH_REMATCH[2]}"
                if [[ -n "${service_of[$msg]:-}" && -z "${answered[$msg]:-}" ]]; then
                    answered[$msg]="$value"
                    echo "answered ${msg} ${service_of[$msg]} ${value}" >>"$log"
                fi
            fi
        done <<<"$out"
        now="$(sed -n 's/^regress:since //p' <<<"$out")"
        # Without a complete poll nothing is known about which pids are alive.
        if [[ -z "$now" ]]; then
            ((last == 0)) || return 1
            sleep 4
            continue
        fi
        since="$now"
        alive=()
        while read -r _ pid; do
            [[ -n "$pid" ]] && alive[$pid]=1
        done < <(grep '^regress:alive ' <<<"$out")

        for msg in "${!service_of[@]}"; do
            [[ -z "${answered[$msg]:-}${closed[$msg]:-}" ]] || continue
            service="${service_of[$msg]}"
            if [[ -z "${alive[${msg%%.*}]:-}" ]]; then
                closed[$msg]=gone
                echo "gone ${msg} ${service}: pid ${msg%%.*} has exited" >>"$log"
            fi
        done
        ((last == 0)) || return 0
        sleep 4
    done
}

start_watcher() {
    : >"${RUN_DIR}/prompts.log"
    prompt_watch &
    WATCH_PID=$!
}

leg_mic_permission() {
    local REAL_INPUT_WORK="${RUN_DIR}/microphone"
    real_input_host "$VNC_PYTHON" mac "$MAC_HOST" /Applications/DuskStudio.app \
        "${MAC_HOME}/${MAC_TREE}/tests/fixtures" --microphone-only || return 1
    grep -q '"action":"watching"' "$REAL_INPUT_WORK/prompts.log" || {
        echo "error: no permission helper evidence in $REAL_INPUT_WORK/prompts.log" >&2
        return 1
    }
    echo "Mac permission log: $REAL_INPUT_WORK/prompts.log"
}

# ---------------------------------------------------------------- suites

# mac_suite_leg <name> <log> <rc>: judged as every other platform's suite is,
# plus a row of its own for a BAILING teardown line, which the suite does not
# count as a failure.
mac_suite_leg() {
    local name="$1" secs="$2" log="$3" rc="$4" dirty bailing
    dirty="$(grep -c '^\[DIRTY\]' "$log" || true)"
    if ((dirty > 0)); then
        echo "${dirty} [DIRTY] line(s):"
        grep '^\[DIRTY\]' "$log" | sed 's/^/  /'
    fi
    regress_scenario_leg "$name" "$secs" "$log" "$rc"
    bailing="$(grep -c 'BAILING' "$log" || true)"
    if ((bailing > 0)); then
        regress_record "${name}:bailing" FAIL 0 "${bailing} BAILING line(s), first: $(grep -m1 'BAILING' "$log" | cut -c1-160)"
    fi
}

# The last line a suite script prints is its exit status or TIMEOUT.
suite_rc() {
    case "$(sed -n 's/^regress:exit //p' "$1" | tail -1)" in
        TIMEOUT) echo 124 ;;
        '' | *[!0-9]*) echo 125 ;;
        *) sed -n 's/^regress:exit //p' "$1" | tail -1 ;;
    esac
}

leg_scenarios_headless() {
    printf '\n--- scenarios-headless ---\n'
    local start=$SECONDS raw="${RUN_DIR}/scenarios-headless.raw" log="${RUN_DIR}/scenarios-headless.log" rc
    mac_run $((ENGINE_TIMEOUT + 120)) BUDGET="$ENGINE_TIMEOUT" >"$raw" 2>&1 <<'REMOTE' || true
d="$HOME/$RUN/headless"
sandbox "$d" || exit 1
env "${SANDBOX_ENV[@]}" DUSKSTUDIO_RUN_SCENARIOS=all DUSKSTUDIO_EXPECT_MP3=1 \
    DUSKSTUDIO_FIXTURE_DIR="$FIXTURE_DIR" "$BIN" >"$d/suite.log" 2>&1 &
pid=$!
echo "$pid" >>"$HOME/$RUN/pids"
waited=0
while kill -0 "$pid" 2>/dev/null && ((waited < BUDGET)); do
    sleep 2
    waited=$((waited + 2))
done
if kill -0 "$pid" 2>/dev/null; then
    kill -9 "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    cat "$d/suite.log"
    echo "regress:exit TIMEOUT"
    exit 0
fi
wait "$pid"
status=$?
cat "$d/suite.log"
echo "regress:exit $status"
REMOTE
    rc="$(suite_rc "$raw")"
    grep -v '^regress:exit ' "$raw" >"$log" || true
    cat "$log"
    mac_suite_leg "scenarios-headless" "$((SECONDS - start))" "$log" "$rc"
}

leg_scenarios_gui() {
    printf '\n--- scenarios-gui ---\n'
    local start=$SECONDS raw="${RUN_DIR}/scenarios-gui.raw" log="${RUN_DIR}/scenarios-gui.log" rc
    if screen_locked; then
        leg_screen >/dev/null 2>&1 || true
    fi
    mac_run $((GUI_TIMEOUT + 180)) BUDGET="$GUI_TIMEOUT" \
        LAUNCHER="$(cat scripts/regress/mac-suite.sh)" OWNER="$(cat scripts/regress/mac/own-app.c)" \
        PROMPTS="$(cat scripts/regress/mac/allow-prompts.js)" >"$raw" 2>&1 <<'REMOTE' || true
d="$HOME/$RUN/gui"
mkdir -m 700 "$d" "$d/mac" || exit 1
printf '%s\n' "$LAUNCHER" >"$d/mac-suite.sh" || exit 1
printf '%s\n' "$PROMPTS" >"$d/mac/allow-prompts.js" || exit 1
printf '%s\n' "$OWNER" | clang -O1 -x c - -o "$d/own-app" || exit 1
echo gui:all >"$d/spec" || exit 1
export DUSK_REGRESS_APP="$BIN" DUSK_REGRESS_FIXTURE_ROOTS="$FIXTURE_DIR" DUSK_REGRESS_OWN_APP="$d/own-app"
bash "$d/mac-suite.sh" --launch "$d/spec" "$d/suite.log" "$BUDGET" "$HOME/$RUN" >"$d/launcher.log" 2>&1
status=$?
cat "$d/launcher.log" "$d/suite.log" || exit 1
echo "regress:exit $status"
REMOTE
    rc="$(suite_rc "$raw")"
    grep -v '^regress:exit ' "$raw" >"$log" || true
    cat "$log"
    grep -q '^\[PERMISSION\] .*"action":"watching"' "$log" || rc=1
    mac_suite_leg "scenarios-gui" "$((SECONDS - start))" "$log" "$rc"
}

# Every microphone prompt the watcher saw has to have been answered Allow, or
# dropped unanswered with the process that asked. Any other prompt fails the
# leg however it was answered: a folder prompt means a suite reached past its
# private HOME, and the watcher never answers one.
prompts_leg() {
    local log="${RUN_DIR}/prompts.log" msg service value seen=0 bad="" notes=""
    printf '\n--- privacy-prompts ---\n'
    touch "${RUN_DIR}/prompts.finish"
    if ! wait "$WATCH_PID"; then bad="could not finish reading the privacy log"; fi
    WATCH_PID=""
    cat "$log"
    while read -r _ msg service; do
        seen=$((seen + 1))
        value="$(awk -v m="$msg" '$1 == "answered" && $2 == m { print $4 }' "$log" | tail -1)"
        if [[ -z "$value" ]] && grep -q "^gone ${msg} " "$log"; then
            value=gone
        fi
        case "${service}:${value}" in
            kTCCServiceMicrophone:2)
                notes="${notes}${notes:+, }Microphone answered"
                ;;
            kTCCServiceMicrophone:gone)
                notes="${notes}${notes:+, }Microphone ${msg} unanswered, its process gone"
                ;;
            kTCCServiceSystemPolicy*Folder:*)
                bad="${bad}${bad:+, }${service#kTCCService} raised (${value:-unanswered}): a suite reached past its private HOME; if the prompt is still up, answer it Don't Allow on the node"
                ;;
            *:'' | *:gone) bad="${bad}${bad:+, }${service#kTCCService} unanswered" ;;
            *) bad="${bad}${bad:+, }${service#kTCCService} answered ${value}" ;;
        esac
    done < <(grep '^seen ' "$log")
    if [[ -n "$bad" ]]; then
        regress_record "privacy-prompts" FAIL 0 "${bad}; see ${RUN_DIR}/prompts.log"
    elif ((seen == 0)); then
        regress_record "privacy-prompts" PASS 0 "none raised"
    else
        regress_record "privacy-prompts" PASS 0 "$notes"
    fi
}

leg_crash_reports() {
    mac_run 60 <<'REMOTE'
reports="$(find "$HOME/Library/Logs/DiagnosticReports" -maxdepth 1 -name 'DuskStudio*' -newer "$HOME/$RUN/started" 2>/dev/null)"
if [[ -n "$reports" ]]; then
    echo "error: the installed app left crash reports:" >&2
    echo "$reports" | sed 's/^/  /' >&2
    exit 1
fi
echo "no DuskStudio crash reports since the leg started"
REMOTE
}

# shellcheck source=scripts/regress/mac-window-activation.sh
source "${REPO_ROOT}/scripts/regress/mac-window-activation.sh"

# ---------------------------------------------------------------- the run

regress_last_passed() {
    [[ "${REGRESS_LEG_STATUS[${#REGRESS_LEG_STATUS[@]} - 1]}" == PASS ]]
}

run_suites() {
    local leg
    regress_leg "mic-permission" leg_mic_permission
    if ! regress_last_passed; then
        if ((!WA_ONLY)); then
            regress_skip scenarios-headless "microphone access was not confirmed"
            regress_skip scenarios-gui "microphone access was not confirmed"
        fi
        for leg in window-activation:setup "${WA_ROWS[@]}"; do
            regress_skip "$leg" "microphone access was not confirmed"
        done
        return 0
    fi
    if ((!WA_ONLY)); then
        if ((FIXTURES_READY)); then
            leg_scenarios_headless
            leg_scenarios_gui
        else
            regress_skip scenarios-headless "fixtures unavailable"
            regress_skip scenarios-gui "fixtures unavailable"
        fi
    fi
    leg_window_activation
}

echo "Dusk Studio regression - mac package"
echo "node     ${MAC_HOST} (screen sharing ${MAC_VNC_HOST})"
if ((WA_ONLY)); then
    echo "package  the app installed in /Applications, window-activation cases only"
elif [[ -n "$RELEASE_RUN" ]]; then
    echo "package  release.yml run ${RELEASE_RUN}"
else
    echo "package  ${DMG}"
fi
echo "run dir  ${RUN_DIR}"
echo "node dir ~/${REMOTE_RUN} (removed on exit)"

SUITE_ROWS=(mic-permission scenarios-headless scenarios-gui window-activation:setup "${WA_ROWS[@]}" privacy-prompts crash-reports)

# Registered before preflight, which creates the node directory and starts
# caffeinate and can still fail after that.
regress_at_exit remote_cleanup
regress_at_exit delete_remote_branch
regress_leg "mac-preflight" leg_preflight
if ! regress_last_passed; then
    regress_summary "regress mac" || true
    exit 1
fi
regress_leg "screen-unlocked" leg_screen

if ((WA_ONLY)); then
    start_watcher
    run_suites
    prompts_leg
    regress_leg "crash-reports" leg_crash_reports
    pkg_footprint_leg
    echo
    echo "logs:        ${RUN_DIR}/"
    regress_summary "regress mac window-activation"
    exit $?
fi

if [[ -n "$RELEASE_RUN" ]]; then
    regress_leg "package-fetch" leg_package_fetch
else
    SOURCE_SHA="$(git rev-parse HEAD)"
    regress_skip "package-fetch" "local disk image $(basename "$DMG")"
fi

installed=0
if [[ -n "$DMG" ]]; then
    regress_leg "dmg-install" leg_dmg_install
    regress_last_passed && installed=1
else
    regress_skip "dmg-install" "no disk image"
fi

FIXTURES_READY=0
if [[ -n "$SOURCE_SHA" ]]; then
    echo
    echo "fixtures from ${SOURCE_SHA} in ${MAC_HOST}:~/${MAC_TREE}"
    regress_leg "fixture-source" leg_fixture_source
    for leg in configure-fixtures donor-check build-fixtures; do
        if regress_last_passed; then
            regress_leg "$leg" "leg_${leg//-/_}"
        else
            regress_skip "$leg" "a fixture prerequisite failed"
        fi
    done
    if regress_last_passed; then
        mac_fixture_leg
        if regress_last_passed; then FIXTURES_READY=1; fi
    else
        regress_skip scenario-fixtures "a fixture prerequisite failed"
    fi
else
    regress_record fixture-source FAIL 0 "the source commit is unknown"
    for leg in configure-fixtures donor-check build-fixtures scenario-fixtures; do
        regress_skip "$leg" "the source commit is unknown"
    done
fi

if ((installed)); then
    start_watcher
    run_suites
    prompts_leg
    regress_leg "crash-reports" leg_crash_reports
else
    for leg in "${SUITE_ROWS[@]}"; do regress_skip "$leg" "nothing installed"; done
fi
regress_skip "ipc-selftest" "scripts/regress.sh mac --report runs it with every push"
if ((installed)); then
    regress_skip "package-uninstall" "left in /Applications; the next run replaces it"
fi
pkg_footprint_leg

echo
echo "logs:        ${RUN_DIR}/"
regress_summary "regress mac"
