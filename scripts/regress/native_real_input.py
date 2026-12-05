"""Run in-app cases that ask for the compositor's own pointer and keyboard.

A case such as gui.context_menu_real_picks or gui.alert_real_picks says what to do on
stderr, in the main window's pixels: "[real-input] click <x> <y> <what>" and "rclick"
press the left and the right button there, "dclick" presses the left one twice
quickly, "down" presses the left button there and "up" glides the held pointer there
in small steps and lets go, "wheel <x> <y> <steps>" turns the wheel there, up for a
negative count, "[real-input] key <name>" taps a key by its keysym name,
with "ctrl+" for the Control key held, "type <text>" taps one key for each letter,
digit or space, "clip <text>" puts the text on the session's clipboard from
outside the app, and "window" / "move" / "shift" line the pointer up with the window as
in native_mastering_lists.py. This driver makes each through the private GNOME
session's RemoteDesktop, so a press and a key reach the app the way the user's do:
under native Wayland, and under X11 through Xwayland, one app run each. An argument
NAME=VALUE before the cases is set in the app's environment.
"""

import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gnome_file_drop import Desktop, Failure

KEYSYMS = {"Escape": 0xff1b, "Up": 0xff52, "Down": 0xff54, "Return": 0xff0d, "Tab": 0xff09, "space": 0x20}
SHIFT_L = 0xffe1
CONTROL_L = 0xffe3
BUTTONS = {"click": 272, "rclick": 273}


def press(desktop, x, y, button):
    desktop.at(x, y)
    desktop.notify("NotifyPointerButton", "(ib)", button, True)
    time.sleep(0.05)
    desktop.notify("NotifyPointerButton", "(ib)", button, False)
    time.sleep(0.3)


def glide(desktop, start, end):
    steps = max(1, max(abs(end[0] - start[0]), abs(end[1] - start[1])) // 4)
    done = (0, 0)
    for step in range(1, steps + 1):
        target = ((end[0] - start[0]) * step // steps, (end[1] - start[1]) * step // steps)
        desktop.move(target[0] - done[0], target[1] - done[1])
        done = target
        time.sleep(0.02)
    time.sleep(0.2)


def double_click(desktop, x, y):
    desktop.at(x, y)
    for _ in range(2):
        desktop.notify("NotifyPointerButton", "(ib)", BUTTONS["click"], True)
        time.sleep(0.04)
        desktop.notify("NotifyPointerButton", "(ib)", BUTTONS["click"], False)
        time.sleep(0.06)
    time.sleep(0.3)


def keysym(name):
    if name in KEYSYMS:
        return KEYSYMS[name]
    if len(name) == 1 and (name.isdigit() or "a" <= name <= "z"):
        return ord(name)
    raise Failure("no keysym for " + repr(name))


def tap(desktop, name):
    if name.startswith("ctrl+"):
        desktop.tap(keysym(name[len("ctrl+"):]), CONTROL_L)
    else:
        desktop.tap(keysym(name))


def clip(text):
    subprocess.run(["wl-copy", "--", text], check=True, timeout=10)


def run_backend(desktop, binary, work, backend, cases, extra_env):
    root = Path(__file__).resolve().parents[2]
    base = work / backend
    config, music = base / "config", base / "music"
    config.mkdir(parents=True)
    music.mkdir()
    (config / "app-config.properties").write_text("scan_plugins_on_startup=0\n")
    env = dict(os.environ, DUSKSTUDIO_CONFIG_DIR=str(config), DUSKSTUDIO_MUSIC_DIR=str(music),
               DUSKSTUDIO_REAL_INPUT_DRIVER=backend, DUSKSTUDIO_RUN_SCENARIOS="gui:" + ",".join(cases),
               DUSKSTUDIO_FIXTURE_DIR=str(root / "build-tests") + ":" + str(root / "tests/fixtures"))
    env.update(extra_env)
    if backend == "wayland":
        env["DUSKSTUDIO_NATIVE_WAYLAND"] = "1"
    else:
        env.pop("DUSKSTUDIO_NATIVE_WAYLAND", None)
        if not env.get("DISPLAY"):
            raise Failure("the session has no Xwayland display")
    out_path, err_path = base / "app.out", base / "app.err"
    origin = (0, 0)
    inputs = 0
    held = None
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
                    elif words[1] == "down":
                        held = (origin[0] + int(words[2]), origin[1] + int(words[3]))
                        print(f"{backend}: down {held[0]},{held[1]} on {' '.join(words[4:])}", flush=True)
                        desktop.at(*held)
                        desktop.button(True)
                        time.sleep(0.2)
                    elif words[1] == "up":
                        if held is None:
                            raise Failure(backend + ": the case let go of a button it never pressed")
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: up {x},{y} {' '.join(words[4:])}", flush=True)
                        glide(desktop, held, (x, y))
                        desktop.button(False)
                        held = None
                        time.sleep(0.3)
                    elif words[1] == "wheel":
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: wheel {words[4]} at {x},{y} on {' '.join(words[5:])}", flush=True)
                        desktop.at(x, y)
                        desktop.notify("NotifyPointerAxisDiscrete", "(ui)", 0, int(words[4]))
                        time.sleep(0.3)
                        inputs += 1
                    elif words[1] == "dclick":
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: dclick {x},{y} to {' '.join(words[4:])}", flush=True)
                        double_click(desktop, x, y)
                        inputs += 1
                    elif words[1] == "key":
                        print(f"{backend}: key {words[2]}", flush=True)
                        tap(desktop, words[2])
                        inputs += 1
                    elif words[1] == "type":
                        text = line.split(" ", 2)[2]
                        print(f"{backend}: type {text}", flush=True)
                        for character in text:
                            tap(desktop, "space" if character == " " else character)
                        inputs += 1
                    elif words[1] == "clip":
                        text = line.split(" ", 2)[2]
                        print(f"{backend}: clip {text}", flush=True)
                        clip(text)
                time.sleep(0.05)
        finally:
            if held is not None:
                desktop.button(False)
            if app.poll() is None:
                app.kill()
                app.wait()
    output = out_path.read_text(errors="replace")
    errors_text = err_path.read_text(errors="replace")
    for line in output.splitlines():
        if any(case in line for case in cases) or line.startswith("       "):
            print(f"{backend}: {line}", flush=True)
    if app.returncode != 0:
        raise Failure(f"{backend}: the app exited with status {app.returncode}")
    if backend == "wayland" and "using the native Wayland display" not in errors_text:
        raise Failure("the app did not use native Wayland")
    failed = [case for case in cases if "[PASS] " + case not in output]
    if failed:
        raise Failure(f"{backend}: {', '.join(failed)} did not pass after {inputs} real inputs")


def drive(binary, work, args):
    extra_env = dict(arg.split("=", 1) for arg in args if "=" in arg)
    cases = [arg for arg in args if "=" not in arg]
    if not cases:
        raise Failure("no case to run")
    desktop = Desktop()
    # The session's fresh virtual keyboard drops its first key.
    desktop.tap(SHIFT_L)
    failures = []
    for backend in ("wayland", "x11"):
        try:
            run_backend(desktop, binary, work, backend, cases, extra_env)
        except Failure as error:
            failures.append(str(error))
    subprocess.run(["wl-copy", "--clear"], check=False, timeout=10)
    if failures:
        raise Failure("; ".join(failures))
    print("Real input passed " + ", ".join(cases) + " under native Wayland and X11", flush=True)


if __name__ == "__main__":
    try:
        if len(sys.argv) < 5 or sys.argv[1] != "drive":
            raise Failure("usage: native_real_input.py drive <app> <work> [NAME=VALUE]... <case>...")
        drive(sys.argv[2], Path(sys.argv[3]), sys.argv[4:])
    except (Failure, OSError, subprocess.TimeoutExpired, subprocess.CalledProcessError) as error:
        print("FAIL native real input: " + str(error), flush=True)
        sys.exit(1)
