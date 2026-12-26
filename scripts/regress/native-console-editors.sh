#!/usr/bin/env bash
# A module editor opened by a click on the native console and dismissed by Escape and by
# a press on the console beside it, Space reaching the transport under one, an AUX send
# turned by a drag and switched pre-fader from its right-click menu, a strip renamed
# through a double-click on its name, a bus fader dragged, a bus coloured from its
# name's menu and the bus EQ panel opened and turned, a track's and a bus's name opened
# from the strip menu and by a screen reader's press, then cancelled with Escape and
# committed with Return, the master fader dragged, READ picked from its automation menu
# and the American deck picked under TAPE, and a console too wide for its window
# scrolled by its bar and the wheel, then the strip's EQ switches, knob gestures, fader,
# readout, switches and assigns, its RECORDING switches, pill, keys and an alert, and
# its menus' picks, and a value typed into a compressor editor whose other keys reach
# the transport, with the compositor's own pointer and keyboard, under native Wayland
# and under X11 through Xwayland, in a private headless GNOME session. Cases named after
# the binary run instead of the whole list.
set -uo pipefail

APP="${1:?usage: native-console-editors.sh <DuskStudio binary> [case...]}"
shift
CASES=("$@")
if ((${#CASES[@]} == 0)); then
    CASES=(gui.native_console_editor_real_input gui.native_console_sends_real_input
        gui.native_console_rename_real_input gui.native_console_bus_real_input
        gui.native_console_rename_keys_real_input gui.native_console_master_real_input
        gui.native_console_scroll_real_input gui.console_real_input_strip
        gui.console_real_input_record gui.console_real_input_menus gui.comp_editor_keys_real_input)
fi
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP="$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")"
# shellcheck source=scripts/regress/gnome-session.sh
source "$HERE/gnome-session.sh"
gnome_session_setup native-console-editors
rc=0
gnome_session_run $((120 + 240 * ${#CASES[@]})) "$HERE/native_real_input.py" "$APP" "$GNOME_WORK/app" \
    "${CASES[@]}" || rc=$?
((rc == 0)) || GNOME_KEEP=1
exit "$rc"
