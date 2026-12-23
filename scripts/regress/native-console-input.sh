#!/usr/bin/env bash
# The native console's real-input cases on a bare X server, the machine with X11 and
# no Wayland compositor: a private Xvfb, no WAYLAND_DISPLAY, and every press, drag,
# wheel turn and key made through XTest by x11_real_input.c, which
# native_real_input.py drives. Runs from an empty environment with a private HOME,
# XDG directories and runtime dir.
#
#   native-console-input.sh <DuskStudio binary> [case...]
#
# Without cases it runs every console real-input case. DUSK_REGRESS_PIPEWIRE_DIR
# names the PipeWire runtime dir the app should play through. Without it the
# script brings up the private null graph itself, and falls back to the machine's
# graph if that fails, as the other legs do. A failed run keeps its scratch
# directory; DUSK_REGRESS_SCENARIO_KEEP=1 keeps a passing one too.

set -uo pipefail

APP="${1:?usage: native-console-input.sh <DuskStudio binary> [case...]}"
shift
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP="$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")"
# shellcheck source=scripts/regress/common.sh
source "$HERE/common.sh"

CASES=("$@")
if ((${#CASES[@]} == 0)); then
    CASES=(gui.native_console_editor_real_input gui.native_console_sends_real_input
        gui.native_console_rename_real_input gui.native_console_bus_real_input
        gui.native_console_rename_keys_real_input gui.native_console_master_real_input
        gui.native_console_scroll_real_input gui.console_real_input_strip
        gui.console_real_input_record gui.console_real_input_menus gui.comp_editor_keys_real_input
        gui.comp_editor_sidechain_real_input)
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/duskstudio-native-console-input.XXXXXX")" || exit 1
RT=""
HOME_DIR="$WORK/home"
started_audio=0
xvfb_pid=""
keep=1

cleanup() {
    if [[ -n "$xvfb_pid" ]]; then
        kill "$xvfb_pid" 2>/dev/null
        wait "$xvfb_pid" 2>/dev/null
    fi
    if ((started_audio)); then null_audio_stop; fi
    if ((keep)) || [[ "${DUSK_REGRESS_SCENARIO_KEEP:-0}" == 1 ]]; then
        echo "kept ${WORK}"
        rm -rf ${RT:+"$RT"}
    else
        rm -rf "$WORK" ${RT:+"$RT"}
    fi
}
trap cleanup EXIT

RT="$(regress_runtime_dir)" || exit 1
mkdir -p "$HOME_DIR/.config" "$HOME_DIR/.local/share" "$HOME_DIR/.local/state" "$HOME_DIR/.cache" "$WORK/app" \
    || exit 1

if ! gcc -O1 -o "$WORK/x11_real_input" "$HERE/x11_real_input.c" -lX11 -lXtst 2>"$WORK/gcc.log"; then
    echo "cannot build the X client:"
    sed 's/^/  /' "$WORK/gcc.log"
    exit 1
fi

pipewire_dir="${DUSK_REGRESS_PIPEWIRE_DIR:-}"
if [[ -z "$pipewire_dir" ]]; then
    # shellcheck source=scripts/regress/null-audio.sh
    source "$HERE/null-audio.sh"
    if null_audio_start; then
        pipewire_dir="$NULL_AUDIO_DIR"
        started_audio=1
    else
        pipewire_dir="${PIPEWIRE_RUNTIME_DIR:-${XDG_RUNTIME_DIR:-}}"
    fi
fi
# Without a PipeWire socket the app falls back to ALSA and opens the first sound
# card directly, which is the machine's own.
if [[ ! -S "${pipewire_dir}/pipewire-0" ]]; then
    echo "no PipeWire socket to play through (looked in '${pipewire_dir}')"
    keep=0
    exit 77
fi

Xvfb -displayfd 3 -screen 0 1920x1080x24 -nolisten tcp -noreset +extension GLX +render +extension XTEST \
    3>"$WORK/display" 2>"$WORK/xvfb.log" &
xvfb_pid=$!
for ((i = 0; i < 100; ++i)); do
    [[ -s "$WORK/display" ]] && break
    kill -0 "$xvfb_pid" 2>/dev/null || break
    sleep 0.1
done
display_number="$(cat "$WORK/display" 2>/dev/null)"
if [[ ! "$display_number" =~ ^[0-9]+$ ]]; then
    echo "Xvfb did not start:"
    sed 's/^/  /' "$WORK/xvfb.log"
    exit 1
fi

env -i PATH="/usr/local/bin:/usr/bin:/bin" HOME="$HOME_DIR" USER="$(id -un)" LANG=C.UTF-8 \
    DISPLAY=":$display_number" XDG_RUNTIME_DIR="$RT" XDG_CONFIG_HOME="$HOME_DIR/.config" \
    XDG_DATA_HOME="$HOME_DIR/.local/share" XDG_CACHE_HOME="$HOME_DIR/.cache" \
    XDG_STATE_HOME="$HOME_DIR/.local/state" XDG_SESSION_TYPE=x11 LIBGL_ALWAYS_SOFTWARE=1 \
    ${pipewire_dir:+PIPEWIRE_RUNTIME_DIR="$pipewire_dir"} \
    timeout $((120 + 150 * ${#CASES[@]})) python3 -I "$HERE/native_real_input.py" xtest "$APP" "$WORK/x11_real_input" \
    "$WORK/app" "${CASES[@]}"
rc=$?
if [[ "$rc" == 0 ]]; then
    keep=0
else
    echo "app output:"
    tail -20 "$WORK/app/xtest/app.out" 2>/dev/null | sed 's/^/  /'
    tail -20 "$WORK/app/xtest/app.err" 2>/dev/null | sed 's/^/  /'
fi
exit "$rc"
