# shellcheck shell=bash
# Scenario legs: the in-app scenario suite plus the black-box legs that spawn
# the real app and assert on what it prints. Sourced by linux.sh, and runnable
# on its own: bash scripts/regress/scenarios.sh [--gui] [--app <binary>]
#
# The black-box legs run several app processes at once, so each leg gets a
# throwaway HOME, TMPDIR, XDG base directories and runtime dir (sandbox_env), as does
# every other launch of the app in this file. The runtime dir is what
# keeps the single-instance slot private: makeSocketPath in
# src/util/SingleInstance.cpp keys the socket on $XDG_RUNTIME_DIR plus a hash of
# DISPLAY, so a per-leg runtime dir can never hand a session to (or steal one
# from) the maintainer's own running copy. HOME is private for the same reason
# one level up: dusk::fs::userConfigDir() resolves $HOME/.config and ignores
# XDG_CONFIG_HOME. DUSKSTUDIO_CONFIG_DIR names the same directory outright, so
# Recent Sessions, app config and crash logs stay out of the maintainer's
# profile, and a scenario run (which would otherwise get a throwaway config
# directory of its own) reads what a leg seeds there. The other XDG base
# directories move with it: a desktop session exports them as absolute paths
# into the real home, and the libraries under the app (GL shader caches,
# fontconfig) write there. DUSKSTUDIO_MUSIC_DIR puts the launch session and
# anything else the app would keep in the Music folder beside that home, not in
# its Music folder: that folder is the user's own as far as the app can tell,
# and gui.first_launch fails a launch session found inside it.
#
# Every wait takes an explicit budget in seconds. Each process gets its own
# stdout and stderr file - merging them would make marker order meaningless.
# Set DUSK_REGRESS_SCENARIO_KEEP=1 to keep a leg's directory for inspection.

SCENARIOS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/regress/null-audio.sh
source "${SCENARIOS_DIR}/null-audio.sh"
REPO_ROOT="${REPO_ROOT:-$(cd "${SCENARIOS_DIR}/../.." && pwd)}"
MINIMAL_SESSION="${SCENARIOS_DIR}/sessions/minimal/session.json"
SCENARIO_FIXTURE_ROOTS="${DUSK_REGRESS_FIXTURE_ROOTS:-${REPO_ROOT}/build-tests:${REPO_ROOT}/tests/fixtures}"

# The leg rows this file registers, in order. linux.sh reuses the list for its
# missing-binary skips so the two cannot drift apart.
SCENARIO_BB_LEG_NAMES=(
    bb-no-display
    bb-gnome-file-drop
    bb-x11-drop-input
    bb-handoff
    bb-crash-relaunch
    bb-no-runtime-dir
    bb-damaged-recent
    bb-clean-quit
    bb-interrupted-gui-suite
    bb-interrupted-gui-save
    bb-display-loss
    bb-keyboard-quit
    bb-native-stage-shortcuts
    bb-window-close
    bb-quit-twice
    bb-quit-during-mixdown
    bb-quit-save-rate
    bb-startup-scan
    bb-explicit-scan-shutdown
    bb-oop-child-kill
    bb-oop-quit-during-load
    bb-pipewire-clock
    bb-pipewire-loss
    bb-file-sync-faults
)
# One row per case of gnome-window-activation.sh, named as the macOS leg names
# its rows.
SCENARIO_WA_ROWS=(
    window-activation:launch
    window-activation:covered
    window-activation:minimized
    window-activation:handoff
)
# shellcheck disable=SC2034  # read by linux.sh
SCENARIO_LEG_NAMES=(scenario-fixtures scenarios-headless "${SCENARIO_BB_LEG_NAMES[@]}" "${SCENARIO_WA_ROWS[@]}")

SANDBOX_ENV=()

# sandbox_env <dir>: SANDBOX_ENV becomes the env assignments for a private
# HOME, TMPDIR and XDG base directories under <dir>, which must exist, and a
# private runtime dir. That one lives on a short path of its own
# (regress_runtime_dir), linked as <dir>/runtime; a second call for the same
# <dir> reuses it, and sandbox_remove takes it away with <dir>.
#
# PipeWire finds its socket through the runtime dir, and without it the engine
# falls back to ALSA and opens the first sound card directly. So PipeWire keeps
# a real one: the private null graph when null_audio_start brought it up,
# otherwise the machine's, which the app joins as an ordinary client instead of
# grabbing the maintainer's interface.
sandbox_env() {
    local dir="$1" runtime
    local pipewire_dir="${NULL_AUDIO_DIR:-${PIPEWIRE_RUNTIME_DIR:-${XDG_RUNTIME_DIR:-}}}"
    mkdir -p "$dir/home" "$dir/config" && mkdir -p -m 700 "$dir/tmp" || return 1
    if [[ -L "$dir/runtime" && -d "$dir/runtime" ]]; then
        runtime="$(readlink "$dir/runtime")"
    else
        runtime="$(regress_runtime_dir)" || return 1
        ln -sfn "$runtime" "$dir/runtime" || { rm -rf "$runtime"; return 1; }
    fi
    SANDBOX_ENV=(
        "HOME=$dir/home"
        "TMPDIR=$dir/tmp"
        "XDG_CONFIG_HOME=$dir/config"
        "XDG_DATA_HOME=$dir/home/.local/share"
        "XDG_CACHE_HOME=$dir/home/.cache"
        "XDG_STATE_HOME=$dir/home/.local/state"
        "XDG_RUNTIME_DIR=$runtime"
        "DUSKSTUDIO_CONFIG_DIR=$dir/home/.config/Dusk Studio"
        "DUSKSTUDIO_MUSIC_DIR=$dir/music"
    )
    if [[ -n "$pipewire_dir" ]]; then
        SANDBOX_ENV+=("PIPEWIRE_RUNTIME_DIR=$pipewire_dir")
    fi
}

# sandbox_remove <path>: removes <path> and the runtime dir of every sandbox
# sandbox_env made at <path> or one level below it.
sandbox_remove() {
    local path="$1" link target
    [[ -n "$path" && -e "$path" ]] || return 0
    # The damaged-recent leg leaves a 0000 directory behind on purpose.
    chmod -R u+rwX "$path" 2>/dev/null || true
    for link in "$path/runtime" "$path"/*/runtime; do
        [[ -L "$link" ]] || continue
        target="$(readlink "$link")"
        if [[ "${target##*/}" == dusk-rt.* && -d "$target" && ! -L "$target" && -O "$target" ]]; then
            rm -rf "$target"
        fi
    done
    rm -rf "$path"
}

# sandboxed <command...>: runs the command, shell functions included, with a
# private HOME, XDG base directories and runtime dir (see sandbox_env), removed
# afterwards.
sandboxed() {
    local dir rc=0
    dir="$(mktemp -d "${TMPDIR:-/tmp}/duskstudio-regress.XXXXXX")" || return 1
    regress_at_exit "sandbox_remove $(printf '%q' "$dir")"
    if sandbox_env "$dir"; then
        (
            export "${SANDBOX_ENV[@]}"
            unset DBUS_SESSION_BUS_ADDRESS
            "$@"
        ) || rc=$?
    else
        rc=1
    fi
    sandbox_remove "$dir"
    return "$rc"
}

BB_SDIR=""
BB_LEG=""
BB_DEADLINE=0
BB_TAGS=()
declare -A BB_PID=()
declare -A BB_EXIT=()

# ---------------------------------------------------------------- helpers

bb_begin() {
    local name="$1" budget="${2:-180}"
    BB_LEG="$name"
    BB_TAGS=()
    BB_PID=()
    BB_EXIT=()
    BB_SDIR="$(mktemp -d "${TMPDIR:-/tmp}/duskstudio-${name}.XXXXXX")" || return 1
    sandbox_env "$BB_SDIR" || return 1
    BB_DEADLINE=$((SECONDS + budget))
    return 0
}

bb_fail() {
    printf '    %s: %s\n' "$BB_LEG" "$*" >&2
    return 1
}

# Remaining seconds of the leg budget, capped at the caller's own budget so a
# wait can never outlive the leg.
bb_budget() {
    local want="$1"
    local left=$((BB_DEADLINE - SECONDS))
    ((left > 0)) || left=0
    ((want < left)) || want="$left"
    printf '%s' "$want"
}

# bb_spawn <tag> [VAR=value ...] -- <app args...>
# An entry with an empty value (VAR=) unsets that variable for the child, which
# is how the runtime-dir leg reaches the unset-XDG_RUNTIME_DIR branch.
bb_spawn() {
    local tag="$1"
    shift
    local -A assign=()
    local -a unsets=(WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS)
    assign[DISPLAY]="$XVFB_DISPLAY"

    local entry key value
    for entry in "${SANDBOX_ENV[@]}"; do
        assign["${entry%%=*}"]="${entry#*=}"
    done
    while [[ $# -gt 0 && "$1" != "--" ]]; do
        entry="$1"
        shift
        [[ "$entry" == *=* ]] || { bb_fail "bb_spawn: '$entry' is not VAR=value"; return 2; }
        key="${entry%%=*}"
        value="${entry#*=}"
        if [[ -z "$value" ]]; then
            unset 'assign[$key]'
            unsets+=("$key")
        else
            assign["$key"]="$value"
        fi
    done
    [[ "${1:-}" == "--" ]] || { bb_fail "bb_spawn: missing -- before the app arguments"; return 2; }
    shift

    local -a command=(env)
    for key in "${unsets[@]}"; do command+=(-u "$key"); done
    for key in "${!assign[@]}"; do command+=("$key=${assign[$key]}"); done
    command+=("$APP_BIN" "$@")

    "${command[@]}" >"$BB_SDIR/$tag.out" 2>"$BB_SDIR/$tag.err" &
    BB_PID[$tag]=$!
    BB_TAGS+=("$tag")
    return 0
}

bb_alive() {
    local pid="${BB_PID[$1]:-}"
    [[ -n "$pid" ]] || return 1
    kill -0 "$pid" 2>/dev/null
}

# bb_wait_exit <tag> <secs>: returns the app's exit status, or 124 if it is
# still running when the budget runs out. The status is also left in
# BB_EXIT[tag] for legs that accept more than one outcome.
bb_wait_exit() {
    local tag="$1" secs="$2"
    local pid="${BB_PID[$tag]:-}"
    [[ -n "$pid" ]] || { bb_fail "bb_wait_exit: no live process for '$tag'"; return 2; }
    local deadline=$((SECONDS + $(bb_budget "$secs")))
    while kill -0 "$pid" 2>/dev/null; do
        if ((SECONDS >= deadline)); then
            bb_fail "$tag still running after ${secs}s"
            return 124
        fi
        sleep 0.1
    done
    local rc=0
    wait "$pid" || rc=$?
    BB_EXIT[$tag]=$rc
    unset 'BB_PID[$tag]'
    return "$rc"
}

bb_wait_marker() {
    local tag="$1" literal="$2" secs="$3"
    local deadline=$((SECONDS + $(bb_budget "$secs")))
    while :; do
        if grep -qF -- "$literal" "$BB_SDIR/$tag.err" 2>/dev/null; then return 0; fi
        if ((SECONDS >= deadline)); then
            bb_fail "$tag never printed within ${secs}s: $literal"
            return 1
        fi
        sleep 0.1
    done
}

# bb_wait_any_marker <tag> <secs> <literal>...: succeeds when any one appears.
bb_wait_any_marker() {
    local tag="$1" secs="$2"
    shift 2
    local deadline=$((SECONDS + $(bb_budget "$secs"))) literal
    while :; do
        for literal in "$@"; do
            if grep -qF -- "$literal" "$BB_SDIR/$tag.err" 2>/dev/null; then return 0; fi
        done
        ((SECONDS < deadline)) || return 1
        sleep 0.1
    done
}

bb_assert_marker() {
    local tag="$1" literal="$2"
    if grep -qF -- "$literal" "$BB_SDIR/$tag.err" 2>/dev/null; then return 0; fi
    bb_fail "$tag did not print: $literal"
    return 1
}

# bb_case_skipped <tag> <case>: true when the app ran the case and it skipped,
# leaving the reason in REGRESS_SKIP_REASON for the leg to report as a SKIP.
bb_case_skipped() {
    local tag="$1" name="$2" line
    line="$(grep -m1 -F -- "[SKIP] ${name}: " "$BB_SDIR/$tag.out" 2>/dev/null)" || return 1
    REGRESS_SKIP_REASON="${name}: ${line#"[SKIP] ${name}: "}"
    return 0
}

# What the app prints, whatever the reason, when it runs without the
# single-instance slot.
BB_NO_SLOT=" - starting without the single-instance slot"

# bb_assert_slot <tag>: for a leg that hands sessions between instances, which
# without the slot can only time out on a reason that names something else.
bb_assert_slot() {
    local tag="$1" line
    line="$(grep -m1 -F -- "$BB_NO_SLOT" "$BB_SDIR/$tag.err" 2>/dev/null)" || return 0
    bb_fail "$tag runs without the single-instance slot the leg needs: ${line}"
    return 1
}

bb_assert_absent() {
    local tag="$1" literal="$2"
    grep -qF -- "$literal" "$BB_SDIR/$tag.err" 2>/dev/null || return 0
    bb_fail "$tag printed what it must not: $literal"
    return 1
}

# bb_assert_order <tag> <literal>...: each literal must appear after the one
# before it. Matching walks forward through the text, so a marker that repeats
# does not let a later one match an earlier copy.
bb_assert_order() {
    local tag="$1"
    shift
    local text rest prefix marker at=0
    text="$(cat "$BB_SDIR/$tag.err" 2>/dev/null || true)"
    for marker in "$@"; do
        rest="${text:at}"
        prefix="${rest%%"$marker"*}"
        if [[ "$prefix" == "$rest" ]]; then
            bb_fail "$tag: expected after the previous marker: $marker"
            return 1
        fi
        at=$((at + ${#prefix} + ${#marker}))
    done
    return 0
}

# bb_child_pid <tag> <name>: pids of the app's own children only. Never a bare
# pkill - the maintainer runs Dusk Studio on the same box, and a pattern kill
# would take their session down with the leg.
bb_child_pid() {
    local pid="${BB_PID[$1]:-}"
    [[ -n "$pid" ]] || return 1
    pgrep -P "$pid" -f -- "$2" 2>/dev/null | head -1
}

# bb_end <rc>: kill every survivor, show the stderr of each process when the
# leg failed, drop the directory. Returns the leg's own status.
bb_end() {
    local rc="${1:-0}" tag pid file
    for tag in ${BB_TAGS[@]+"${BB_TAGS[@]}"}; do
        pid="${BB_PID[$tag]:-}"
        [[ -n "$pid" ]] || continue
        kill -9 "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    if ((rc != 0 && rc != REGRESS_SKIP_RC)) && [[ -n "$BB_SDIR" ]]; then
        for file in "$BB_SDIR"/*.err; do
            [[ -e "$file" ]] || continue
            printf '  --- %s ---\n' "$(basename "$file")"
            sed 's/^/  /' "$file"
        done
    fi
    if [[ -n "$BB_SDIR" ]]; then
        if [[ "${DUSK_REGRESS_SCENARIO_KEEP:-0}" == 1 ]]; then
            printf '  kept %s (runtime dir %s)\n' "$BB_SDIR" "$(readlink "$BB_SDIR/runtime")"
        else
            sandbox_remove "$BB_SDIR"
        fi
    fi
    BB_SDIR=""
    BB_TAGS=()
    BB_PID=()
    return "$rc"
}

# bb_session <name>: a private copy of the checked-in minimal session, so a leg
# never autosaves into the working tree. Echoes the path of the session json.
bb_session() {
    local name="$1" file="${2:-session.json}"
    mkdir -p "$BB_SDIR/$name" || return 1
    cp "$MINIMAL_SESSION" "$BB_SDIR/$name/$file" || return 1
    printf '%s' "$BB_SDIR/$name/$file"
}

# ------------------------------------------------------- capability probes

SCENARIOS_LIST=""
SCENARIOS_LIST_READ=0

# Reads DUSKSTUDIO_RUN_SCENARIOS=list once. The env gate does not exist in every
# build, and a binary without it would launch the full GUI and sit there, so the
# string has to be in the binary before the probe is allowed to run it.
scenarios_list() {
    if ((SCENARIOS_LIST_READ)); then
        printf '%s' "$SCENARIOS_LIST"
        return 0
    fi
    SCENARIOS_LIST_READ=1
    if scenarios_binary_has DUSKSTUDIO_RUN_SCENARIOS; then
        SCENARIOS_LIST="$(sandboxed_app_run 60 list 2>/dev/null || true)"
    fi
    printf '%s' "$SCENARIOS_LIST"
}

# sandboxed_app_run <secs> <scenario spec>: the in-app suite on its own display,
# in a sandbox that goes away with the run.
sandboxed_app_run() (
    local secs="$1" spec="$2" dir rc=0
    # A signal lands between xvfb_run's start and stop, so the EXIT trap stops
    # the session too; the caller's own session is not this call's to stop.
    XVFB_PID="" XVFB_DISPLAY_FILE="" XVFB_LOG_FILE="" XVFB_LIBGL_SAVED=0
    dir="$(mktemp -d "${TMPDIR:-/tmp}/duskstudio-scenarios.XXXXXX")" || return 1
    trap 'sandbox_remove "$dir"; [[ -z "$XVFB_PID$XVFB_DISPLAY_FILE$XVFB_LOG_FILE" ]] || xvfb_session_stop' EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    trap 'exit 129' HUP
    if sandbox_env "$dir"; then
        # SIGTERM opens the save-before-quit prompt and can interrupt a GUI assertion.
        xvfb_run "$secs" --hard-timeout env -u DBUS_SESSION_BUS_ADDRESS "${SANDBOX_ENV[@]}" \
            "DUSKSTUDIO_RUN_SCENARIOS=${spec}" \
            "DUSKSTUDIO_FIXTURE_DIR=${SCENARIO_FIXTURE_ROOTS}" \
            "$APP_BIN" || rc=$?
    else
        rc=1
    fi
    return "$rc"
)

scenarios_binary_has() {
    grep -q -a -- "$1" "$APP_BIN" 2>/dev/null
}

scenarios_has_quit_timer() { scenarios_binary_has DUSKSTUDIO_QUIT_AFTER_MS; }
scenarios_has_startup_markers() { scenarios_binary_has "Dusk Studio/startup"; }
# grep reads the listing to its end: one that left at the match would close the
# pipe under the writer, and pipefail makes that a case that is not there.
scenarios_has_case() { scenarios_list | grep -F -- "$1" >/dev/null; }

# ------------------------------------------------------------- the legs

leg_bb_no_display() {
    bb_begin bb-no-display 60 || return 1
    local rc=0
    bb_no_display_body || rc=$?
    bb_end "$rc"
}

bb_no_display_body() {
    local tag display rc
    for tag in unset unreachable; do
        display=""
        [[ "$tag" != unreachable ]] || display=":65535"
        bb_spawn "$tag" "DISPLAY=$display" "DUSKSTUDIO_NATIVE_WAYLAND=" -- || return 1
        rc=0
        bb_wait_exit "$tag" 20 || rc=$?
        [[ "$rc" -eq 1 ]] || { bb_fail "$tag returned $rc instead of rejecting startup with status 1"; return 1; }
        bb_assert_marker "$tag" "Dusk Studio needs an X11 display and could not open one." || return 1
        if [[ "$tag" == unset ]]; then
            bb_assert_marker "$tag" "No display was found (DISPLAY is unset)." || return 1
        else
            bb_assert_marker "$tag" "DISPLAY is set (:65535) but connecting to it failed" || return 1
        fi
    done
}

# A desktop file drag, which the in-process scenarios cannot make: GTK file
# drags reach the app through Mutter's Xwayland relay in a private headless
# GNOME session that brings its own display, so this leg needs no Xvfb.
leg_bb_gnome_file_drop() {
    local -a needs=()
    local tool
    for tool in mutter Xwayland dbus-run-session xdotool import fusermount3; do
        command -v "$tool" >/dev/null 2>&1 || needs+=("$tool")
    done
    # The same interpreter the leg runs: an empty environment, no user site.
    env -i PATH=/usr/local/bin:/usr/bin:/bin python3 -I \
        -c 'import gi, numpy, PIL; gi.require_version("Gtk", "4.0"); from gi.repository import Gtk' \
        2>/dev/null || needs+=("python3 with GTK 4, NumPy and Pillow")
    if ((${#needs[@]})); then
        REGRESS_SKIP_REASON="needs ${needs[*]}"
        return "$REGRESS_SKIP_RC"
    fi
    local pipewire_dir="${NULL_AUDIO_DIR:-${PIPEWIRE_RUNTIME_DIR:-${XDG_RUNTIME_DIR:-}}}"
    local no_socket="no PipeWire socket; the app would open the sound card through ALSA"
    if [[ ! -S "${pipewire_dir}/pipewire-0" ]]; then
        REGRESS_SKIP_REASON="$no_socket"
        return "$REGRESS_SKIP_RC"
    fi
    local rc=0
    DUSK_REGRESS_PIPEWIRE_DIR="$pipewire_dir" bash "${SCENARIOS_DIR}/gnome-file-drop.sh" "$APP_BIN" || rc=$?
    # The script skips only when the socket has gone since the check above.
    if ((rc == REGRESS_SKIP_RC)); then
        REGRESS_SKIP_REASON="$no_socket"
    fi
    return "$rc"
}

# Whether the main window comes forward under GNOME on launch and on a
# handoff, in a private headless GNOME session as bb-gnome-file-drop runs.
# Records one row per case from the PASS/FAIL lines the script prints.
scenarios_window_activation_leg() {
    local -a needs=()
    local tool row
    for tool in mutter Xwayland dbus-run-session xdotool xprop import fusermount3; do
        command -v "$tool" >/dev/null 2>&1 || needs+=("$tool")
    done
    env -i PATH=/usr/local/bin:/usr/bin:/bin python3 -I \
        -c 'import gi, numpy, PIL; gi.require_version("Gtk", "4.0"); from gi.repository import Gtk' \
        2>/dev/null || needs+=("python3 with GTK 4, NumPy and Pillow")
    local pipewire_dir="${NULL_AUDIO_DIR:-${PIPEWIRE_RUNTIME_DIR:-${XDG_RUNTIME_DIR:-}}}"
    local skip=""
    if ((${#needs[@]})); then
        skip="needs ${needs[*]}"
    elif [[ ! -S "${pipewire_dir}/pipewire-0" ]]; then
        skip="no PipeWire socket; the app would open the sound card through ALSA"
    fi
    if [[ -n "$skip" ]]; then
        for row in "${SCENARIO_WA_ROWS[@]}"; do regress_skip "$row" "$skip"; done
        return 0
    fi

    printf '\n--- window-activation ---\n'
    local start=$SECONDS out rc=0
    out="$(DUSK_REGRESS_PIPEWIRE_DIR="$pipewire_dir" \
        bash "${SCENARIOS_DIR}/gnome-window-activation.sh" "$APP_BIN" 2>&1)" || rc=$?
    printf '%s\n' "$out"
    if ((rc == REGRESS_SKIP_RC)); then
        for row in "${SCENARIO_WA_ROWS[@]}"; do
            regress_skip "$row" "no PipeWire socket; the app would open the sound card through ALSA"
        done
        return 0
    fi
    local line verdict secs note whole passed=0
    whole="$(grep -m1 -E '^FAIL (setup|driver) ' <<<"$out" | sed -E 's/^FAIL [a-z]+ \[[0-9]+s\]: //')" || true
    for row in "${SCENARIO_WA_ROWS[@]}"; do
        line="$(grep -m1 -E "^(PASS|FAIL) ${row#window-activation:} \[[0-9]+s\]: " <<<"$out")" || true
        if [[ -z "$line" ]]; then
            regress_record "$row" FAIL "$((SECONDS - start))" "no result: ${whole:-exit ${rc}}"
            continue
        fi
        verdict="${line%% *}"
        secs="$(sed -E 's/^[A-Z]+ [a-z]+ \[([0-9]+)s\].*/\1/' <<<"$line")"
        note="${line#*]: }"
        if [[ "$verdict" == PASS ]]; then passed=$((passed + 1)); fi
        regress_record "$row" "$verdict" "$secs" "$note"
    done
    # Every case passed but the session around them did not end cleanly.
    if ((rc != 0 && passed == ${#SCENARIO_WA_ROWS[@]})); then
        regress_record window-activation:session FAIL "$((SECONDS - start))" "exit ${rc}"
    fi
}

# XDND drops in orders a desktop seldom produces, link drags, and a pointer
# device added after launch, against the app on a bare X server. The leg runs
# its own Xvfb, because adding a pointer changes the display for every client.
leg_bb_x11_drop_input() {
    local -a needs=()
    local tool
    for tool in Xvfb xdotool import gcc; do
        command -v "$tool" >/dev/null 2>&1 || needs+=("$tool")
    done
    printf '#include <X11/extensions/XInput2.h>\n#include <X11/extensions/XTest.h>\n' \
        | gcc -E -x c - >/dev/null 2>&1 || needs+=("the libXi and libXtst headers")
    # The same interpreter the leg runs: an empty environment, no user site.
    env -i PATH=/usr/local/bin:/usr/bin:/bin python3 -I -c 'import numpy, PIL' 2>/dev/null \
        || needs+=("python3 with NumPy and Pillow")
    if ((${#needs[@]})); then
        REGRESS_SKIP_REASON="needs ${needs[*]}"
        return "$REGRESS_SKIP_RC"
    fi
    local pipewire_dir="${NULL_AUDIO_DIR:-${PIPEWIRE_RUNTIME_DIR:-${XDG_RUNTIME_DIR:-}}}"
    local no_socket="no PipeWire socket; the app would open the sound card through ALSA"
    if [[ ! -S "${pipewire_dir}/pipewire-0" ]]; then
        REGRESS_SKIP_REASON="$no_socket"
        return "$REGRESS_SKIP_RC"
    fi
    local rc=0
    DUSK_REGRESS_PIPEWIRE_DIR="$pipewire_dir" bash "${SCENARIOS_DIR}/x11-drop-input.sh" "$APP_BIN" || rc=$?
    if ((rc == REGRESS_SKIP_RC)); then
        REGRESS_SKIP_REASON="$no_socket"
    fi
    return "$rc"
}

leg_bb_handoff() {
    bb_begin bb-handoff 240 || return 1
    local rc=0
    bb_handoff_body || rc=$?
    bb_end "$rc"
}

bb_handoff_body() {
    local first second
    first="$(bb_session first)" || return 1
    # A distinct file name: the load line reports the file name only, so naming
    # both session.json would not prove the second launch is what reloaded.
    second="$(bb_session second handoff.json)" || return 1

    bb_spawn A "DUSKSTUDIO_LOAD_SESSION=$first" -- || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 120 || return 1
    bb_assert_slot A || return 1

    bb_spawn B -- "$second" || return 1
    bb_wait_exit B 60 || return 1

    bb_alive A || { bb_fail "the first instance exited on the handoff"; return 1; }
    bb_wait_marker A "[Dusk Studio/Load] handoff.json" 60 || return 1
    return 0
}

leg_bb_crash_relaunch() {
    bb_begin bb-crash-relaunch 300 || return 1
    local rc=0
    bb_crash_relaunch_body || rc=$?
    bb_end "$rc"
}

bb_crash_relaunch_body() {
    local session
    session="$(bb_session crashed)" || return 1

    bb_spawn A "DUSKSTUDIO_LOAD_SESSION=$session" -- || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 120 || return 1
    bb_assert_slot A || return 1

    kill -9 "${BB_PID[A]}" 2>/dev/null || true
    wait "${BB_PID[A]}" 2>/dev/null || true
    unset 'BB_PID[A]'

    bb_spawn B -- "$session" || return 1
    bb_spawn C -- "$session" || return 1

    local deadline=$((SECONDS + $(bb_budget 120))) live=2
    while ((SECONDS < deadline)); do
        live=0
        if bb_alive B; then live=$((live + 1)); fi
        if bb_alive C; then live=$((live + 1)); fi
        if ((live == 1)); then break; fi
        sleep 0.2
    done

    if ((live != 1)); then
        bb_fail "expected exactly one surviving instance, found ${live}"
        return 1
    fi

    local survivor departed
    if bb_alive B; then survivor=B; departed=C; else survivor=C; departed=B; fi
    bb_wait_exit "$departed" 30 || {
        bb_fail "$departed handed the session over but exited ${BB_EXIT[$departed]:-?}"
        return 1
    }
    bb_assert_absent "$survivor" \
        "the socket a crashed instance left behind could not be removed" || return 1
    return 0
}

leg_bb_no_runtime_dir() {
    bb_begin bb-no-runtime-dir 240 || return 1
    local rc=0
    bb_no_runtime_dir_body || rc=$?
    bb_end "$rc"
}

bb_no_runtime_dir_body() {
    local session
    session="$(bb_session unslotted)" || return 1

    local -a quit_timer=()
    if scenarios_has_quit_timer; then quit_timer+=("DUSKSTUDIO_QUIT_AFTER_MS=8000"); fi

    bb_spawn A "XDG_RUNTIME_DIR=" "DUSKSTUDIO_LOAD_SESSION=$session" \
        ${quit_timer[@]+"${quit_timer[@]}"} -- || return 1

    bb_wait_marker A "XDG_RUNTIME_DIR is unset or not an absolute path" 60 || return 1
    bb_assert_marker A "$BB_NO_SLOT" || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 120 || return 1

    if scenarios_has_quit_timer; then
        bb_wait_exit A 60 || return 1
        return 0
    fi
    # No quit timer in this build: SIGTERM has no handler, so the exit status
    # carries no information and only the markers above are the assertion.
    kill "${BB_PID[A]}" 2>/dev/null || true
    bb_wait_exit A 30 || true
    return 0
}

leg_bb_damaged_recent() {
    bb_begin bb-damaged-recent 240 || return 1
    local rc=0
    bb_damaged_recent_body || rc=$?
    bb_end "$rc"
}

bb_damaged_recent_body() {
    local session dir
    session="$(bb_session damaged)" || return 1
    dir="$(dirname "$session")"
    mkdir -p "$dir/audio" || return 1
    chmod 000 "$dir/audio" || return 1
    mkdir -p "$BB_SDIR/home/.config/Dusk Studio" || return 1
    printf '%s\n' "$dir" >"$BB_SDIR/home/.config/Dusk Studio/recent.txt" || return 1

    bb_spawn A -- || return 1
    bb_wait_marker A "[Dusk Studio/startup] picker requested recents=1" 90 || return 1

    # GLX under Xvfb is not guaranteed, so on some hosts the picker legitimately
    # declines. What it may never do is stay silent about which happened. On a
    # host where GLX does work, DUSK_REGRESS_REQUIRE_PICKER=1 demands the window.
    if [[ "${DUSK_REGRESS_REQUIRE_PICKER:-0}" == 1 ]]; then
        bb_wait_marker A "[Dusk Studio/startup] picker shown" 60 || return 1
    elif ! bb_wait_any_marker A 60 "[Dusk Studio/startup] picker shown" \
            "[Dusk Studio/startup] picker unavailable on this display"; then
        bb_fail "the picker neither showed nor explained itself"
        return 1
    fi

    sleep 8
    bb_alive A || { bb_fail "the picker took the window down with it"; return 1; }
    # The markers are the assertion; how the app then quits is the quit legs'
    # job, and SIGTERM has no handler (#507), so its status says nothing.
    kill "${BB_PID[A]}" 2>/dev/null || true
    bb_wait_exit A 30 || true
    return 0
}

leg_bb_native_stage_shortcuts() {
    [[ -n "$NULL_AUDIO_DIR" && -S "$NULL_AUDIO_DIR/pipewire-0" ]] || {
        REGRESS_SKIP_REASON="needs private null audio"
        return "$REGRESS_SKIP_RC"
    }
    bb_begin bb-native-stage-shortcuts 180 || return 1
    local rc=0
    bb_native_stage_shortcuts_body || rc=$?
    bb_end "$rc"
}

bb_native_stage_shortcuts_body() {
    local session
    session="$(bb_session native-stage-shortcuts)" || return 1
    printf '%s\n' '{"version":6,"aux_lanes":[{"plugin_slots":[{"builtin_id":"dusk.builtin.utility"}]}]}' >"$session"
    : >"$BB_SDIR/alsa.conf"
    bb_spawn A "DUSKSTUDIO_LOAD_SESSION=$session" "ALSA_CONFIG_PATH=$BB_SDIR/alsa.conf" \
        "PIPEWIRE_REMOTE=pipewire-0" "DUSKSTUDIO_QUIT_AFTER_MS=" "DUSKSTUDIO_STAGE_PROBE=1" \
        "DUSKSTUDIO_RUN_SCENARIOS=" "DUSKSTUDIO_RUN_SELFTEST=" -- || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 60 || return 1
    DISPLAY="$XVFB_DISPLAY" timeout "$(bb_budget 100)" python3 \
        "$SCENARIOS_DIR/native_stage_shortcuts.py" "${BB_PID[A]}" "$BB_SDIR" || return 1
}

leg_bb_keyboard_quit() {
    bb_begin bb-keyboard-quit 120 || return 1
    local rc=0
    bb_keyboard_quit_body || rc=$?
    bb_end "$rc"
}

bb_keyboard_quit_body() {
    local session
    session="$(bb_session keyboard-quit)" || return 1
    bb_spawn A "DUSKSTUDIO_LOAD_SESSION=$session" "DUSKSTUDIO_QUIT_AFTER_MS=" \
        "DUSKSTUDIO_RUN_SCENARIOS=" "DUSKSTUDIO_RUN_SELFTEST=" -- || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 60 || return 1
    local -a windows=()
    local deadline=$((SECONDS + $(bb_budget 30)))
    while :; do
        mapfile -t windows < <(DISPLAY="$XVFB_DISPLAY" timeout 5 \
            xdotool search --onlyvisible --pid "${BB_PID[A]}")
        ((${#windows[@]} == 0)) || break
        ((SECONDS < deadline)) || { bb_fail "main window not found"; return 1; }
        sleep 0.2
    done
    DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool windowfocus --sync "${windows[0]}" || return 1
    DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool key --clearmodifiers ctrl+q || return 1
    bb_wait_exit A 30 || return 1
    bb_assert_order A "${BB_SHUTDOWN_ORDER[@]}" || return 1
}

leg_bb_window_close() {
    bb_begin bb-window-close 120 || return 1
    local rc=0 holder=""
    bb_window_close_body || rc=$?
    if [[ -n "$holder" ]]; then
        kill "$holder" 2>/dev/null || true
        wait "$holder" 2>/dev/null || true
    fi
    bb_end "$rc"
}

# The window's close button on a session that has just opened and is unchanged:
# the quit goes straight to the shutdown, with no prompt, and a second close
# lands on the latch. The close is sent to the window titled Dusk Studio, never
# to whichever window the process shows first, which can be a drop shadow.
bb_window_close_body() {
    local session
    session="$(bb_session window-close)" || return 1
    DISPLAY="$XVFB_DISPLAY" python3 "${SCENARIOS_DIR}/x11_close.py" hold \
        >"$BB_SDIR/holder.out" 2>&1 &
    holder=$!
    local deadline=$((SECONDS + $(bb_budget 10)))
    until grep -qx ready "$BB_SDIR/holder.out" 2>/dev/null; do
        kill -0 "$holder" 2>/dev/null || { bb_fail "x11_close.py hold: $(cat "$BB_SDIR/holder.out")"; return 1; }
        ((SECONDS < deadline)) || { bb_fail "x11_close.py hold never became ready"; return 1; }
        sleep 0.1
    done

    bb_spawn A "DUSKSTUDIO_LOAD_SESSION=$session" "DUSKSTUDIO_QUIT_AFTER_MS=" \
        "DUSKSTUDIO_RUN_SCENARIOS=" "DUSKSTUDIO_RUN_SELFTEST=" -- || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 60 || return 1
    local window="" id
    deadline=$((SECONDS + $(bb_budget 30)))
    while [[ -z "$window" ]]; do
        while read -r id; do
            if [[ "$(DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool getwindowname "$id" 2>/dev/null)" == "Dusk Studio" ]]; then
                window="$id"
                break
            fi
        done < <(DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool search --onlyvisible --pid "${BB_PID[A]}")
        [[ -n "$window" ]] && break
        ((SECONDS < deadline)) || { bb_fail "no visible window titled Dusk Studio"; return 1; }
        sleep 0.2
    done
    DISPLAY="$XVFB_DISPLAY" python3 "${SCENARIOS_DIR}/x11_close.py" close "$window" 2 || return 1
    if ! bb_wait_exit A 30; then
        bb_fail "an unchanged session asked before quitting, or the close was lost"
        return 1
    fi
    bb_assert_order A "${BB_SHUTDOWN_ORDER[@]}" || return 1
    bb_assert_marker A "re-entry ignored: shutdown already in progress" || return 1
}

leg_bb_interrupted_gui_suite() {
    bb_begin bb-interrupted-gui-suite 120 || return 1
    local rc=0
    bb_interrupted_gui_suite_body || rc=$?
    bb_end "$rc"
}

bb_interrupted_gui_suite_body() {
    bb_spawn A "DUSKSTUDIO_RUN_SCENARIOS=gui:gui.window_keys" \
        "DUSKSTUDIO_QUIT_AFTER_MS=" "DUSKSTUDIO_RUN_SELFTEST=" -- || return 1
    bb_wait_marker A "[RUN] gui.window_keys" 60 || return 1
    # Interrupt the full-screen animation while its restoration cleanup is pending.
    sleep 0.5
    if grep -qE '^\[(PASS|FAIL|SKIP)\] gui.window_keys' "$BB_SDIR/A.out"; then
        bb_fail "window_keys finished before it could be interrupted"
        return 1
    fi
    kill -TERM "${BB_PID[A]}" || return 1
    bb_wait_exit A 30 || return 1
    bb_assert_order A "[Dusk Studio/scenario] window cleanup audio=live" \
        "${BB_SHUTDOWN_ORDER[@]}" || return 1
    if grep -qE '^=== scenarios:|^\[(PASS|FAIL|SKIP)\] gui.window_keys' "$BB_SDIR/A.out"; then
        bb_fail "the interrupted suite reported completion"
        return 1
    fi
}

leg_bb_interrupted_gui_save() {
    bb_begin bb-interrupted-gui-save 120 || return 1
    local rc=0
    bb_interrupted_gui_save_body || rc=$?
    bb_end "$rc"
}

bb_interrupted_gui_save_body() {
    bb_spawn A "DUSKSTUDIO_RUN_SCENARIOS=gui:gui.interrupted_quit_save" \
        "DUSKSTUDIO_QUIT_AFTER_MS=" "DUSKSTUDIO_RUN_SELFTEST=" -- || return 1
    bb_wait_marker A "[Dusk Studio/scenario] external quit ready" 60 || return 1
    kill -TERM "${BB_PID[A]}" || return 1
    bb_wait_marker A "[Dusk Studio/scenario] external quit prompt ready" 30 || return 1
    local window="" id width="" height="" key value
    while read -r id; do
        if [[ "$(DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool getwindowname "$id" 2>/dev/null)" == "Dusk Studio" ]]; then
            window="$id"
            break
        fi
    done < <(DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool search --onlyvisible --pid "${BB_PID[A]}")
    [[ -n "$window" ]] || { bb_fail "main window not found"; return 1; }
    while IFS='=' read -r key value; do
        case "$key" in WIDTH) width="$value" ;; HEIGHT) height="$value" ;; esac
    done < <(DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool getwindowgeometry --shell "$window")
    [[ "$width" =~ ^[0-9]+$ && "$height" =~ ^[0-9]+$ ]] || return 1
    DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool windowfocus --sync "$window" || return 1
    # The centred 440x200 quit dialog puts Save 141px right and 58px down from the window centre.
    DISPLAY="$XVFB_DISPLAY" timeout 5 xdotool mousemove --window "$window" \
        "$((width / 2 + 141))" "$((height / 2 + 58))" click 1 || return 1
    bb_wait_exit A 30 || return 1
    bb_assert_order A "[Dusk Studio/scenario] interrupted save cleanup audio=live" \
        "phase 1: stop autosave timer" "phase 3: audio callback already detached (skipping)" \
        "phase 3b: release plugin resources (setActive(false) on each)" \
        "phase 7b: posting systemRequestedQuit" || return 1
    if grep -qE '^=== scenarios:|^\[(PASS|FAIL|SKIP)\] gui.interrupted_quit_save' "$BB_SDIR/A.out"; then
        bb_fail "the interrupted suite reported completion"
        return 1
    fi
    python3 - "$BB_SDIR/music/Interrupted quit/session.json" <<'PY'
import json, math, sys
with open(sys.argv[1]) as saved:
    session = json.load(saved)
assert math.isclose(session['tracks'][0]['fader_db'], -19.0, abs_tol=1e-6)
PY
}

leg_bb_clean_quit() {
    bb_begin bb-clean-quit 240 || return 1
    local rc=0
    bb_clean_quit_body || rc=$?
    bb_end "$rc"
}

# The tail phases run on a callAsync, so 8 is printed before 6, 7 and 7b.
# Numeric order would be the wrong assertion.
BB_SHUTDOWN_ORDER=(
    "phase 1: stop autosave timer"
    "phase 2: stop transport (commits in-flight recording)"
    "phase 2b: write MIDI recovery files"
    "phase 3: detach audio callback"
    "phase 3b: release plugin resources (setActive(false) on each)"
    "phase 4: drop plugin editor windows"
    "phase 5: flush window operations"
    "phase 5b: clear keyboard focus from every top-level window"
    "phase 8: beginSafeShutdown returning to message loop (yield to mutter)"
    "phase 6: hide main window"
    "phase 7: defer systemRequestedQuit to next message-loop tick"
    "phase 7b: posting systemRequestedQuit"
)

bb_clean_quit_body() {
    local session
    session="$(bb_session quit)" || return 1

    bb_spawn A "DUSKSTUDIO_LOAD_SESSION=$session" "DUSKSTUDIO_QUIT_AFTER_MS=8000" -- || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 120 || return 1
    bb_wait_exit A 90 || return 1
    bb_assert_order A "${BB_SHUTDOWN_ORDER[@]}" || return 1
    return 0
}

leg_bb_quit_twice() {
    bb_begin bb-quit-twice 240 || return 1
    local rc=0
    bb_quit_twice_body || rc=$?
    bb_end "$rc"
}

bb_quit_twice_body() {
    local session
    session="$(bb_session quit-twice)" || return 1

    # The first quit reaches systemRequestedQuit within a few milliseconds, so
    # only a second timer firing on the same tick can meet the latch.
    bb_spawn A "DUSKSTUDIO_LOAD_SESSION=$session" "DUSKSTUDIO_QUIT_AFTER_MS=8000,8000" -- \
        || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 120 || return 1
    bb_wait_exit A 90 || return 1
    bb_assert_order A "${BB_SHUTDOWN_ORDER[@]}" || return 1

    local seen
    seen="$(grep -c -F -- "re-entry ignored: shutdown already in progress" \
        "$BB_SDIR/A.err" || true)"
    if [[ "$seen" != 1 ]]; then
        bb_fail "the second quit was ignored ${seen} times, expected once"
        return 1
    fi
    return 0
}

leg_bb_quit_during_mixdown() {
    bb_begin bb-quit-during-mixdown 240 || return 1
    local rc=0
    bb_quit_during_mixdown_body || rc=$?
    bb_end "$rc"
}

# Cmd+Q while a mixdown renders: the quit cancels the render and waits for its
# worker to hand the transport and the audio callback back before the shutdown
# stops or detaches either, then the app exits cleanly.
bb_quit_during_mixdown_body() {
    bb_spawn A "DUSKSTUDIO_RUN_SCENARIOS=gui:gui.quit_during_mixdown" -- || return 1
    local rc=0
    bb_wait_exit A 120 || rc=$?
    if ((rc != 0)); then
        bb_fail "the quit during a mixdown exited with status $rc"
        return 1
    fi
    bb_case_skipped A gui.quit_during_mixdown && return "$REGRESS_SKIP_RC"
    bb_assert_order A \
        "phase 0: cancel the running render before quitting" \
        "phase 0b: render stopped, quit continues" \
        "${BB_SHUTDOWN_ORDER[@]}" || return 1
    return 0
}

leg_bb_quit_save_rate() {
    bb_begin bb-quit-save-rate 180 || return 1
    local rc=0
    bb_quit_save_rate_body || rc=$?
    bb_end "$rc"
}

# The quit prompt's Save on a session that has never been saved detaches the
# audio callback, which zeroes the engine's running rate, before it saves through
# Save As; the session it writes must still carry the rate the device ran at.
# gui.quit_save_stamps_rate saves into the sandbox's Music folder, under a folder
# named after that rate.
bb_quit_save_rate_body() {
    bb_spawn A "DUSKSTUDIO_RUN_SCENARIOS=gui:gui.quit_save_stamps_rate" -- || return 1
    local rc=0
    bb_wait_exit A 120 || rc=$?
    if ((rc != 0)); then
        bb_fail "the quit prompt's Save exited with status $rc"
        sed 's/^/  /' "$BB_SDIR/A.out" >&2 || true
        return 1
    fi
    bb_case_skipped A gui.quit_save_stamps_rate && return "$REGRESS_SKIP_RC"
    bb_assert_marker A "phase 3: audio callback already detached (skipping)" || return 1

    local -a saved=("$BB_SDIR/music/Quit save at "*/session.json)
    if [[ ! -f "${saved[0]}" ]]; then
        bb_fail "the quit prompt's Save wrote no session under $BB_SDIR/music"
        return 1
    fi
    local folder rate stamped
    folder="$(basename "$(dirname "${saved[0]}")")"
    rate="${folder#Quit save at }"
    stamped="$(sed -n 's/.*"session_sample_rate"[[:space:]]*:[[:space:]]*\([0-9.]*\).*/\1/p' \
        "${saved[0]}" | head -1)"
    if [[ -z "$stamped" ]]; then
        bb_fail "the session saved from the quit prompt has no session_sample_rate"
        return 1
    fi
    if [[ "${stamped%.*}" != "$rate" ]]; then
        bb_fail "the session saved from the quit prompt is stamped ${stamped} Hz, not the device's ${rate} Hz"
        return 1
    fi
    return 0
}

leg_bb_startup_scan() {
    bb_begin bb-startup-scan 300 || return 1
    local rc=0
    bb_startup_scan_body || rc=$?
    bb_end "$rc"
}

# Settings > General > Scan plugins on startup: off by default, and when on it
# runs the same progress window and reports to the log instead of an alert.
bb_startup_scan_body() {
    local session dir
    session="$(bb_session startup-scan)" || return 1

    bb_spawn off "DUSKSTUDIO_LOAD_SESSION=$session" "DUSKSTUDIO_QUIT_AFTER_MS=8000" -- || return 1
    bb_wait_marker off "[Dusk Studio] startup plugin scan: toggle=off - skipped" 120 || return 1
    bb_wait_exit off 90 || return 1
    bb_assert_absent off "[Dusk Studio] startup plugin scan: showing progress modal" || return 1

    # The directory sandbox_env names in DUSKSTUDIO_CONFIG_DIR (see the top of
    # this file), so this is the one root the app consults.
    dir="$BB_SDIR/home/.config/Dusk Studio"
    mkdir -p "$dir" || return 1
    printf 'scan_plugins_on_startup=1\n' > "$dir/app-config.properties" || return 1

    # No quit timer: the scan takes as long as this machine's collection needs,
    # and bb_end ends the process once the report has been printed.
    bb_spawn on "DUSKSTUDIO_LOAD_SESSION=$session" -- || return 1
    bb_wait_marker on "[Dusk Studio] startup plugin scan: toggle=ON - deferring progress modal" 120 || return 1
    bb_wait_marker on "[Dusk Studio] startup plugin scan: showing progress modal" 60 || return 1
    bb_wait_marker on "[Dusk Studio] Scan-on-startup: finished, added " 180 || return 1
    bb_alive on || { bb_fail "the app exited before the scan report could be read"; return 1; }
    return 0
}

leg_bb_oop_child_kill() {
    bb_begin bb-oop-child-kill 300 || return 1
    local rc=0
    bb_oop_child_kill_body || rc=$?
    bb_end "$rc"
}

# Mints a session holding one sandboxable plugin insert, an LV2 the standard
# host loads. Echoes its session.json.
bb_mint_oop_session() {
    local name="$1"
    local dir="$BB_SDIR/$name"
    mkdir -p "$dir" || return 1
    # On the leg's shared display, not through xvfb_run: that would start and
    # stop a second server and leave XVFB_DISPLAY pointing at the dead one.
    if ! env -u WAYLAND_DISPLAY -u DBUS_SESSION_BUS_ADDRESS "DISPLAY=$XVFB_DISPLAY" \
        "${SANDBOX_ENV[@]}" \
        DUSKSTUDIO_RUN_SCENARIOS=session.mint_oop_fixture \
        "DUSKSTUDIO_SCENARIO_OUT=$dir/session.json" \
        "DUSKSTUDIO_FIXTURE_DIR=${SCENARIO_FIXTURE_ROOTS}" \
        timeout --kill-after=10 120 "$APP_BIN" >"$BB_SDIR/mint.out" 2>"$BB_SDIR/mint.err"; then
        bb_fail "minting the sandboxed-plugin session failed"
        return 1
    fi
    [[ -f "$dir/session.json" ]] || { bb_fail "the mint scenario wrote no session"; return 1; }
    [[ -s "$dir/plugin-folder" ]] || { bb_fail "the mint scenario named no plugin folder"; return 1; }
    printf '%s' "$dir/session.json"
}

# The minted plugin's folder becomes a custom plugin folder in the leg's
# private profile, which the sandbox child loads LV2 bundles from; JUCE's LV2
# world reads no LV2_PATH.
bb_oop_plugin_folder() {
    local entry config="" folder
    for entry in "${SANDBOX_ENV[@]}"; do
        [[ "$entry" == DUSKSTUDIO_CONFIG_DIR=* ]] && config="${entry#*=}"
    done
    [[ -n "$config" ]] || { bb_fail "the leg has no private config folder"; return 1; }
    folder="$(cat "$(dirname "$1")/plugin-folder")" || return 1
    folder="${folder//\\/\\\\}"
    folder="${folder//\"/\\\"}"
    mkdir -p "$config" && printf '["%s"]\n' "$folder" >"$config/plugin-search-paths.json"
}

bb_oop_child_kill_body() {
    local session child
    session="$(bb_mint_oop_session oop-kill)" || return 1
    bb_oop_plugin_folder "$session" || return 1

    bb_spawn A DUSKSTUDIO_USE_OOP_PLUGINS=1 "DUSKSTUDIO_LOAD_SESSION=$session" \
        "DUSKSTUDIO_QUIT_AFTER_MS=25000" -- || return 1
    bb_wait_marker A "[Dusk Studio/Load] session.json" 120 || return 1

    # A silent fall back to in-process hosting would leave every assertion below
    # passing against a plugin that was never sandboxed.
    bb_assert_absent A "OOP requested but host binary not found" || return 1
    bb_assert_absent A "OOP connect failed (" || return 1

    local deadline=$((SECONDS + $(bb_budget 30)))
    while :; do
        child="$(bb_child_pid A dusk-studio-plugin-host || true)"
        if [[ -n "$child" ]]; then break; fi
        ((SECONDS < deadline)) || { bb_fail "no sandboxed child process appeared"; return 1; }
        sleep 0.2
    done

    kill -9 "$child" 2>/dev/null || true
    bb_wait_marker A "OOP child process exited; slot auto-bypassed" 5 || return 1

    sleep 2
    bb_alive A || { bb_fail "the killed child took the app with it"; return 1; }
    bb_wait_exit A 90 || return 1
    return 0
}

leg_bb_oop_quit_during_load() {
    bb_begin bb-oop-quit-during-load 300 || return 1
    local rc=0
    bb_oop_quit_during_load_body || rc=$?
    bb_end "$rc"
}

bb_oop_quit_during_load_body() {
    local session
    session="$(bb_mint_oop_session oop-quit)" || return 1
    bb_oop_plugin_folder "$session" || return 1

    # The timer is short enough that the quit lands while the sandboxed child is
    # still coming up, which is the case that used to hang until the IPC timeout.
    bb_spawn A DUSKSTUDIO_USE_OOP_PLUGINS=1 \
        "DUSKSTUDIO_LOAD_SESSION=$session" "DUSKSTUDIO_QUIT_AFTER_MS=1500" -- || return 1
    bb_wait_exit A 90 || return 1
    bb_assert_order A "${BB_SHUTDOWN_ORDER[@]}" || return 1
    return 0
}

leg_bb_pipewire_clock() {
    bb_begin bb-pipewire-clock 120 || return 1
    local rc=0
    bb_pipewire_clock_body || rc=$?
    bb_end "$rc" || rc=$?
    bb_pipewire_clock_release
    return "$rc"
}

# The private graph's own clock, put back however the case ended: the legs
# after this one play through the same graph.
bb_pipewire_clock_release() {
    local key
    for key in clock.force-quantum clock.force-rate; do
        env -u XDG_RUNTIME_DIR -u PIPEWIRE_REMOTE "PIPEWIRE_RUNTIME_DIR=$NULL_AUDIO_DIR" \
            timeout 10 pw-metadata -n settings 0 "$key" 0 >/dev/null 2>&1 || true
    done
}

# The graph moves to a longer cycle and then to another rate under the playing
# engine. Only ever on the private graph null_audio_start brought up, which the
# case checks by its marker before it forces anything.
bb_pipewire_clock_body() {
    bb_run_cases tag:pipewire-clock \
        device.pipewire_longer_cycle_keeps_playing device.pipewire_longer_cycle_keeps_recording \
        device.pipewire_rate_change_follows \
        device.pipewire_open_adopts_graph_rate device.pipewire_longer_cycle_keeps_mastering \
        device.pipewire_deferred_rate_change_follows device.pipewire_restart_reports_adopted_rate \
        -- "DUSKSTUDIO_PIPEWIRE_CLOCK_FIXTURE=$NULL_AUDIO_DIR"
}

# bb_run_cases <selection> <case...> [-- VAR=value...]: one app run that has to
# pass every named case and then end well.
bb_run_cases() {
    local selection="$1" case rc=0
    local -a cases=()
    shift
    while [[ $# -gt 0 && "$1" != "--" ]]; do cases+=("$1"); shift; done
    [[ $# -eq 0 ]] || shift
    bb_spawn A "PIPEWIRE_REMOTE=" "DUSKSTUDIO_RUN_SCENARIOS=$selection" \
        "DUSKSTUDIO_FIXTURE_DIR=${SCENARIO_FIXTURE_ROOTS}" "$@" -- || return 1
    bb_wait_exit A 90 || rc=$?
    grep -E -- '^\[(PASS|FAIL|SKIP)\] ' "$BB_SDIR/A.out" | sed 's/^/    /'
    for case in "${cases[@]}"; do
        grep -qF -- "[PASS] ${case} " "$BB_SDIR/A.out" \
            || { bb_fail "${case} did not pass (app status $rc)"; return 1; }
    done
    ((rc == 0)) || { bb_fail "the cases passed, then the app ended with status $rc"; return 1; }
}

# The case ends its PipeWire server, so it gets one of its own: the other legs
# still play through the shared one. The subshell keeps both apart.
leg_bb_pipewire_loss() (
    NULL_AUDIO_DIR=""
    NULL_AUDIO_PID=""
    trap 'bb_end 0 >/dev/null 2>&1; null_audio_stop' EXIT
    null_audio_start || exit 1
    bb_begin bb-pipewire-loss 120 || exit 1
    rc=0
    bb_pipewire_loss_body || rc=$?
    bb_end "$rc"
)

bb_pipewire_loss_body() {
    local handshake="$NULL_AUDIO_DIR/loss" server="$NULL_AUDIO_PID" watcher rc=0
    mkdir "$handshake" && : >"$handshake/owned-null-graph" || return 1
    (
        for ((attempt = 0; attempt < 900; ++attempt)); do
            [[ ! -s "$handshake/recording" ]] || { kill "$server"; exit; }
            sleep 0.1
        done
    ) &
    watcher=$!
    bb_run_cases device.pipewire_server_loss_commits device.pipewire_server_loss_commits \
        -- "DUSKSTUDIO_PIPEWIRE_LOSS_HANDSHAKE=$handshake" || rc=$?
    kill "$watcher" 2>/dev/null || true
    wait "$watcher" 2>/dev/null || true
    return "$rc"
}

# A file the disk refuses at the last moment: fsync fails for the files a case
# names, through a library preloaded into the app.
leg_bb_file_sync_faults() {
    bb_begin bb-file-sync-faults 180 || return 1
    local rc=0 temp
    temp="$(mktemp -d /tmp/dusk-fault.XXXXXX)" || rc=1
    ((rc)) || bb_file_sync_faults_body "$temp" || rc=$?
    bb_end "$rc" || rc=$?
    [[ -z "$temp" ]] || rm -rf "$temp"
    return "$rc"
}

bb_file_sync_faults_body() {
    local library="$BB_SDIR/file_sync_fault.so"
    gcc -O1 -Wall -Werror -shared -fPIC -o "$library" "${SCENARIOS_DIR}/file_sync_fault.c" -ldl \
        || { bb_fail "the fault library did not build"; return 1; }
    bb_run_cases region.renders_refuse_a_file_that_fails_to_sync region.renders_refuse_a_file_that_fails_to_sync \
        -- "LD_PRELOAD=$library" "TMPDIR=$1" || return 1
    bb_run_cases gui:gui.dp_stereo_finalization_failure gui.dp_stereo_finalization_failure \
        -- "LD_PRELOAD=$library" "TMPDIR=$1"
}

# ---------------------------------------------------------------- fixtures

# Some cases treat a fixture as optional and pass with that part left out, so a
# fixture that does not resolve cannot be left to show up as a case SKIP. The
# table the app resolves against is read from its source rather than copied.
scenarios_fixture_leg() {
    local table="${REPO_ROOT}/src/engine/scenario/ScenarioFixtures.cpp"
    local -A resolved=()
    local logical relative root roots missing="" count=0
    IFS=: read -r -a roots <<<"$SCENARIO_FIXTURE_ROOTS"
    while read -r logical relative; do
        [[ -n "$logical" ]] || continue
        resolved[$logical]="${resolved[$logical]:-}"
        [[ -z "${resolved[$logical]}" ]] || continue
        for root in "${roots[@]}"; do
            if [[ -e "${root}/${relative}" ]]; then
                resolved[$logical]="${root}/${relative}"
                break
            fi
        done
    done < <(sed -E -n 's/^[[:space:]]*\{[[:space:]]*"([^"]+)",[[:space:]]*"([^"]+)"[[:space:]]*\},.*/\1 \2/p' \
        "$table" 2>/dev/null)

    printf '\n--- scenario-fixtures ---\n'
    if ((${#resolved[@]} == 0)); then
        regress_record "scenario-fixtures" FAIL 0 "no fixture table read from ${table}"
        return 0
    fi
    for logical in $(printf '%s\n' "${!resolved[@]}" | sort); do
        count=$((count + 1))
        if [[ -n "${resolved[$logical]}" ]]; then
            regress_note "${logical}: ${resolved[$logical]}"
        else
            regress_note "${logical}: not found under ${SCENARIO_FIXTURE_ROOTS}"
            missing="${missing}${missing:+, }${logical}"
        fi
    done
    if [[ -n "$missing" ]]; then
        regress_skip "scenario-fixtures" "unresolved, cases using them prove nothing: ${missing}"
    else
        regress_record "scenario-fixtures" PASS 0 "all ${count} resolve"
    fi
}

# ---------------------------------------------------------------- the suite

scenarios_headless_leg() {
    local name="$1" spec="$2" budget="$3"
    printf '\n--- %s ---\n' "$name"
    local start=$SECONDS log rc=0
    log="$(mktemp "${TMPDIR:-/tmp}/duskstudio-${name}.XXXXXX")"
    sandboxed_app_run "$budget" "$spec" >"$log" 2>&1 || rc=$?
    cat "$log"
    regress_scenario_leg "$name" "$((SECONDS - start))" "$log" "$rc"
    rm -f "$log"
    return 0
}

# The GUI suite runs in several app instances at once, each in its own sandbox
# on its own display. A case resets the window to launch state before it ends
# and owns no state outside its sandbox, so the suite splits cleanly.
# gui_parts.py deals the cases out, by the times this machine's last run took
# and then by the ones in the tree, and starts every instance through GUI_LAUNCH.
GUI_TIMES_FILE="${XDG_CACHE_HOME:-$HOME/.cache}/dusk-regress/gui-case-ms.tsv"
GUI_LAUNCH=(bash "${SCENARIOS_DIR}/scenarios.sh" --gui-instance)

scenarios_gui_shard_count() {
    if [[ -n "${DUSK_REGRESS_GUI_SHARDS:-}" ]]; then
        printf '%s' "$DUSK_REGRESS_GUI_SHARDS"
        return 0
    fi
    local cores shards
    cores="$(nproc 2>/dev/null || echo 2)"
    shards=$((cores / 2))
    ((shards < 1)) && shards=1
    ((shards > 2)) && shards=2
    printf '%s' "$shards"
}

# scenarios_gui_instance <spec file> <log file> <seconds>: one app run of the
# suite, in a graph, a sandbox and a display of its own.
scenarios_gui_instance() {
    local rc=0
    trap null_audio_stop EXIT
    null_audio_start >"$2" 2>&1 || true
    sandboxed_app_run "$3" "$(cat "$1")" >>"$2" 2>&1 || rc=$?
    return "$rc"
}

# scenarios_gui_run <part> <instances> <budget per instance> <out dir> [option...]
# Runs one part of the suite, or with "engine" for the part the scenarios that
# need no window. Returns 3 when the binary has no window case.
scenarios_gui_run() {
    local part="$1" instances="$2" budget="$3" out="$4"
    shift 4
    local selection=(--part "$part" --skips linux)
    [[ "$part" != engine ]] || selection=(--suite engine --skips linux-engine)
    scenarios_list >"$out/list"
    grep -q '^gui\.' "$out/list" || return 3
    DUSK_REGRESS_FIXTURE_ROOTS="$SCENARIO_FIXTURE_ROOTS" DUSK_REGRESS_APP="$APP_BIN" \
        python3 "${SCENARIOS_DIR}/gui_parts.py" run --list "$out/list" "${selection[@]}" \
        --times "$GUI_TIMES_FILE" --times "${REPO_ROOT}/tools/gui-case-times.tsv" \
        --instances "$instances" --budget "$budget" --out "$out" "$@" -- "${GUI_LAUNCH[@]}"
}

# scenarios_gui_sharded_leg <name> <budget per instance>
scenarios_gui_sharded_leg() {
    local name="$1" budget="$2" start=$SECONDS dir rc=0 restarted
    printf '\n--- %s ---\n' "$name"
    dir="$(mktemp -d "${TMPDIR:-/tmp}/duskstudio-${name}.XXXXXX")" || return 1
    scenarios_gui_run 1/1 "$(scenarios_gui_shard_count)" "$budget" "$dir" --record "$GUI_TIMES_FILE" || rc=$?
    if [[ ! -s "$dir/all.log" ]]; then
        if ((rc == 3)); then
            regress_skip "$name" "gui scenarios not in this binary"
        else
            regress_record "$name" FAIL "$((SECONDS - start))" "gui_parts.py ended with status ${rc} and left no log"
        fi
        rm -rf "$dir"
        return 0
    fi
    cat "$dir/all.log"
    regress_scenario_leg "$name" "$((SECONDS - start))" "$dir/all.log" "$rc"
    restarted="$(python3 -c 'import json, sys; print(", ".join(json.load(open(sys.argv[1]))["restarted"]))' "$dir/result.json")"
    [[ -z "$restarted" ]] || regress_record "${name}:restart" WARN 0 "${restarted} ran no case and was started again"
    rm -rf "$dir"
    return 0
}

# regress_scenarios_run <app_bin> [--gui]
regress_scenarios_run() {
    APP_BIN="$1"
    shift
    local want_gui=0
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --gui) want_gui=1; shift ;;
            *) regress_die "regress_scenarios_run: unknown option '$1'" ;;
        esac
    done

    trap 'bb_end 0 >/dev/null 2>&1 || true; xvfb_session_stop || true; regress_run_exit_hooks' EXIT
    regress_at_exit null_audio_stop
    null_audio_start || true
    if [[ "$(uname -s)" == Linux ]]; then
        regress_leg "bb-no-display" leg_bb_no_display
    else
        regress_skip "bb-no-display" "Linux X11 startup diagnostic"
    fi
    if [[ "$(uname -s)" == Linux ]]; then
        regress_leg "bb-gnome-file-drop" leg_bb_gnome_file_drop
    else
        regress_skip "bb-gnome-file-drop" "GNOME on Linux"
    fi
    if [[ "$(uname -s)" == Linux ]]; then
        regress_leg "bb-x11-drop-input" leg_bb_x11_drop_input
    else
        regress_skip "bb-x11-drop-input" "X11 on Linux"
    fi
    if [[ "$(uname -s)" == Linux ]]; then
        scenarios_window_activation_leg
    else
        local row
        for row in "${SCENARIO_WA_ROWS[@]}"; do regress_skip "$row" "GNOME on Linux"; done
    fi

    scenarios_fixture_leg

    # Both probes below spin up their own short-lived display, so they have to
    # run before the shared session the bb-* legs share.
    scenarios_list >/dev/null

    if scenarios_binary_has DUSKSTUDIO_RUN_SCENARIOS; then
        scenarios_headless_leg "scenarios-headless" all 240
    else
        regress_skip "scenarios-headless" "needs DUSKSTUDIO_RUN_SCENARIOS"
    fi

    if ! xvfb_session_start; then
        local leg
        for leg in "${SCENARIO_BB_LEG_NAMES[@]}"; do
            [[ "$leg" == bb-no-display || "$leg" == bb-gnome-file-drop || "$leg" == bb-x11-drop-input ]] && continue
            regress_skip "$leg" "no Xvfb display"
        done
        if ((want_gui)); then
            regress_skip "scenarios-gui" "no Xvfb display"
        fi
        null_audio_stop
        trap regress_run_exit_hooks EXIT
        return 0
    fi

    regress_leg "bb-handoff" leg_bb_handoff
    regress_leg "bb-crash-relaunch" leg_bb_crash_relaunch
    regress_leg "bb-no-runtime-dir" leg_bb_no_runtime_dir

    if scenarios_has_startup_markers && scenarios_has_quit_timer; then
        regress_leg "bb-damaged-recent" leg_bb_damaged_recent
    else
        regress_skip "bb-damaged-recent" "needs the [Dusk Studio/startup] markers"
    fi

    if command -v xdotool >/dev/null 2>&1; then
        regress_leg "bb-keyboard-quit" leg_bb_keyboard_quit
        regress_leg "bb-native-stage-shortcuts" leg_bb_native_stage_shortcuts
    else
        regress_skip "bb-keyboard-quit" "needs xdotool"
        regress_skip "bb-native-stage-shortcuts" "needs xdotool"
    fi

    if command -v xdotool >/dev/null 2>&1 && python3 -c "import ctypes; ctypes.CDLL(\"libX11.so.6\")" 2>/dev/null; then
        regress_leg "bb-window-close" leg_bb_window_close
    else
        regress_skip "bb-window-close" "needs xdotool and libX11 for python3"
    fi

    if scenarios_has_quit_timer; then
        regress_leg "bb-clean-quit" leg_bb_clean_quit
        regress_leg "bb-quit-twice" leg_bb_quit_twice
    else
        regress_skip "bb-clean-quit" "needs DUSKSTUDIO_QUIT_AFTER_MS"
        regress_skip "bb-quit-twice" "needs DUSKSTUDIO_QUIT_AFTER_MS"
    fi

    if scenarios_has_case "gui.window_keys"; then
        regress_leg "bb-interrupted-gui-suite" leg_bb_interrupted_gui_suite
    else
        regress_skip "bb-interrupted-gui-suite" "needs the gui.window_keys scenario"
    fi

    if command -v xdotool >/dev/null 2>&1 && scenarios_has_case "gui.interrupted_quit_save"; then
        regress_leg "bb-interrupted-gui-save" leg_bb_interrupted_gui_save
    else
        regress_skip "bb-interrupted-gui-save" "needs xdotool and the gui.interrupted_quit_save scenario"
    fi

    if [[ "$(uname -s)" == Linux ]] && scenarios_binary_has "dusk-studio-audio-editor" \
        && scenarios_has_case "gui.timeline_track_move"; then
        regress_leg "bb-display-loss" bash "${REPO_ROOT}/tests/blackbox_display_loss.sh" "$APP_BIN"
    else
        regress_skip "bb-display-loss" "needs Linux X11, the native audio editor and the gui.timeline_track_move scenario"
    fi

    if scenarios_has_case "gui.quit_during_mixdown"; then
        regress_leg "bb-quit-during-mixdown" leg_bb_quit_during_mixdown
    else
        regress_skip "bb-quit-during-mixdown" "needs the gui.quit_during_mixdown scenario"
    fi

    if scenarios_has_case "gui.quit_save_stamps_rate"; then
        regress_leg "bb-quit-save-rate" leg_bb_quit_save_rate
    else
        regress_skip "bb-quit-save-rate" "needs the gui.quit_save_stamps_rate scenario"
    fi

    if scenarios_has_quit_timer && scenarios_binary_has "startup plugin scan: toggle"; then
        regress_leg "bb-startup-scan" leg_bb_startup_scan
    else
        regress_skip "bb-startup-scan" "needs the startup plugin-scan markers"
    fi

    if [[ "$(uname -s)" == Linux ]] && command -v xdotool >/dev/null 2>&1 \
        && scenarios_binary_has "dusk-studio-audio-settings" \
        && scenarios_has_case "gui.settings_plugin_scan_quit"; then
        regress_leg "bb-explicit-scan-shutdown" bash "${REPO_ROOT}/tests/blackbox_explicit_scan_shutdown.sh" "$APP_BIN"
    else
        regress_skip "bb-explicit-scan-shutdown" "needs Linux X11, native settings, xdotool and the gui.settings_plugin_scan_quit scenario"
    fi

    if scenarios_has_quit_timer && scenarios_has_case "session.mint_oop_fixture"; then
        regress_leg "bb-oop-child-kill" leg_bb_oop_child_kill
        regress_leg "bb-oop-quit-during-load" leg_bb_oop_quit_during_load
    else
        regress_skip "bb-oop-child-kill" "needs the session.mint_oop_fixture scenario"
        regress_skip "bb-oop-quit-during-load" "needs the session.mint_oop_fixture scenario"
    fi

    if [[ -n "$NULL_AUDIO_DIR" ]] && command -v pw-metadata >/dev/null 2>&1 \
        && scenarios_has_case "device.pipewire_rate_change_follows"; then
        regress_leg "bb-pipewire-clock" leg_bb_pipewire_clock
    else
        regress_skip "bb-pipewire-clock" "needs the private PipeWire graph, pw-metadata and the device.pipewire_* clock scenarios"
    fi

    if [[ -n "$NULL_AUDIO_DIR" ]] && scenarios_has_case "device.pipewire_server_loss_commits"; then
        regress_leg "bb-pipewire-loss" leg_bb_pipewire_loss
    else
        regress_skip "bb-pipewire-loss" "needs the private PipeWire graph and the device.pipewire_server_loss_commits scenario"
    fi

    if [[ "$(uname -s)" == Linux ]] && command -v gcc >/dev/null 2>&1 \
        && scenarios_has_case "gui.dp_stereo_finalization_failure"; then
        regress_leg "bb-file-sync-faults" leg_bb_file_sync_faults
    else
        regress_skip "bb-file-sync-faults" "needs Linux, gcc and the gui.dp_stereo_finalization_failure scenario"
    fi

    xvfb_session_stop
    trap regress_run_exit_hooks EXIT

    if ((want_gui)); then
        local gui_budget=900 gui_shards
        gui_shards="$(scenarios_gui_shard_count)"
        # The full suite takes longer than a 15-minute shard under llvmpipe.
        if ((gui_shards > 0 && gui_shards < 4)); then gui_budget=$((3600 / gui_shards)); fi
        scenarios_gui_sharded_leg "scenarios-gui" "$gui_budget"
    fi
    null_audio_stop
    return 0
}

# --------------------------------------------------------------- direct run

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
    set -euo pipefail

    # shellcheck source=scripts/regress/common.sh
    source "${SCENARIOS_DIR}/common.sh"
    # shellcheck source=scripts/regress/xvfb.sh
    source "${SCENARIOS_DIR}/xvfb.sh"

    regress_require timeout pgrep

    # gui_parts.py starts every app instance of the window suite this way.
    if [[ "${1:-}" == --gui-instance ]]; then
        APP_BIN="${DUSK_REGRESS_APP:?--gui-instance needs DUSK_REGRESS_APP}"
        shift
        scenarios_gui_instance "$@"
        exit
    fi

    scenarios_app_bin=""
    scenarios_gui=()
    scenarios_gui_part=""
    scenarios_gui_out=""
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --gui | --gui-scenarios) scenarios_gui=(--gui); shift ;;
            --app | --gui-part | --out)
                [[ $# -ge 2 ]] || regress_die "$1 needs a value"
                case "$1" in
                    --app) scenarios_app_bin="$2" ;;
                    --gui-part) scenarios_gui_part="$2" ;;
                    --out) scenarios_gui_out="$2" ;;
                esac
                shift 2
                ;;
            *) regress_die "unknown option '$1'" ;;
        esac
    done

    if [[ -z "$scenarios_app_bin" ]]; then
        [[ -f "${REPO_ROOT}/build/CMakeCache.txt" ]] \
            || regress_die "build/ is not configured; pass --app <binary>"
        scenarios_build_type="$(sed -n 's/^CMAKE_BUILD_TYPE:[^=]*=//p' \
            "${REPO_ROOT}/build/CMakeCache.txt" | head -1)"
        scenarios_app_bin="${REPO_ROOT}/build/DuskStudio_artefacts/${scenarios_build_type:-Release}/DuskStudio"
    fi
    [[ -x "$scenarios_app_bin" ]] || regress_die "app binary missing: ${scenarios_app_bin}"

    echo "Dusk Studio regression - scenarios"
    echo "repo   $REPO_ROOT"
    echo "app    $scenarios_app_bin"

    if [[ -n "$scenarios_gui_part" ]]; then
        [[ -n "$scenarios_gui_out" ]] || regress_die "--gui-part needs --out <folder>"
        mkdir -p "$scenarios_gui_out"
        APP_BIN="$(readlink -f "$scenarios_app_bin")"
        scenarios_rc=0
        scenarios_instances=1
        [[ "$scenarios_gui_part" == engine ]] || scenarios_instances="$(scenarios_gui_shard_count)"
        scenarios_gui_run "$scenarios_gui_part" "$scenarios_instances" "${DUSK_REGRESS_GUI_BUDGET:-900}" \
            "$scenarios_gui_out" --rerun-failed || scenarios_rc=$?
        [[ -f "$scenarios_gui_out/all.log" ]] && cat "$scenarios_gui_out/all.log"
        exit "$scenarios_rc"
    fi

    regress_scenarios_run "$scenarios_app_bin" ${scenarios_gui[@]+"${scenarios_gui[@]}"}
    regress_summary "regress scenarios"
fi
