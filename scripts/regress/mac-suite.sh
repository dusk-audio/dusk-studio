#!/usr/bin/env bash
# One scenario suite against a built app on this Mac:
#   mac-suite.sh <app executable> <fixture roots> window|engine <out folder>
# The window suite needs the desktop session, and the microphone for the app; engine
# is the scenarios without a window. A case that skips for a reason tools/gui-case-skips.tsv
# does not list for the Mac fails the suite.
# gui_parts.py deals the cases and starts each app instance through this script:
#   mac-suite.sh --launch <spec file> <log file> <seconds> [package run folder]
# macOS ships bash 3.2, so nothing newer is used here.
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# A script's child can stay behind the Finder and get no keys. Activate only
# that child. Opening the bundle can launch another app as the child exits.
to_front() {
    perl -e 'alarm 15; exec @ARGV' osascript -l JavaScript -e '
        function run(argv) {
            ObjC.import("AppKit");
            const app = $.NSRunningApplication.runningApplicationWithProcessIdentifier(Number(argv[0]));
            const url = app && app.executableURL;
            if (!url || ObjC.unwrap(url.path) !== argv[1]
                || ObjC.unwrap(app.bundleIdentifier) !== "audio.dusk.studio")
                throw new Error("Expected the validation app");
            if (!app.isActive && !app.activateWithOptions($.NSApplicationActivateIgnoringOtherApps))
                throw new Error("Could not activate the validation app");
        }' "$1" "$DUSK_REGRESS_APP"
}

stop_child() {
    [[ "$(ps -o ppid= -p "$1")" -eq $$ ]] && kill -9 "$1" 2>/dev/null
}

# app_run <spec> <log> <seconds> [package run folder] uses a private profile.
# macOS has no timeout(1). The folder sits right under /private/tmp because a
# socket path in it has to fit in a sockaddr_un, and /tmp itself is a link, which
# the SFZ library refuses.
app_run() {
    # SSH can close both pipes before TERM reaches the group. Keep even the
    # shell's own diagnostics off those pipes until both children are reaped.
    local status=0
    supervise_app "$@" >"$2.out" 2>"$2.err" || status=$?
    cat "$2.out" || ((status)) || status=1
    cat "$2.err" >&2 || ((status)) || status=1
    return "$status"
}

supervise_app() {
    local spec="$1" log="$2" seconds="$3" run="${4:-}" d pid rc=0 config profile watcher="" marker
    local interrupted=0 unsafe=0 active=0 i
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
    trap 'interrupted=1' TERM INT HUP
    env "${profile[@]}" DUSKSTUDIO_EXPECT_MP3=1 DUSKSTUDIO_FIXTURE_DIR="$DUSK_REGRESS_FIXTURE_ROOTS" \
        DUSKSTUDIO_RUN_SCENARIOS="$spec" ${DUSK_REGRESS_OWN_APP:+"$DUSK_REGRESS_OWN_APP"} "$DUSK_REGRESS_APP" >"$log" 2>&1 &
    pid=$!
    SECONDS=0
    if [[ "$spec" == gui:* ]]; then
        marker="\"action\":\"watching\",\"pid\":$pid,"
        echo "$pid" >"$d/pid"
        osascript -l JavaScript "$HERE/mac/allow-prompts.js" "$d/pid" "$DUSK_REGRESS_APP" 3600 >"$d/prompts" 2>&1 &
        watcher=$!
    fi
    while kill -0 "$pid" 2>/dev/null && ((SECONDS < seconds && !interrupted)); do
        if [[ -n "$run" && ! -f "$run/started" ]]; then interrupted=1; break; fi
        if [[ -n "$watcher" ]]; then
            if ! kill -0 "$watcher" 2>/dev/null; then
                if kill -0 "$pid" 2>/dev/null; then unsafe=1; fi
                break
            fi
            if ((!active)); then
                if ! grep -Fq "$marker" "$d/prompts"; then sleep 0.05; continue; fi
                if ! to_front "$pid" && kill -0 "$pid" 2>/dev/null; then
                    unsafe=1
                    break
                fi
                active=1
            fi
        fi
        sleep 0.5
    done
    if kill -0 "$pid" 2>/dev/null; then
        stop_child "$pid"
        wait "$pid" 2>/dev/null
        rc=124
    else
        wait "$pid" || rc=$?
    fi
    if [[ -n "$watcher" ]]; then
        rm -f "$d/pid"
        for ((i = 0; i < 60; i++)); do
            kill -0 "$watcher" 2>/dev/null || break
            sleep 0.05
        done
        if kill -0 "$watcher" 2>/dev/null; then stop_child "$watcher"; fi
        wait "$watcher" 2>/dev/null || unsafe=1
        grep -Fq "$marker" "$d/prompts" || unsafe=1
        sed 's/^/[PERMISSION] /' "$d/prompts" || unsafe=1
        if ((unsafe)); then echo "error: window activation or permission monitoring failed for $pid" >&2; fi
    fi
    if grep -Fq 'BAILING teardown' "$log"; then
        echo "error: app bailed out during teardown in $log" >&2
        unsafe=1
    fi
    # gui_parts can restart an instance before its first case and overwrite its log.
    if ((unsafe)); then touch "$log.unsafe"; rc=90; fi
    rm -rf "$d"
    trap - TERM INT HUP
    if ((interrupted)); then return 143; fi
    return "$rc"
}

if [[ "${1:-}" == --launch ]]; then
    package_run="${5:-}"
    if [[ -n "$package_run" ]]; then
        # Register first so cancellation either sees us or prevents the launch.
        mkdir "$package_run/gui-active" || exit 1
        trap 'rmdir "$package_run/gui-active"' EXIT
        [[ -f "$package_run/started" ]] || exit 143
    fi
    marker="${3%.log}.exit"
    rm -f "$marker"
    app_run "$(cat "$2")" "$3" "$4" "$package_run"
    status=$?
    echo "$status" >"$marker"
    exit "$status"
fi

[[ $# -eq 4 && "$3" =~ ^(window|engine)$ ]] || { echo "usage: $0 <app executable> <fixture roots> window|engine <out folder>" >&2; exit 2; }
[[ -x "$1" ]] || { echo "error: no app at $1" >&2; exit 2; }
export DUSK_REGRESS_APP="$1" DUSK_REGRESS_FIXTURE_ROOTS="$2"
suite="$3" out="$4"
mkdir "$out" || { echo "error: the suite needs a fresh output folder: $out" >&2; exit 1; }
app_run list "$out/list" 60 || { echo "error: the app listed no scenarios:" >&2; cat "$out/list" >&2; exit 1; }
# One window at a time: a case needs the keyboard, and the desktop has one.
selection=(--skips mac --instances 1)
if [[ "$suite" == engine ]]; then
    selection=(--skips mac-engine --instances 2)
else
    export DUSK_REGRESS_OWN_APP="$out/own-app"
    clang -O1 "$HERE/mac/own-app.c" -o "$DUSK_REGRESS_OWN_APP" || exit 1
fi
rc=0
python3 "$HERE/gui_parts.py" run --suite "$suite" --list "$out/list" "${selection[@]}" \
    --budget "${DUSK_REGRESS_GUI_BUDGET:-900}" --rerun-failed --out "$out" -- bash "$HERE/mac-suite.sh" --launch || rc=$?
cat "$out/all.log" || rc=1
python3 "$HERE/gui_parts.py" check --suite "$suite" --system mac "$out" || rc=1
for marker in "$out"/*.unsafe; do
    if [[ -e "$marker" ]]; then rc=1; fi
done
exit "$rc"
