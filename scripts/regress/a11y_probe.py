"""Read and drive the app's native accessibility trees through AT-SPI, as a screen reader does.

Three in-app cases hold a native window open while this driver works on it, each
writing "ready" into DUSKSTUDIO_A11Y_PROBE_DIR and waiting for "done" there:
gui.a11y_fixture, a panel whose tree goes out through AccessKit,
gui.a11y_console, the console paged so most strips are off the page, whose bus 2
the driver solos and whose automation menu it opens with a click, and
gui.a11y_mastering, where it opens the loudness Target menu.
The driver finds the window on the private session's
accessibility bus and checks the roles, names, values (number and text), Showing
and focus it reports, then clicks, sets values and moves the focus through AT-SPI
and reads the results back, under native Wayland and under X11 through Xwayland,
one app run per case and backend.
"""

import os
from pathlib import Path
import subprocess
import sys
import time

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, GLib  # noqa: E402

FIXTURE_CASE = "gui.a11y_fixture"
FIXTURE_TITLE = "Dusk Studio accessibility fixture"
CONSOLE_CASE = "gui.a11y_console"
CONSOLE_TITLE = "Console"


class Failure(Exception):
    pass


def pump(seconds):
    end = time.monotonic() + seconds
    context = GLib.MainContext.default()
    while time.monotonic() < end:
        while context.iteration(False):
            pass
        time.sleep(0.02)


def wait_for(what, condition, seconds=10):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        pump(0.05)
        try:
            if condition():
                return
        except GLib.Error:
            pass
    raise Failure(what)


REGISTRY_PATHS = ("/usr/libexec/at-spi2/at-spi2-registryd", "/usr/libexec/at-spi2-registryd",
                  "/usr/lib/at-spi2-core/at-spi2-registryd", "/usr/lib/at-spi2/at-spi2-registryd")


def enable_accessibility():
    """Turns the session's accessibility bus on and starts its registry.

    A bus broker with systemd activation cannot start the registry in a session
    without a systemd user manager, which is what a private session is, so the
    driver starts it and stops it with the session.
    """
    subprocess.run(["gdbus", "call", "--session", "--dest", "org.a11y.Bus", "--object-path", "/org/a11y/bus",
                    "--method", "org.freedesktop.DBus.Properties.Set", "org.a11y.Status", "IsEnabled", "<true>"],
                   check=True, stdout=subprocess.DEVNULL, timeout=30)
    registry = next((path for path in REGISTRY_PATHS if os.access(path, os.X_OK)), None)
    if registry is None:
        raise Failure("no at-spi2-registryd")
    return subprocess.Popen([registry], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def find_window(title, deadline):
    desktop = Atspi.get_desktop(0)
    while time.monotonic() < deadline:
        pump(0.1)
        for i in range(desktop.get_child_count()):
            app = desktop.get_child_at_index(i)
            if app is None:
                continue
            for j in range(app.get_child_count()):
                window = app.get_child_at_index(j)
                if window is not None and window.get_name() == title:
                    app.set_cache_mask(Atspi.Cache.NONE)
                    return window
    raise Failure("no window named '" + title + "' on the accessibility bus")


def children(node):
    return [node.get_child_at_index(i) for i in range(node.get_child_count())]


# libatspi keeps what it read about a node until an event says otherwise; the
# checks read the app afresh each time.
def fresh(node):
    node.clear_cache_single()
    return node


def has(node, state):
    return fresh(node).get_state_set().contains(state)


def value_text(node):
    return Atspi.Value.get_text(fresh(node))


def check(condition, what, failures):
    if not condition:
        failures.append(what)


def probe_fixture(window, backend, report):
    failures = []
    nodes = children(window)
    by_name = {node.get_name(): node for node in nodes}
    report(f"{backend}: the window holds " + ", ".join(
        f"{node.get_name()!r} ({node.get_role_name()})" for node in nodes))

    mute, units, freeze, level = (by_name.get(name) for name in ("Mute", "Show decibels", "Freeze", "Level"))
    offscreen, takes = by_name.get("Offscreen"), by_name.get("Takes")
    status = next((node for node in nodes if node.get_role() == Atspi.Role.LABEL), None)
    if None in (mute, units, freeze, level, offscreen, takes, status):
        raise Failure(f"{backend}: a fixture control is missing from the tree")

    check(mute.get_role() == Atspi.Role.TOGGLE_BUTTON, "Mute is not a toggle button", failures)
    check(not has(mute, Atspi.StateType.PRESSED), "Mute starts pressed", failures)
    check(mute.get_description() == "Silences the fixture", "Mute lost its description", failures)
    check(freeze.get_role() == Atspi.Role.BUTTON, "Freeze is not a push button", failures)
    check(level.get_role() == Atspi.Role.SLIDER, "Level is not a slider", failures)
    check(abs(level.get_current_value() - 0.5) < 1e-9, "Level does not read 0.5", failures)
    check(abs(level.get_minimum_value()) < 1e-9 and abs(level.get_maximum_value() - 1.0) < 1e-9,
          "Level's range is not 0 to 1", failures)
    check(abs(level.get_minimum_increment() - 0.05) < 1e-9, "Level's step is not 0.05", failures)
    check(value_text(level) == "50 percent", f"Level's value text reads {value_text(level)!r}", failures)
    check(status.get_name() == "Pressed 0 times", f"the status reads {status.get_name()!r}", failures)
    for node in (mute, units, freeze, level):
        check(has(node, Atspi.StateType.SHOWING) and has(node, Atspi.StateType.VISIBLE),
              f"{node.get_name()} is not showing", failures)
    check(not has(offscreen, Atspi.StateType.SHOWING), "a control with no bounds reports showing", failures)

    rows = children(takes)
    check(takes.get_role() == Atspi.Role.PANEL, "the takes list is not a panel", failures)
    check(len(rows) == 8, f"the takes list holds {len(rows)} rows, not 8", failures)
    showing = [row.get_name() for row in rows if has(row, Atspi.StateType.SHOWING)]
    check(showing == ["Take 1", "Take 2", "Take 3"], f"the rows showing are {showing}", failures)

    screen = mute.get_extents(Atspi.CoordType.SCREEN)
    local = mute.get_extents(Atspi.CoordType.WINDOW)
    report(f"{backend}: Mute at screen {screen.x},{screen.y} {screen.width}x{screen.height}, "
           f"window {local.x},{local.y}")
    check(screen.width > 0 and screen.height > 0, "Mute has no size", failures)
    if backend == "x11":
        check(screen.x > local.x and screen.y > local.y,
              "on X11 the screen position does not include the window's place", failures)

    events = []

    def heard(event):
        events.append((event.type, event.source.get_name() if event.source else ""))

    listener = Atspi.EventListener.new(heard)
    listener.register("object:property-change:accessible-value")

    mute.do_action(0)
    wait_for("Mute did not turn on after a click", lambda: has(mute, Atspi.StateType.PRESSED))

    events.clear()
    units.do_action(0)
    wait_for("Level's value text did not change to decibels",
             lambda: value_text(level) == "-6.0 dB")
    check(abs(level.get_current_value() - 0.5) < 1e-9, "Level's number moved with its units", failures)
    wait_for("no accessible-value event came for a change of text alone",
             lambda: any(source == "Level" for _, source in events), 5)

    freeze.do_action(0)
    wait_for("the status did not count the press", lambda: fresh(status).get_name() == "Pressed 1 time")

    level.set_current_value(0.25)
    wait_for("Level did not take 0.25", lambda: abs(fresh(level).get_current_value() - 0.25) < 1e-9)
    check(value_text(level) == "-12.0 dB", f"Level's text after 0.25 reads {value_text(level)!r}", failures)

    level.grab_focus()
    wait_for("Level did not report focus", lambda: has(level, Atspi.StateType.FOCUSED), 5)

    listener.deregister("object:property-change:accessible-value")
    if failures:
        raise Failure(f"{backend}: " + "; ".join(failures))
    report(f"{backend}: roles, names, values, Showing and actions read back as the fixture set them")


def named_children(node):
    return {child.get_name(): child for child in children(node)}


def probe_console(window, backend, report):
    failures = []
    strips = named_children(window)
    tracks = [f"Track {n}" for n in range(1, 25)]
    missing = [name for name in tracks if name not in strips]
    if missing:
        raise Failure(f"{backend}: the console tree has no " + ", ".join(missing))
    report(f"{backend}: the console holds {len(strips)} strips and lanes, all 24 tracks among them")

    def control(track, title):
        found = named_children(strips[f"Track {track}"]).get(f"Track {track} {title}")
        if found is None:
            raise Failure(f"{backend}: there is no 'Track {track} {title}'")
        return found

    first, last = strips["Track 1"], strips["Track 24"]
    check(has(first, Atspi.StateType.SHOWING), "Track 1, on the page, is not showing", failures)
    check(not has(last, Atspi.StateType.SHOWING), "Track 24, off the page, reports showing", failures)
    shown = [name for name in tracks if has(strips[name], Atspi.StateType.SHOWING)]
    report(f"{backend}: the strips showing are " + ", ".join(shown))
    check(0 < len(shown) < 24, f"{len(shown)} strips show, not one page of them", failures)

    fader = control(3, "fader")
    check(fader.get_role() == Atspi.Role.SLIDER, "Track 3 fader is not a slider", failures)
    check(has(fader, Atspi.StateType.SHOWING), "Track 3 fader is not showing", failures)
    check(value_text(fader) == "0.0 dB", f"Track 3 fader reads {value_text(fader)!r}", failures)
    hidden = control(24, "fader")
    check(not has(hidden, Atspi.StateType.SHOWING), "Track 24 fader, off the page, reports showing", failures)
    for title in ("pan", "mute", "solo", "record arm", "input monitor", "phase invert", "bus 1 assign",
                  "automation mode", "insert slot"):
        control(3, title)

    mute = control(1, "mute")
    check(mute.get_role() == Atspi.Role.TOGGLE_BUTTON, "Track 1 mute is not a toggle button", failures)
    mute.do_action(0)
    wait_for(f"{backend}: Track 1 mute did not turn on after a click", lambda: has(mute, Atspi.StateType.PRESSED))

    fader.set_current_value(-6.0)
    wait_for(f"{backend}: Track 3 fader did not read -6.0 dB", lambda: value_text(fader) == "-6.0 dB")
    floor = control(2, "fader")
    floor.set_current_value(floor.get_minimum_value())
    wait_for(f"{backend}: Track 2 fader did not read -INF dB", lambda: value_text(floor) == "-INF dB")
    pan = control(2, "pan")
    pan.set_current_value(-0.42)
    wait_for(f"{backend}: Track 2 pan did not read L42", lambda: value_text(pan) == "L42")
    offpage = control(20, "fader")
    check(not has(offpage, Atspi.StateType.SHOWING), "Track 20 fader, off the page, reports showing", failures)
    offpage.set_current_value(-3.0)
    wait_for(f"{backend}: Track 20 fader, off the page, did not read -3.0 dB",
             lambda: value_text(offpage) == "-3.0 dB")

    control(5, "fader").grab_focus()
    pump(1.0)

    if "Bus 2" not in strips:
        raise Failure(f"{backend}: the console tree has no 'Bus 2'")
    bus = named_children(strips["Bus 2"])
    for title in ("name", "fader", "pan", "mute", "solo", "automation mode"):
        if f"Bus 2 {title}" not in bus:
            raise Failure(f"{backend}: there is no 'Bus 2 {title}'")
    solo = bus["Bus 2 solo"]
    check(solo.get_role() == Atspi.Role.TOGGLE_BUTTON, "Bus 2 solo is not a toggle button", failures)
    solo.do_action(0)
    wait_for(f"{backend}: Bus 2 solo did not turn on after a click", lambda: has(solo, Atspi.StateType.PRESSED))
    # The click opens the menu, as a pointer's does; the case reads it.
    automation = bus["Bus 2 automation mode"]
    check(value_text(automation) == "Off", f"Bus 2 automation mode reads {value_text(automation)!r}", failures)
    check(automation.do_action(0), "Bus 2 automation mode refused a click", failures)
    pump(1.0)

    if failures:
        raise Failure(f"{backend}: " + "; ".join(failures))
    report(f"{backend}: the console's titles, values, Showing and actions read back as the session holds them")


def probe_mastering(window, backend, report):
    controls = named_children(window)
    failures = []
    for title in ("Load mix...", "Load latest mixdown", "Export master...", "|<<", "Play", "Stop",
                  "Reset I", "Target", "Mastering module"):
        if title not in controls:
            raise Failure(f"{backend}: the mastering page has no {title!r}")
        node = controls[title]
        check(node.get_role() == Atspi.Role.BUTTON, f"{title} is not a button", failures)
        check(has(node, Atspi.StateType.SHOWING), f"{title} is not showing", failures)
    target = controls["Target"]
    check(value_text(target) == "Apple Music  (-16 LUFS / -1 dBTP)", f"Target reads {value_text(target)!r}", failures)
    check(value_text(controls["Mastering module"]) == "Limiter", "Mastering module did not read Limiter", failures)
    check(target.do_action(0), "Target refused a click", failures)
    if failures:
        raise Failure(f"{backend}: " + "; ".join(failures))
    report(f"{backend}: read the mastering controls and pressed Target")


CASES = {
    "fixture": (FIXTURE_CASE, FIXTURE_TITLE, probe_fixture),
    "console": (CONSOLE_CASE, CONSOLE_TITLE, probe_console),
    "mastering": ("gui.a11y_mastering", "Mastering", probe_mastering),
}


def run_backend(binary, work, backend, case):
    scenario, title, probe = CASES[case]
    root = Path(__file__).resolve().parents[2]
    base = work / f"{backend}-{case}"
    config, music, probe_dir = base / "config", base / "music", base / "probe"
    for folder in (config, music, probe_dir):
        folder.mkdir(parents=True)
    (config / "app-config.properties").write_text("scan_plugins_on_startup=0\n")
    env = dict(os.environ, DUSKSTUDIO_CONFIG_DIR=str(config), DUSKSTUDIO_MUSIC_DIR=str(music),
               DUSKSTUDIO_RUN_SCENARIOS="gui:" + scenario, DUSKSTUDIO_A11Y_PROBE_DIR=str(probe_dir),
               DUSKSTUDIO_FIXTURE_DIR=str(root / "build-tests") + ":" + str(root / "tests/fixtures"))
    if backend == "wayland":
        env["DUSKSTUDIO_NATIVE_WAYLAND"] = "1"
    else:
        env.pop("DUSKSTUDIO_NATIVE_WAYLAND", None)
        if not env.get("DISPLAY"):
            raise Failure("the session has no Xwayland display")
    out_path, err_path = base / "app.out", base / "app.err"

    def report(line):
        print(line, flush=True)

    with out_path.open("w") as output, err_path.open("w") as errors:
        app = subprocess.Popen([binary], env=env, stdout=output, stderr=errors)
        try:
            deadline = time.monotonic() + 120
            while not (probe_dir / "ready").exists():
                if app.poll() is not None:
                    raise Failure(f"{backend}: the app exited before the fixture was ready")
                if time.monotonic() > deadline:
                    raise Failure(f"{backend}: the fixture never wrote ready")
                time.sleep(0.1)
            try:
                probe(find_window(title, time.monotonic() + 30), backend, report)
            finally:
                (probe_dir / "done").write_text("done\n")
            app.wait(timeout=120)
        finally:
            if app.poll() is None:
                app.kill()
                app.wait()
    output = out_path.read_text(errors="replace")
    for line in output.splitlines():
        if scenario in line or line.startswith("       "):
            print(f"{backend}: {line}", flush=True)
    if app.returncode != 0:
        raise Failure(f"{backend}: the app exited with status {app.returncode}")
    if backend == "wayland" and "using the native Wayland display" not in err_path.read_text(errors="replace"):
        raise Failure("the app did not use native Wayland")
    if "[PASS] " + scenario not in output:
        raise Failure(f"{backend}: {scenario} did not pass")


def drive(binary, work):
    registry = enable_accessibility()
    failures = []
    try:
        time.sleep(1)
        Atspi.init()
        for backend in ("wayland", "x11"):
            for case in CASES:
                try:
                    run_backend(binary, work, backend, case)
                except Failure as error:
                    failures.append(str(error))
    finally:
        registry.terminate()
        registry.wait(timeout=10)
    if failures:
        raise Failure("; ".join(failures))
    print("AT-SPI read and drove the fixture, console and mastering page under native Wayland and X11", flush=True)


if __name__ == "__main__":
    try:
        if len(sys.argv) != 4 or sys.argv[1] != "drive":
            raise Failure("usage: a11y_probe.py drive <app> <work>")
        drive(sys.argv[2], Path(sys.argv[3]))
    except (Failure, OSError, subprocess.SubprocessError, GLib.Error) as error:
        print("FAIL accessibility probe: " + str(error), flush=True)
        sys.exit(1)
