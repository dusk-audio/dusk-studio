#!/usr/bin/env bash
# The Linux legs that need a compositor, a pointer and a keyboard of their own,
# each in a private headless session. linux.sh sources this file for them. Run
# directly it is what linux-build.yml's desktop jobs run, on a machine that has
# only the built app:
#
#   scripts/regress/native-legs.sh --app <DuskStudio> --wayland-probe <probe>
#       <leg>...
#
# where a leg is one of the native-* names below, a11y-probe, one of the other
# legs listed at the end, or "scenarios" for all of scenarios.sh. There a leg that
# would skip fails: what GitHub leaves out has to be known, not found out later.

# A run beside a build tree names it here and builds the probe itself.
NATIVE_BUILD_DIR=build
NATIVE_WAYLAND_PROBE=build/native-tests/dusk-native-wayland-probe

# gnome-session.sh runs its drivers with python3 from this PATH.
NATIVE_SESSION_PATH=/usr/local/bin:/usr/bin:/bin

# The native legs SKIP with a reason where the frameworks, the private GNOME
# session's tools or (python module given) the Python bindings of the python3
# that <python PATH> finds are missing.
# Usage: native_leg_preflight <python PATH> <python module check or ""> <tool>...
native_leg_preflight() {
    local targets=dusk-native-wayland-probe tool python_path="$1" python_check="$2"
    local -a needs=()
    shift 2
    if [[ -n "$NATIVE_BUILD_DIR" ]]; then
        targets="$(cmake --build "$NATIVE_BUILD_DIR" --target help)" || return $?
    fi
    if [[ "$targets" != *dusk-native-wayland-probe* ]]; then
        REGRESS_SKIP_REASON="frameworks lack shared Wayland embedding APIs"
        return 77
    fi
    for tool in "$@"; do
        command -v "$tool" >/dev/null 2>&1 || needs+=("$tool")
    done
    if [[ -n "$python_check" ]] \
        && ! env -i PATH="$python_path" python3 -I -c "$python_check" 2>/dev/null; then
        needs+=("python3 with GObject introspection (Gio, GTK 4)")
    fi
    if ((${#needs[@]})); then
        REGRESS_SKIP_REASON="needs ${needs[*]}"
        return 77
    fi
}

# gnome-session.sh exits 77 when it has no PipeWire socket to play through.
native_session_run() {
    local rc=0
    bash "$@" || rc=$?
    if ((rc == REGRESS_SKIP_RC)); then
        REGRESS_SKIP_REASON="no PipeWire socket; the app would open the sound card through ALSA"
    fi
    return "$rc"
}

# Without a build tree the app is one that a build with every option on made.
native_build_has() {
    [[ -z "$NATIVE_BUILD_DIR" ]] || grep -qx "$1:BOOL=ON" "$NATIVE_BUILD_DIR/CMakeCache.txt"
}

NATIVE_GIO_CHECK='import gi; from gi.repository import Gio, GLib'
NATIVE_GTK_CHECK='import gi; gi.require_version("Gtk", "4.0"); from gi.repository import Gio, GLib, Gtk'

# The embedding driver starts its private session with its own interpreter.
leg_native_wayland_embedding() {
    native_leg_preflight "$PATH" "$NATIVE_GIO_CHECK" mutter dbus-run-session Xwayland wl-copy wl-paste \
        || return $?
    if [[ -n "$NATIVE_BUILD_DIR" ]] && ((!SCENARIOS_ONLY)); then
        run_build cmake --build "$NATIVE_BUILD_DIR" --target dusk-native-wayland-probe -j"${JOBS}" || return $?
    fi
    python3 scripts/regress/native-wayland-embedding.py "$NATIVE_WAYLAND_PROBE" || return $?
    python3 scripts/regress/native-wayland-embedding.py "$NATIVE_WAYLAND_PROBE" --with-x11
}

leg_native_window_activation() {
    native_leg_preflight "$NATIVE_SESSION_PATH" "$NATIVE_GTK_CHECK" mutter dbus-run-session || return $?
    native_session_run scripts/regress/native-window-activation.sh "$APP_BIN"
}

leg_native_gui_scenarios() {
    native_leg_preflight "$NATIVE_SESSION_PATH" "$NATIVE_GIO_CHECK" mutter dbus-run-session Xwayland || return $?
    if ! native_build_has DUSKSTUDIO_NATIVE_CLAP; then
        REGRESS_SKIP_REASON="needs native CLAP"
        return 77
    fi
    native_session_run scripts/regress/native-gui-scenarios.sh "$APP_BIN" || return $?
    native_session_run scripts/regress/native-gui-scenarios.sh "$APP_BIN" --without-x11
}

# Every MASTERING list picked from with the compositor's own pointer, under native
# Wayland and under X11 through Xwayland: the scenario harness's own clicks go
# straight into a panel's widget and never meet the window system.
leg_native_mastering_lists() {
    native_leg_preflight "$NATIVE_SESSION_PATH" "$NATIVE_GTK_CHECK" mutter dbus-run-session Xwayland || return $?
    native_session_run scripts/regress/native-mastering-lists.sh "$APP_BIN"
}

# A context menu opened, walked and closed with the compositor's own pointer and
# keyboard, under native Wayland and under X11 through Xwayland, where the keys reach
# whichever of the menu and the window behind it holds the keyboard.
leg_native_context_menu() {
    native_leg_preflight "$NATIVE_SESSION_PATH" "$NATIVE_GTK_CHECK" mutter dbus-run-session Xwayland || return $?
    native_session_run scripts/regress/native-context-menu.sh "$APP_BIN"
}

# A confirm, a decision and a text input answered with the compositor's own pointer
# and keyboard, under native Wayland and under X11 through Xwayland, with Ctrl+V
# pasting from the session's clipboard.
leg_native_alerts() {
    native_leg_preflight "$NATIVE_SESSION_PATH" "$NATIVE_GTK_CHECK" mutter dbus-run-session Xwayland wl-copy || return $?
    native_session_run scripts/regress/native-alerts.sh "$APP_BIN"
}

# A module editor opened by a click on the native console and dismissed by a press on
# the console beside it, with the compositor's own pointer, under native Wayland and
# under X11 through Xwayland: the console stays up and dimmed under the editor. Then an
# AUX send and a bus fader are dragged, a bus is coloured and its EQ panel turned, a
# strip is renamed by a double-click on its name, typing and Return, a track's and a
# bus's name are opened, cancelled and committed from the keyboard, and in a narrow
# window the console's scroll bar and the wheel move it.
leg_native_console_editors() {
    native_leg_preflight "$NATIVE_SESSION_PATH" "$NATIVE_GTK_CHECK" mutter dbus-run-session Xwayland || return $?
    native_session_run scripts/regress/native-console-editors.sh "$APP_BIN"
}

# The same console real-input cases on a bare X server with no Wayland compositor,
# every press, drag, wheel turn and key made through XTest: the X11-only machine.
leg_native_console_input() {
    local -a needs=()
    local tool
    for tool in Xvfb gcc; do
        command -v "$tool" >/dev/null 2>&1 || needs+=("$tool")
    done
    printf '#include <X11/extensions/XTest.h>\n' | gcc -E -x c - >/dev/null 2>&1 \
        || needs+=("the libXtst headers")
    if ((${#needs[@]})); then
        REGRESS_SKIP_REASON="needs ${needs[*]}"
        return 77
    fi
    native_session_run scripts/regress/native-console-input.sh "$APP_BIN"
}

# The strip dialogs opened, picked from and closed with the compositor's own
# pointer and keyboard, under native Wayland and under X11 through Xwayland.
leg_native_dialogs() {
    native_leg_preflight "$NATIVE_SESSION_PATH" "$NATIVE_GTK_CHECK" mutter dbus-run-session Xwayland || return $?
    native_session_run scripts/regress/native-dialogs.sh "$APP_BIN"
}

# The accessibility fixture read and driven through AT-SPI, the way a screen
# reader reaches the app, under native Wayland and under X11 through Xwayland.
leg_a11y_probe() {
    native_leg_preflight "$NATIVE_SESSION_PATH" 'import gi; gi.require_version("Atspi", "2.0"); from gi.repository import Atspi, GLib' \
        mutter dbus-run-session Xwayland gdbus || return $?
    if ! native_build_has DUSKSTUDIO_WITH_ACCESSKIT; then
        REGRESS_SKIP_REASON="the app was built without AccessKit"
        return 77
    fi
    native_session_run scripts/regress/a11y-probe.sh "$APP_BIN"
}

[[ "${BASH_SOURCE[0]}" == "$0" ]] || return 0

set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/regress/common.sh
source "${REPO_ROOT}/scripts/regress/common.sh"
# shellcheck source=scripts/regress/xvfb.sh
source "${REPO_ROOT}/scripts/regress/xvfb.sh"
# shellcheck source=scripts/regress/scenarios.sh
source "${REPO_ROOT}/scripts/regress/scenarios.sh"
# shellcheck source=scripts/regress/capture.sh
source "${REPO_ROOT}/scripts/regress/capture.sh"
REGRESS_PLATFORM=linux
NATIVE_BUILD_DIR=""
NATIVE_WAYLAND_PROBE=""
APP_BIN=""
legs=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --app | --wayland-probe)
            [[ -x "${2:-}" ]] || regress_die "$1 needs an executable, not '${2:-}'"
            if [[ "$1" == --app ]]; then APP_BIN="$(readlink -f "$2")"; else NATIVE_WAYLAND_PROBE="$(readlink -f "$2")"; fi
            shift 2
            ;;
        -*) regress_die "unknown option '$1'" ;;
        *) legs+=("$1"); shift ;;
    esac
done
[[ -n "$APP_BIN" ]] || regress_die "--app is missing"
((${#legs[@]})) || regress_die "no leg to run"
cd "$REPO_ROOT"
trap regress_run_exit_hooks EXIT

for leg in "${legs[@]}"; do
    case "$leg" in
        native-wayland-embedding)
            [[ -n "$NATIVE_WAYLAND_PROBE" ]] || regress_die "$leg needs --wayland-probe"
            regress_leg "$leg" leg_native_wayland_embedding
            ;;
        native-window-activation) regress_leg "$leg" leg_native_window_activation ;;
        native-gui-scenarios) regress_leg "$leg" leg_native_gui_scenarios ;;
        native-mastering-lists) regress_leg "$leg" leg_native_mastering_lists ;;
        native-context-menu) regress_leg "$leg" leg_native_context_menu ;;
        native-alerts) regress_leg "$leg" leg_native_alerts ;;
        native-console-editors) regress_leg "$leg" leg_native_console_editors ;;
        native-console-input) regress_leg "$leg" leg_native_console_input ;;
        native-dialogs) regress_leg "$leg" leg_native_dialogs ;;
        a11y-probe) regress_leg "$leg" leg_a11y_probe ;;
        gui-plugin-picker) regress_leg "$leg" bash tests/gui_plugin_picker.sh "$APP_BIN" ;;
        gui-settings-defaults) regress_leg "$leg" bash tests/gui_settings_defaults.sh "$APP_BIN" ;;
        capture-screenshots) regress_capture_leg "$APP_BIN" ;;
        scenarios) regress_scenarios_run "$APP_BIN" ;;
        *) regress_die "unknown leg '$leg'" ;;
    esac
done
for i in "${!REGRESS_LEG_NAME[@]}"; do
    if [[ "${REGRESS_LEG_STATUS[$i]}" == SKIP ]]; then
        REGRESS_LEG_STATUS[i]=FAIL
        REGRESS_LEG_NOTE[i]="did not run here: ${REGRESS_LEG_NOTE[$i]}"
    fi
done
regress_summary "regress native legs"
