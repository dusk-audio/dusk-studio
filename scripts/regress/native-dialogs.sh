#!/usr/bin/env bash
# The strip dialogs, the freeze progress panel, the hardware insert panel inline in an
# aux lane, the aux lane's return strip and the plug-in picker, worked with the
# compositor's own pointer and keyboard, under native Wayland and under X11 through
# Xwayland, in a private headless GNOME session. Then the input settings once more under
# X11 with every panel drawing slowly: a press on a panel that also reaches the window
# around it lands there after the list it picked from has gone, and closes the dialog.
set -uo pipefail

APP="${1:?usage: native-dialogs.sh <DuskStudio binary>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP="$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")"
# shellcheck source=scripts/regress/gnome-session.sh
source "$HERE/gnome-session.sh"
gnome_session_setup native-dialogs
rc=0
gnome_session_run 1500 "$HERE/native_real_input.py" "$APP" "$GNOME_WORK/app" gui.dialog_real_picks gui.hardware_insert_real_picks gui.freeze_real_picks gui.aux_return_real_input gui.plugin_picker_real_picks || rc=$?
if ((rc == 0)); then
    gnome_session_run 300 "$HERE/native_real_input.py" "$APP" "$GNOME_WORK/slow" x11 DUSKSTUDIO_SCENARIO_FRAME_MS=150 gui.dialog_real_picks || rc=$?
fi
((rc == 0)) || GNOME_KEEP=1
exit "$rc"
