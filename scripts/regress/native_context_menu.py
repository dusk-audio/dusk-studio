"""Open, walk and close a context menu with the compositor's own pointer and keyboard.

The in-app case gui.context_menu_real_picks says what to do on stderr, in the main
window's pixels: "[real-input] click <x> <y> <what>" and "rclick" press the left and
the right button there, "[real-input] key <name>" taps a key, and "window" / "move" /
"shift" line the pointer up with the window as in native_mastering_lists.py. This
driver makes each through the private GNOME session's RemoteDesktop, so a press and
a key reach the app the way the user's do: under native Wayland, and under X11
through Xwayland, one app run each.
"""

import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gnome_file_drop import Desktop, Failure

CASE = "gui.context_menu_real_picks"
KEYSYMS = {"Escape": 0xff1b, "Up": 0xff52, "Down": 0xff54, "Return": 0xff0d}
SHIFT_L = 0xffe1
BUTTONS = {"click": 272, "rclick": 273}


def press(desktop, x, y, button):
    desktop.at(x, y)
    desktop.notify("NotifyPointerButton", "(ib)", button, True)
    time.sleep(0.05)
    desktop.notify("NotifyPointerButton", "(ib)", button, False)
    time.sleep(0.3)


def run_backend(desktop, binary, work, backend):
    root = Path(__file__).resolve().parents[2]
    base = work / backend
    config, music = base / "config", base / "music"
    config.mkdir(parents=True)
    music.mkdir()
    (config / "app-config.properties").write_text("scan_plugins_on_startup=0\n")
    env = dict(os.environ, DUSKSTUDIO_CONFIG_DIR=str(config), DUSKSTUDIO_MUSIC_DIR=str(music),
               DUSKSTUDIO_REAL_INPUT_DRIVER=backend, DUSKSTUDIO_RUN_SCENARIOS="gui:" + CASE,
               DUSKSTUDIO_FIXTURE_DIR=str(root / "build-tests") + ":" + str(root / "tests/fixtures"))
    if backend == "wayland":
        env["DUSKSTUDIO_NATIVE_WAYLAND"] = "1"
    else:
        env.pop("DUSKSTUDIO_NATIVE_WAYLAND", None)
        if not env.get("DISPLAY"):
            raise Failure("the session has no Xwayland display")
    out_path, err_path = base / "app.out", base / "app.err"
    origin = (0, 0)
    inputs = 0
    with out_path.open("w") as output, err_path.open("w") as errors:
        app = subprocess.Popen([binary], env=env, stdout=output, stderr=errors)
        deadline = time.monotonic() + 240
        offset = 0
        try:
            while app.poll() is None:
                if time.monotonic() > deadline:
                    raise Failure(backend + ": the app did not finish the case in time")
                with err_path.open("rb") as stream:
                    stream.seek(offset)
                    chunk = stream.read()
                complete = chunk[:chunk.rfind(b"\n") + 1]
                offset += len(complete)
                for line in complete.decode(errors="replace").splitlines():
                    if not line.startswith("[real-input] "):
                        continue
                    words = line.split()
                    if words[1] == "window":
                        origin = (int(words[2]), int(words[3])) if backend == "x11" else (0, 0)
                    elif words[1] == "move":
                        desktop.at(origin[0] + int(words[2]), origin[1] + int(words[3]))
                    elif words[1] == "shift":
                        origin = (origin[0] - int(words[2]), origin[1] - int(words[3]))
                    elif words[1] in BUTTONS:
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: {words[1]} {x},{y} to {' '.join(words[4:])}", flush=True)
                        press(desktop, x, y, BUTTONS[words[1]])
                        inputs += 1
                    elif words[1] == "key":
                        print(f"{backend}: key {words[2]}", flush=True)
                        desktop.tap(KEYSYMS[words[2]])
                        inputs += 1
                time.sleep(0.05)
        finally:
            if app.poll() is None:
                app.kill()
                app.wait()
    output = out_path.read_text(errors="replace")
    errors_text = err_path.read_text(errors="replace")
    for line in output.splitlines():
        if CASE in line or line.startswith("       "):
            print(f"{backend}: {line}", flush=True)
    if app.returncode != 0:
        raise Failure(f"{backend}: the app exited with status {app.returncode}")
    if backend == "wayland" and "using the native Wayland display" not in errors_text:
        raise Failure("the app did not use native Wayland")
    if "[PASS] " + CASE not in output:
        raise Failure(f"{backend}: {CASE} did not pass after {inputs} real inputs")


def drive(binary, work):
    desktop = Desktop()
    # The session's fresh virtual keyboard drops its first key.
    desktop.tap(SHIFT_L)
    failures = []
    for backend in ("wayland", "x11"):
        try:
            run_backend(desktop, binary, work, backend)
        except Failure as error:
            failures.append(str(error))
    if failures:
        raise Failure("; ".join(failures))
    print("Real input opened, walked and closed the context menu under native Wayland and X11", flush=True)


if __name__ == "__main__":
    try:
        if len(sys.argv) != 4 or sys.argv[1] != "drive":
            raise Failure("usage: native_context_menu.py drive <app> <work>")
        drive(sys.argv[2], Path(sys.argv[3]))
    except (Failure, OSError, subprocess.TimeoutExpired) as error:
        print("FAIL native context menu: " + str(error), flush=True)
        sys.exit(1)
