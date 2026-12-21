#!/usr/bin/env bash
# A context menu opened, walked and closed with the compositor's own pointer and
# keyboard, and a unit's editor in an aux lane staying bright under Settings and blocking
# the press that ends it, under native Wayland and under X11 through Xwayland, in a
# private headless GNOME session.
set -uo pipefail

APP="${1:?usage: native-context-menu.sh <DuskStudio binary>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP="$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")"
# shellcheck source=scripts/regress/gnome-session.sh
source "$HERE/gnome-session.sh"
gnome_session_setup native-context-menu
rc=0
gnome_session_run 600 "$HERE/native_real_input.py" "$APP" "$GNOME_WORK/app" gui.context_menu_real_picks \
    gui.aux_builtin_editor_real_menu_press || rc=$?
((rc == 0)) || GNOME_KEEP=1
exit "$rc"
