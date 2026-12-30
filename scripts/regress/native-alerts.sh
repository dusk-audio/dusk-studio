#!/usr/bin/env bash
# A confirm, a decision and a text input answered with the compositor's own pointer
# and keyboard, Ctrl+V pasting what another program put on the clipboard, and a marker
# renamed in the prompt its right-click menu opens, and the Startup dialog's keys after
# a press beside it, under native Wayland and under X11 through Xwayland, in a private
# headless GNOME session.
set -uo pipefail

APP="${1:?usage: native-alerts.sh <DuskStudio binary>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP="$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")"
# shellcheck source=scripts/regress/gnome-session.sh
source "$HERE/gnome-session.sh"
gnome_session_setup native-alerts
rc=0
gnome_session_run 600 "$HERE/native_real_input.py" "$APP" "$GNOME_WORK/app" gui.alert_real_picks \
    gui.marker_real_rename gui.startup_real_keys || rc=$?
((rc == 0)) || GNOME_KEEP=1
exit "$rc"
