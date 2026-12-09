#!/usr/bin/env bash
# The accessibility fixture read and driven through AT-SPI, the way a screen
# reader reaches the app, under native Wayland and under X11 through Xwayland,
# in a private headless GNOME session with its own accessibility bus.
set -uo pipefail

APP="${1:?usage: a11y-probe.sh <DuskStudio binary>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP="$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")"
if ! python3 -I -c 'import gi; gi.require_version("Atspi", "2.0")' 2>/dev/null; then
    echo "SKIP: no Python GObject bindings for AT-SPI (python3-gi, gir1.2-atspi-2.0)"
    exit 77
fi
# shellcheck source=scripts/regress/gnome-session.sh
source "$HERE/gnome-session.sh"
gnome_session_setup a11y-probe
rc=0
gnome_session_run 600 "$HERE/a11y_probe.py" "$APP" "$GNOME_WORK/app" || rc=$?
((rc == 0)) || GNOME_KEEP=1
exit "$rc"
