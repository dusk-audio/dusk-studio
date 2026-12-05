#!/usr/bin/env bash
# The strip dialogs, the freeze progress panel, the hardware insert panel inline in an
# aux lane and the aux lane's return strip, worked with the compositor's own pointer
# and keyboard, under native Wayland and under X11 through Xwayland, in a private
# headless GNOME session.
set -uo pipefail

APP="${1:?usage: native-dialogs.sh <DuskStudio binary>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP="$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")"
# shellcheck source=scripts/regress/gnome-session.sh
source "$HERE/gnome-session.sh"
gnome_session_setup native-dialogs
rc=0
gnome_session_run 1200 "$HERE/native_real_input.py" "$APP" "$GNOME_WORK/app" gui.dialog_real_picks gui.hardware_insert_real_picks gui.freeze_real_picks gui.aux_return_real_input || rc=$?
((rc == 0)) || GNOME_KEEP=1
exit "$rc"
