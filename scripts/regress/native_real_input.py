"""Run in-app cases that ask for the window system's own pointer and keyboard.

A case such as gui.context_menu_real_picks or gui.alert_real_picks says what to do on
stderr, in the main window's pixels: "[real-input] click <x> <y> <what>" and "rclick"
press the left and the right button there, "dclick" presses the left one twice
quickly, "down" presses the left button there and "up" glides the held pointer there
in small steps and lets go, "wheel <x> <y> <steps>" turns the wheel there, up for a
negative count, "[real-input] key <name>" taps a key by its keysym name,
with "ctrl+" for the Control key held, "type <text>" taps one key for each letter,
digit, space, minus or full stop, Shift held for a capital, "clip <text>" puts the
text on the session's clipboard from outside the app, "cover" opens another program's
window over the app and gives it the keyboard, and "uncover" closes that window.
"window <x> <y> <w> <h>" says where the app's window is, "move <x> <y>" puts the pointer
at a place in it, and "shift <dx> <dy>" how far from there it landed. A pointer kind
may name modifiers held while it acts, "shift+down" or "alt+click"; those of a "down"
are let go after its "up".

"drive" makes each input through the private GNOME session's RemoteDesktop, so a
press and a key reach the app the way the user's do: under native Wayland, and under
X11 through Xwayland, one app run each, or just the one named by a "wayland" or an
"x11" before the cases. "xtest" makes them through the XTest
extension of the X server DISPLAY names, with no Wayland compositor at all, the
machine that has only X11; x11_real_input.c is its client. An argument NAME=VALUE
before the cases is set in the app's environment.
"""

import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gnome_file_drop import Desktop, Failure, read_lines, wait_for

ACTIVATION = Path(__file__).resolve().parent / "gnome_window_activation.py"
KEYSYMS = {"Escape": 0xff1b, "Up": 0xff52, "Down": 0xff54, "Left": 0xff51, "Right": 0xff53, "Return": 0xff0d,
           "Tab": 0xff09, "space": 0x20, "minus": 0x2d, "period": 0x2e}
CHARACTERS = {" ": "space", "-": "minus", ".": "period"}
MODIFIERS = {"shift": 0xffe1, "ctrl": 0xffe3, "alt": 0xffe9}
SHIFT_L = MODIFIERS["shift"]
POINTER_KINDS = ("click", "rclick", "dclick", "down", "wheel")
DRIVE_BACKENDS = ("wayland", "x11")


class Cover:
    """gnome_window_activation.py's GTK window, maximized over the app. Mutter keeps
    a window opened after the user's last click from taking the keyboard, so a click
    on it gives it the keyboard, as the user's would; the case checks the app saw
    its window lose it."""

    def __init__(self, desktop, log):
        self.log = str(log)
        self.process = subprocess.Popen([sys.executable, "-I", str(ACTIVATION), "cover"],
                                        env=dict(os.environ, GTK_A11Y="none"),
                                        stdout=open(self.log, "w"), stderr=subprocess.STDOUT)
        if not wait_for(lambda: "MAPPED" in read_lines(self.log), 20):
            self.close()
            raise Failure("the cover window did not map")
        time.sleep(1.0)
        desktop.click(960, 540)
        # A click that missed it would have landed on the app instead.
        if not wait_for(lambda: any(line.startswith("POINTER ") for line in read_lines(self.log)), 5, step=0.1):
            self.close()
            raise Failure("the click meant for the cover window did not reach it")

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
            self.process.wait(timeout=10)
        time.sleep(0.5)


class RemoteDesktopInput:
    """The private GNOME session's RemoteDesktop, as an evdev device would send it."""

    BUTTONS = {"left": 272, "right": 273}

    def __init__(self):
        self.desktop = Desktop()
        # The session's fresh virtual keyboard drops its first key.
        self.desktop.tap(SHIFT_L)

    def at(self, x, y):
        self.desktop.at(x, y)

    def move(self, dx, dy):
        self.desktop.move(dx, dy)

    def button(self, which, pressed):
        self.desktop.notify("NotifyPointerButton", "(ib)", self.BUTTONS[which], pressed)

    def wheel(self, steps):
        self.desktop.notify("NotifyPointerAxisDiscrete", "(ui)", 0, steps)

    def key(self, keysym, pressed):
        self.desktop.key(keysym, pressed)

    def clip(self, text):
        subprocess.run(["wl-copy", "--", text], check=True, timeout=10)

    def cover(self, log):
        return Cover(self.desktop, log)

    def close(self):
        subprocess.run(["wl-copy", "--clear"], check=False, timeout=10)


class XTestInput:
    """The X server's XTest extension, through the x11_real_input client."""

    BUTTONS = {"left": 1, "right": 3}

    def __init__(self, client):
        self.client = subprocess.Popen([client], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.position = (0, 0)
        self.held = set()

    def send(self, request):
        if self.client.poll() is not None:
            raise Failure("the XTest client exited with status " + str(self.client.returncode))
        self.client.stdin.write(request + "\n")
        self.client.stdin.flush()
        reply = self.client.stdout.readline().strip()
        if reply != "ok":
            raise Failure(f"the X server refused '{request}': {reply or 'no answer'}")

    def at(self, x, y):
        self.position = (x, y)
        self.send(f"motion {x} {y}")
        time.sleep(0.1)

    def move(self, dx, dy):
        self.position = (self.position[0] + dx, self.position[1] + dy)
        self.send(f"motion {self.position[0]} {self.position[1]}")

    def button(self, which, pressed):
        self.send(f"button {self.BUTTONS[which]} {int(pressed)}")

    # X11 has no wheel axis: a notch is a press and release of button 4 (up) or 5.
    def wheel(self, steps):
        number = 4 if steps < 0 else 5
        for _ in range(abs(steps)):
            self.send(f"button {number} 1")
            self.send(f"button {number} 0")
            time.sleep(0.05)

    def key(self, keysym, pressed):
        self.send(f"key {keysym} {int(pressed)}")
        if pressed:
            self.held.add(keysym)
        else:
            self.held.discard(keysym)

    def clip(self, text):
        raise Failure("the X11-only driver has no clipboard to put '" + text + "' on")

    def cover(self, _log):
        raise Failure("the X11-only driver has no window to cover the app with")

    def close(self):
        try:
            for keysym in list(self.held):
                self.key(keysym, False)
            for which in self.BUTTONS:
                self.button(which, False)
        except (Failure, OSError):
            pass
        if self.client.poll() is None:
            self.client.stdin.close()
            try:
                self.client.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.client.kill()
                self.client.wait()


def press(device, which):
    device.button(which, True)
    time.sleep(0.05)
    device.button(which, False)
    time.sleep(0.3)


def glide(device, start, end):
    steps = max(1, max(abs(end[0] - start[0]), abs(end[1] - start[1])) // 4)
    done = (0, 0)
    for step in range(1, steps + 1):
        target = ((end[0] - start[0]) * step // steps, (end[1] - start[1]) * step // steps)
        device.move(target[0] - done[0], target[1] - done[1])
        done = target
        time.sleep(0.02)
    time.sleep(0.2)


def double_click(device):
    for _ in range(2):
        device.button("left", True)
        time.sleep(0.04)
        device.button("left", False)
        time.sleep(0.06)
    time.sleep(0.3)


def keysym(name):
    if name in KEYSYMS:
        return KEYSYMS[name]
    if len(name) == 1 and (name.isdigit() or "a" <= name <= "z"):
        return ord(name)
    raise Failure("no keysym for " + repr(name))


def tap(device, name, modifiers=()):
    *named, name = name.split("+") if len(name) > 1 else [name]
    if any(modifier not in MODIFIERS for modifier in named):
        raise Failure("no modifier in " + repr("+".join(named)))
    held = [MODIFIERS[modifier] for modifier in (*modifiers, *named)]
    code = keysym(name)
    for modifier in held:
        device.key(modifier, True)
    device.key(code, True)
    time.sleep(0.03)
    device.key(code, False)
    for modifier in reversed(held):
        device.key(modifier, False)
    time.sleep(0.5)


def type_text(device, text):
    for character in text:
        if "A" <= character <= "Z":
            tap(device, character.lower(), ("shift",))
        else:
            tap(device, CHARACTERS.get(character, character))


def pointer_kind(word):
    *modifiers, kind = word.split("+")
    if kind not in POINTER_KINDS or any(modifier not in MODIFIERS for modifier in modifiers):
        return None, ()
    return kind, tuple(MODIFIERS[modifier] for modifier in modifiers)


def hold(device, modifiers, pressed):
    for modifier in (modifiers if pressed else reversed(modifiers)):
        device.key(modifier, pressed)
    if modifiers:
        time.sleep(0.05)


def run_app(device, binary, work, backend, cases, extra_env):
    """Runs the app once with the cases and makes the inputs they ask for. Returns
    the app's exit status, how many inputs were made and the two logs' texts."""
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
        # A press that does not take leaves no other trace of the surface it reached.
        env.setdefault("WAYLAND_DEBUG", "client")
    else:
        env.pop("DUSKSTUDIO_NATIVE_WAYLAND", None)
        if not env.get("DISPLAY"):
            raise Failure(backend + ": no X display to run the app on")
    if backend == "xtest":
        env.pop("WAYLAND_DISPLAY", None)
    out_path, err_path = base / "app.out", base / "app.err"
    origin = (0, 0)
    inputs = 0
    held = None
    held_modifiers = ()
    cover = None
    with out_path.open("w") as output, err_path.open("w") as errors:
        app = subprocess.Popen([binary], env=env, stdout=output, stderr=errors)
        deadline = time.monotonic() + max(240, 60 + 120 * len(cases))
        offset = 0
        try:
            while app.poll() is None:
                if time.monotonic() > deadline:
                    raise Failure(backend + ": the app did not finish the cases in time")
                with err_path.open("rb") as stream:
                    stream.seek(offset)
                    chunk = stream.read()
                complete = chunk[:chunk.rfind(b"\n") + 1]
                offset += len(complete)
                for line in complete.decode(errors="replace").splitlines():
                    if not line.startswith("[real-input] "):
                        continue
                    words = line.split()
                    kind, modifiers = pointer_kind(words[1])
                    if words[1] == "window":
                        origin = (int(words[2]), int(words[3])) if backend != "wayland" else (0, 0)
                    elif words[1] == "move":
                        device.at(origin[0] + int(words[2]), origin[1] + int(words[3]))
                    elif words[1] == "shift":
                        origin = (origin[0] - int(words[2]), origin[1] - int(words[3]))
                    elif kind in ("click", "rclick"):
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: {words[1]} {x},{y} to {' '.join(words[4:])}", flush=True)
                        device.at(x, y)
                        hold(device, modifiers, True)
                        press(device, "left" if kind == "click" else "right")
                        hold(device, modifiers, False)
                        inputs += 1
                    elif kind == "down":
                        held = (origin[0] + int(words[2]), origin[1] + int(words[3]))
                        print(f"{backend}: {words[1]} {held[0]},{held[1]} on {' '.join(words[4:])}", flush=True)
                        device.at(*held)
                        held_modifiers = modifiers
                        hold(device, held_modifiers, True)
                        device.button("left", True)
                        time.sleep(0.2)
                    elif words[1] == "up":
                        if held is None:
                            raise Failure(backend + ": the case let go of a button it never pressed")
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: up {x},{y} {' '.join(words[4:])}", flush=True)
                        glide(device, held, (x, y))
                        device.button("left", False)
                        hold(device, held_modifiers, False)
                        held, held_modifiers = None, ()
                        inputs += 1
                        time.sleep(0.3)
                    elif kind == "wheel":
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: {words[1]} {words[4]} at {x},{y} on {' '.join(words[5:])}", flush=True)
                        device.at(x, y)
                        hold(device, modifiers, True)
                        device.wheel(int(words[4]))
                        hold(device, modifiers, False)
                        time.sleep(0.3)
                        inputs += 1
                    elif kind == "dclick":
                        x, y = origin[0] + int(words[2]), origin[1] + int(words[3])
                        print(f"{backend}: {words[1]} {x},{y} to {' '.join(words[4:])}", flush=True)
                        device.at(x, y)
                        hold(device, modifiers, True)
                        double_click(device)
                        hold(device, modifiers, False)
                        inputs += 1
                    elif words[1] == "key":
                        print(f"{backend}: key {words[2]}", flush=True)
                        tap(device, words[2])
                        inputs += 1
                    elif words[1] == "type":
                        text = line.split(" ", 2)[2]
                        print(f"{backend}: type {text}", flush=True)
                        type_text(device, text)
                        inputs += 1
                    elif words[1] == "clip":
                        text = line.split(" ", 2)[2]
                        print(f"{backend}: clip {text}", flush=True)
                        device.clip(text)
                    elif words[1] == "cover":
                        print(f"{backend}: another window takes the keyboard", flush=True)
                        cover = device.cover(base / "cover.log")
                    elif words[1] == "uncover" and cover is not None:
                        cover.close()
                        cover = None
                time.sleep(0.05)
        finally:
            if cover is not None:
                cover.close()
            if held is not None:
                device.button("left", False)
                hold(device, held_modifiers, False)
            if app.poll() is None:
                # Another machine's launcher has an app to stop there first.
                app.terminate()
                try:
                    app.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    app.kill()
                    app.wait()
    return app.returncode, inputs, out_path.read_text(errors="replace"), err_path.read_text(errors="replace")


def run_backend(device, binary, work, backend, cases, extra_env):
    status, inputs, output, errors_text = run_app(device, binary, work, backend, cases, extra_env)
    for line in output.splitlines():
        if any(case in line for case in cases) or line.startswith("       "):
            print(f"{backend}: {line}", flush=True)
    if status != 0:
        raise Failure(f"{backend}: the app exited with status {status}")
    if backend == "wayland" and "using the native Wayland display" not in errors_text:
        raise Failure("the app did not use native Wayland")
    failed = [case for case in cases if "[PASS] " + case not in output]
    if failed:
        raise Failure(f"{backend}: {', '.join(failed)} did not pass after {inputs} real inputs")


def split_arguments(args):
    extra_env = dict(arg.split("=", 1) for arg in args if "=" in arg)
    cases = [arg for arg in args if "=" not in arg]
    if not cases:
        raise Failure("no case to run")
    return extra_env, cases


def drive(binary, work, args):
    backends = [arg for arg in args if arg in DRIVE_BACKENDS] or DRIVE_BACKENDS
    extra_env, cases = split_arguments([arg for arg in args if arg not in DRIVE_BACKENDS])
    device = RemoteDesktopInput()
    failures = []
    try:
        for backend in backends:
            try:
                run_backend(device, binary, work, backend, cases, extra_env)
            except Failure as error:
                failures.append(str(error))
    finally:
        device.close()
    if failures:
        raise Failure("; ".join(failures))
    names = {"wayland": "native Wayland", "x11": "X11"}
    print("Real input passed " + ", ".join(cases) + " under " + " and ".join(names[b] for b in backends), flush=True)


def drive_xtest(binary, client, work, args):
    extra_env, cases = split_arguments(args)
    if os.environ.get("WAYLAND_DISPLAY"):
        raise Failure("WAYLAND_DISPLAY is set; the X11-only run must have no Wayland compositor")
    device = XTestInput(client)
    try:
        run_backend(device, binary, work, "xtest", cases, extra_env)
    finally:
        device.close()
    print("Real input passed " + ", ".join(cases) + " under X11 alone, through XTest", flush=True)


if __name__ == "__main__":
    try:
        if len(sys.argv) >= 5 and sys.argv[1] == "drive":
            drive(sys.argv[2], Path(sys.argv[3]), sys.argv[4:])
        elif len(sys.argv) >= 6 and sys.argv[1] == "xtest":
            drive_xtest(sys.argv[2], sys.argv[3], Path(sys.argv[4]), sys.argv[5:])
        else:
            raise Failure("usage: native_real_input.py drive <app> <work> [wayland|x11] [NAME=VALUE]... <case>...\n"
                          "       native_real_input.py xtest <app> <x11_real_input> <work> [NAME=VALUE]... <case>...")
    except (Failure, OSError, subprocess.TimeoutExpired, subprocess.CalledProcessError) as error:
        print("FAIL native real input: " + str(error), flush=True)
        sys.exit(1)
