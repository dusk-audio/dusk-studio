#!/usr/bin/env bash
# One scenario suite against a built app on this Mac:
#   mac-suite.sh <app executable> <fixture roots> window|engine <out folder>
# The window suite needs the desktop session, and the microphone for the app; engine
# is the scenarios without a window. A case that skips for a reason tools/gui-case-skips.tsv
# does not list for the Mac fails the suite.
# gui_parts.py deals the cases and starts each app instance through this script:
#   mac-suite.sh --launch <spec file> <log file> <seconds>
# macOS ships bash 3.2, so nothing newer is used here.
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

app_pids() { pgrep -f "^$DUSK_REGRESS_APP\$" | sort; }

# to_front <pid> <variables...>: a script's child stays behind the Finder, where
# it gets no keys. "open" brings a running app to the front, but starts a second
# one while the first has not registered yet or is just ending. The variables
# keep that one out of the account's own profile, and app_run stops it.
to_front() {
    local i pid="$1" pair private=()
    shift
    for pair in "$@"; do private+=(--env "$pair"); done
    for ((i = 0; i < 60; i++)); do
        kill -0 "$pid" 2>/dev/null || return 0
        [[ "$(lsappinfo info -only pid "$(lsappinfo front)")" != *"=$pid" ]] || return 0
        [[ -z "$(lsappinfo find pid="$pid")" ]] || open "${private[@]}" "${DUSK_REGRESS_APP%/Contents/MacOS/*}" 2>/dev/null
        sleep 0.25
    done
    echo "warning: the app did not come to the front" >&2
}

# stop_second <pids>: ends an app "open" started, which is one that was not there
# before the run and has no parent of ours.
stop_second() {
    local other
    for other in $(comm -13 <(echo "$1") <(app_pids)); do
        [[ "$(ps -o ppid= -p "$other")" -ne 1 ]] || kill -9 "$other"
    done
}

# app_run <spec> <log> <seconds>: one run of the app in a private profile.
# macOS has no timeout(1). The folder sits right under /private/tmp because a
# socket path in it has to fit in a sockaddr_un, and /tmp itself is a link, which
# the SFZ library refuses.
app_run() {
    local spec="$1" log="$2" seconds="$3" d pid rc=0 config before profile
    d="$(mktemp -d /private/tmp/dusk-gui.XXXXXX)" || return 1
    config="$d/home/.config/Dusk Studio"
    mkdir -p "$d/config" "$d/runtime" "$d/music" "$d/tmp" "$config" && chmod 700 "$d/runtime" || return 1
    # The 1120-point layouts have to fit on the screen.
    echo 'ui_scale=0.8' >"$config/app-config.properties"
    echo '400 80 1600 1120' >"$config/window-state.txt"
    profile=(HOME="$d/home" TMPDIR="$d/tmp" XDG_CONFIG_HOME="$d/config"
        XDG_DATA_HOME="$d/home/.local/share" XDG_CACHE_HOME="$d/home/.cache"
        XDG_STATE_HOME="$d/home/.local/state" XDG_RUNTIME_DIR="$d/runtime"
        DUSKSTUDIO_CONFIG_DIR="$config" DUSKSTUDIO_MUSIC_DIR="$d/music")
    before="$(app_pids)"
    env "${profile[@]}" DUSKSTUDIO_EXPECT_MP3=1 DUSKSTUDIO_FIXTURE_DIR="$DUSK_REGRESS_FIXTURE_ROOTS" \
        DUSKSTUDIO_RUN_SCENARIOS="$spec" ${DUSK_REGRESS_OWN_APP:+"$DUSK_REGRESS_OWN_APP"} "$DUSK_REGRESS_APP" >"$log" 2>&1 &
    pid=$!
    trap 'kill -9 "$pid" 2>/dev/null; stop_second "$before"; rm -rf "$d"; exit 143' TERM INT
    SECONDS=0
    [[ "$spec" != gui:* ]] || to_front "$pid" "${profile[@]}"
    while kill -0 "$pid" 2>/dev/null && ((SECONDS < seconds)); do sleep 0.5; done
    if kill -0 "$pid" 2>/dev/null; then
        kill -9 "$pid" 2>/dev/null
        wait "$pid" 2>/dev/null
        rc=124
    else
        wait "$pid" || rc=$?
    fi
    [[ "$spec" != gui:* ]] || stop_second "$before"
    rm -rf "$d"
    return "$rc"
}

if [[ "${1:-}" == --launch ]]; then
    app_run "$(cat "$2")" "$3" "$4"
    exit
fi

[[ $# -eq 4 && "$3" =~ ^(window|engine)$ ]] || { echo "usage: $0 <app executable> <fixture roots> window|engine <out folder>" >&2; exit 2; }
[[ -x "$1" ]] || { echo "error: no app at $1" >&2; exit 2; }
export DUSK_REGRESS_APP="$1" DUSK_REGRESS_FIXTURE_ROOTS="$2"
suite="$3" out="$4"
mkdir -p "$out"
app_run list "$out/list" 60 || { echo "error: the app listed no scenarios:" >&2; cat "$out/list" >&2; exit 1; }
# One window at a time: a case needs the keyboard, and the desktop has one.
selection=(--skips mac --instances 1)
if [[ "$suite" == engine ]]; then
    selection=(--skips mac-engine --instances 2)
else
    export DUSK_REGRESS_OWN_APP="$out/own-app"
    clang -O1 "$HERE/mac/own-app.c" -o "$DUSK_REGRESS_OWN_APP" || exit 1
fi
python3 "$HERE/gui_parts.py" run --suite "$suite" --list "$out/list" "${selection[@]}" \
    --budget "${DUSK_REGRESS_GUI_BUDGET:-900}" --rerun-failed --out "$out" -- bash "$HERE/mac-suite.sh" --launch
[[ ! -f "$out/all.log" ]] || cat "$out/all.log"
python3 "$HERE/gui_parts.py" check --suite "$suite" --system mac "$out"
