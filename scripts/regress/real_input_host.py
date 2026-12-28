#!/usr/bin/env python3
"""Runs the real-input window cases with the own mouse and keyboard of the Mac
build node or the Windows guest.

    real_input_host.py mac|windows <work folder> --app <app> --fixtures <folders>
        [--host user@host] [--group N] [--pictures] [case]...

native_real_input.py says what a case asks for and makes the inputs; this file
adds the two machines. The Mac is driven over Screen Sharing (vncdotool), the
guest through QEMU, so the app gets each press the way it gets the user's. Each
machine's real-input-app.sh stands in for the app binary: it runs the app in the
desktop session there, streams its output back and removes what it put there.

Without named cases it runs every case the ordinary suite skips for want of a
driver, as scripts/regress/windows/lib.ps1 lists them. Several cases share one
app start. A case that fails runs once more on its own; if it then passes it is
reported as unsteady, never as a plain pass. <work folder>/results.tsv holds one
line for each case.
"""

import argparse
import base64
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE / "mac")]
import gui_parts  # noqa: E402
import native_real_input as real_input  # noqa: E402
from native_real_input import Failure  # noqa: E402

NEEDS_DRIVER = "requires a driver sending real pointer input"
RERUN_LIMIT = 5


class Pictures:
    """Numbered pictures of the machine's screen in the current run's folder."""

    def __init__(self, every_input):
        self.every_input, self.folder, self.count = every_input, None, 0

    def begin(self, folder):
        self.folder, self.count = folder, 0

    def name(self, what):
        self.count += 1
        return self.folder / f"{self.count:03d}-{what}.png"


class MacDesktop:
    """The Mac's console session, through its own Screen Sharing server."""

    BUTTONS = {"left": 1, "right": 3}
    NAMES = {0x20: "space", 0xff0d: "return", 0xff1b: "esc", 0xff09: "tab", 0xff52: "up", 0xff54: "down",
             0xff51: "left", 0xff53: "right", 0xffe1: "shift", 0xffe3: "super", 0xffe9: "meta"}
    # macOS scales a slow notch down to a fraction of a line.
    NOTCHES = 20
    # Apple's "Your screen is being controlled" bubble covers the top right corner
    # for this long after a connection.
    BUBBLE_SECONDS = 25
    ALLOW = (1019, 408)

    def __init__(self, host, pictures):
        import vnc
        self.vnc, self.pictures = vnc, pictures
        self.ssh = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=15", host]
        user, _, name = host.rpartition("@")
        self.position, self.shifted, self.clipboard = (0, 0), False, None
        login = os.environ.get("DUSK_REGRESS_MAC_VNC_LOGIN", "~/.config/dusk-mac-vnc/login")
        self.api, self.client, password = vnc.connect(
            os.environ.get("DUSK_REGRESS_MAC_VNC_HOST", name), os.environ.get("DUSK_REGRESS_MAC_VNC_USER", user), login)
        self.ready_at = time.monotonic() + self.BUBBLE_SECONDS
        self.awake = ""
        try:
            self.awake = self.remote("nohup caffeinate -d -i -u -s -t 1800 >/dev/null 2>&1 & echo $!").strip()
            if self.locked():
                vnc.unlock(self.client, password)
                if self.locked():
                    raise Failure("the Mac's screen is locked and did not unlock")
        except BaseException:
            self.close()
            raise

    def remote(self, script, timeout=60):
        done = subprocess.run([*self.ssh, "bash -s"], input=script, capture_output=True, text=True, timeout=timeout)
        if done.returncode == 255:
            raise Failure("no ssh connection to the Mac: " + done.stderr.strip())
        return done.stdout

    def locked(self):
        return "yes" in self.remote('ioreg -n Root -d1 | grep -q "CGSSessionScreenIsLocked\\"=Yes" && echo yes')

    def prepare(self, launcher, env):
        """A new build asks for the microphone at its first start, over whatever is
        under the pointer. That start happens here, and only that prompt is
        answered, with Allow."""
        app = subprocess.Popen([launcher], env=dict(os.environ, **env, DUSK_REAL_INPUT_PLAIN_START="1"),
                               stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        try:
            pid = app.stdout.readline().strip().removeprefix("pid ")
            if not pid.isdigit():
                raise Failure("the app did not start on the Mac")
            clicks, deadline = 0, time.monotonic() + 60
            while time.monotonic() < deadline:
                log = self.remote(f"""log show --last 2m --style compact --predicate 'process == "tccd" AND """
                                  f"""eventMessage CONTAINS "msgID={pid}."' 2>/dev/null | grep AUTHREQ_""")
                asked = set(re.findall(r"AUTHREQ_(?:CTX|PROMPTING): msgID=([0-9.]+),.*service=kTCCServiceMicrophone", log))
                # authValue 1 is "not decided yet": the prompt is what decides it.
                answers = [value for msg, value in re.findall(r"AUTHREQ_RESULT: msgID=([0-9.]+), authValue=(\d+)", log)
                           if msg in asked and value != "1"]
                if answers:
                    if answers[-1] != "2":
                        raise Failure("the microphone is denied for this build: tccutil reset Microphone audio.dusk.studio")
                    return
                prompting = re.search(r"AUTHREQ_PROMPTING: msgID=[0-9.]+, service=kTCCServiceMicrophone,", log)
                if prompting and clicks < 3 and self.press_allow():
                    clicks += 1
                time.sleep(1)
            raise Failure("no microphone decision within 60 s; see the pictures")
        finally:
            app.terminate()
            app.wait(timeout=30)

    def press_allow(self):
        from PIL import Image
        shot = self.pictures.name("prompt")
        self.client.captureScreen(str(shot))
        with Image.open(shot) as image:
            if self.vnc.check_allow(image.convert("RGB"), *self.ALLOW):
                return False
        self.vnc.press_prompt(self.client, *self.ALLOW)
        return True

    def begin(self):
        self.client.mouseMove(960, 700)
        time.sleep(max(0, self.ready_at - time.monotonic()))

    def picture(self, name):
        self.client.captureScreen(str(self.pictures.name(name)))

    def at(self, x, y):
        self.client.mouseMove(x - 6, y - 4)
        time.sleep(0.05)
        self.client.mouseMove(x, y)
        self.position = (x, y)
        time.sleep(0.15)

    def move(self, dx, dy):
        self.position = (self.position[0] + dx, self.position[1] + dy)
        self.client.mouseMove(*self.position)

    def button(self, which, pressed):
        (self.client.mouseDown if pressed else self.client.mouseUp)(self.BUTTONS[which])
        if self.pictures.every_input and not pressed:
            self.picture(which)

    def wheel(self, steps):
        button = 4 if steps < 0 else 5
        for _ in range(abs(steps) * self.NOTCHES):
            self.client.mouseDown(button)
            self.client.mouseUp(button)
            time.sleep(0.01)
        time.sleep(0.4)

    def key(self, keysym, pressed):
        # Apple's server takes a letter's own case, whatever Shift does.
        if keysym == real_input.SHIFT_L:
            self.shifted = pressed
        name = self.NAMES.get(keysym) or (chr(keysym).upper() if self.shifted else chr(keysym))
        (self.client.keyDown if pressed else self.client.keyUp)(name)
        if self.pictures.every_input and not pressed:
            self.picture("key-" + name)

    def clip(self, text):
        if self.clipboard is None:
            self.clipboard = subprocess.run([*self.ssh, "pbpaste"], check=True, capture_output=True, timeout=20).stdout
        subprocess.run([*self.ssh, "pbcopy"], check=True, input=text.encode(), timeout=20)

    def close(self):
        if self.clipboard is not None:
            subprocess.run([*self.ssh, "pbcopy"], check=False, input=self.clipboard, timeout=20)
        if self.awake.isdigit():
            self.remote(f'[ "$(ps -p {self.awake} -o comm=)" = caffeinate ] && kill {self.awake}')
        self.client.disconnect()
        self.api.shutdown()


class WindowsGuest:
    """The win11 guest's own tablet and keyboard, through its QEMU monitor."""

    CODES = {0x20: "spc", 0xff0d: "ret", 0xff1b: "esc", 0xff09: "tab", 0xff52: "up", 0xff54: "down", 0xff51: "left",
             0xff53: "right", 0x2d: "minus", 0x2e: "dot", 0xffe1: "shift", 0xffe3: "ctrl", 0xffe9: "alt"}
    DOMAIN = os.environ.get("DUSK_REGRESS_WIN_VM", "win11")
    URI = "qemu:///system"
    KEY = os.environ.get("DUSK_REGRESS_WIN_KEY", str(Path.home() / ".ssh/dusk_winvm"))
    FOLDER = "C:\\Users\\marc\\dusk-real-input"

    def __init__(self, host, pictures):
        import libvirt
        import libvirt_qemu
        self.monitor, self.pictures = libvirt_qemu.qemuMonitorCommand, pictures
        self.guest = libvirt.open(self.URI).lookupByName(self.DOMAIN)
        self.ssh = ["ssh", "-i", self.KEY, "-o", "BatchMode=yes", "-o", "ConnectTimeout=15", host]
        self.size, self.position, self.clips = None, (0, 0), 0

    def prepare(self, launcher, env):
        pass

    def begin(self):
        self.size = self.picture("start")
        # Each start of the app has a launcher of its own, which counts from 0.
        self.clips = 0

    def send(self, *events):
        reply = self.monitor(self.guest, json.dumps(
            {"execute": "input-send-event", "arguments": {"events": list(events)}}), 0)
        if '"error"' in reply:
            raise Failure("QEMU refused an input event: " + reply.strip())

    def picture(self, name):
        from PIL import Image
        path = self.pictures.name(name)
        raw = path.with_suffix(".ppm")
        subprocess.run(["virsh", "-c", self.URI, "screenshot", self.DOMAIN, str(raw)],
                       check=True, capture_output=True, timeout=20)
        with Image.open(raw) as image:
            image.convert("RGB").save(path)
            size = image.size
        raw.unlink()
        return size

    def point(self, x, y):
        self.position = (x, y)
        self.send(*({"type": "abs", "data": {"axis": axis, "value": round(value * 32767 / extent)}}
                    for axis, value, extent in (("x", x, self.size[0]), ("y", y, self.size[1]))))

    def at(self, x, y):
        self.point(x - 6, y - 4)
        time.sleep(0.05)
        self.point(x, y)
        time.sleep(0.15)

    def move(self, dx, dy):
        self.point(self.position[0] + dx, self.position[1] + dy)

    def button(self, which, pressed):
        self.send({"type": "btn", "data": {"down": bool(pressed), "button": which}})
        if self.pictures.every_input and not pressed:
            self.picture(which)

    def wheel(self, steps):
        for _ in range(abs(steps)):
            for down in (True, False):
                self.send({"type": "btn", "data": {"down": down, "button": "wheel-up" if steps < 0 else "wheel-down"}})
            time.sleep(0.05)

    def key(self, keysym, pressed):
        code = self.CODES.get(keysym) or chr(keysym)
        self.send({"type": "key", "data": {"down": bool(pressed), "key": {"type": "qcode", "data": code}}})
        if self.pictures.every_input and not pressed:
            self.picture("key-" + code)

    def clip(self, text):
        """The guest's clipboard belongs to its desktop session, which ssh is not
        in, so real-input-run.ps1 puts the text there and says when it has. It
        notes in windows.log what held the clipboard."""
        self.clips += 1
        ask, answer = f"clip-{self.clips}.txt", f"clip-{self.clips}.done"
        data = base64.b64encode(text.encode()).decode()
        script = (f"[IO.File]::WriteAllBytes('{self.FOLDER}\\clip.new', [Convert]::FromBase64String('{data}')); "
                  f"Rename-Item '{self.FOLDER}\\clip.new' '{ask}'; "
                  f"for ($i = 0; $i -lt 100 -and -not (Test-Path '{self.FOLDER}\\{answer}'); $i++) {{ Start-Sleep -Milliseconds 100 }}; "
                  f"Test-Path '{self.FOLDER}\\{answer}'")
        done = subprocess.run([*self.ssh, script], capture_output=True, text=True, timeout=40)
        if "True" not in done.stdout:
            raise Failure("the guest did not take the clipboard text: " + (done.stdout + done.stderr).strip())

    def close(self):
        pass


SYSTEMS = {"mac": MacDesktop, "windows": WindowsGuest}


class Runner:
    def __init__(self, args):
        self.args = args
        self.work = Path(args.work).resolve()
        self.work.mkdir(parents=True, exist_ok=True)
        self.launcher = str(HERE / args.system / "real-input-app.sh")
        self.env = {"DUSK_REAL_INPUT_HOST": args.host, "DUSK_REAL_INPUT_APP": args.app,
                    "DUSK_REAL_INPUT_FIXTURES": args.fixtures, "DUSK_REAL_INPUT_KEY": WindowsGuest.KEY,
                    "DUSK_REAL_INPUT_GUEST_DIR": WindowsGuest.FOLDER}
        self.pictures = Pictures(args.pictures)
        self.pictures.begin(self.work)
        self.device = SYSTEMS[args.system](args.host, self.pictures)

    def run(self, name, cases):
        """One app start. Returns what the cases reported, and what else went wrong."""
        folder = self.work / name
        folder.mkdir()
        self.pictures.begin(folder)
        self.device.begin()
        trouble = ""
        try:
            status, _, output, _ = real_input.run_app(self.device, self.launcher, folder, self.args.system, cases, self.env)
        except Failure as error:
            status, output = -1, (folder / self.args.system / "app.out").read_text(errors="replace")
            trouble = str(error)
        done = gui_parts.Launch(cases, output, status, 0)
        if not trouble and not done.ended_well():
            trouble = f"the app ended with status {status}"
        elif not trouble and done.footer is None:
            trouble = "the app ended without its summary line"
        if trouble or done.failed() or done.missing():
            self.device.picture("end")
        for case, row in done.results.items():
            print(f"[{row['verdict']}] {case}: {row['detail'] or 'ok'} ({row['ms']} ms)", flush=True)
        if trouble:
            print(f"{name}: {trouble}", flush=True)
        return done, trouble

    def run_all(self, cases, skips):
        rows, unsteady, faults = {}, [], []
        self.device.prepare(self.launcher, self.env)
        for start in range(0, len(cases), self.args.group):
            names = cases[start:start + self.args.group]
            done, trouble = self.run(f"group{start // self.args.group + 1}", names)
            rows.update(done.results)
            # A case that fails in the middle leaves the driver without its next
            # line, which says nothing the case's own second try does not.
            if trouble and not done.missing() and (done.status != -1 or not done.failed()):
                faults.append(trouble)
        again = [case for case in cases if rows.get(case, {}).get("verdict", "FAIL") == "FAIL"]
        for case in again if len(again) <= RERUN_LIMIT else []:
            done, trouble = self.run("alone-" + case, [case])
            second = done.results.get(case)
            if second and second["verdict"] == "PASS" and not trouble:
                first = rows.get(case, {}).get("detail", "no verdict")
                rows[case] = second
                unsteady.append(f"{case} (first: {first})")
            elif second:
                rows[case] = dict(second, verdict="FAIL", detail=trouble) if second["verdict"] == "PASS" else second
        for case in cases:
            row = rows.get(case, {"verdict": "FAIL", "detail": "no verdict", "ms": 0})
            rows[case] = row
            if row["verdict"] == "FAIL":
                faults.append(f"{case}: {row['detail']}")
            elif row["verdict"] == "SKIP" and row["detail"] != skips.get(case):
                faults.append(f"{case} skipped, which {self.args.system} must not: {row['detail']}")
            elif row["verdict"] == "PASS" and case in skips:
                faults.append(f"{case} passed, so its skip has to leave tools/gui-case-skips.tsv")
        with (self.work / "results.tsv").open("w", encoding="utf-8") as out:
            for case in cases:
                out.write(f"{case}\t{rows[case]['verdict']}\t{rows[case]['ms']}\t{rows[case]['detail']}\n")
        counts = [sum(rows[case]["verdict"] == verdict for case in cases) for verdict in ("PASS", "FAIL", "SKIP")]
        print("real input, {}: {} pass, {} fail, {} skip{}".format(
            self.args.system, *counts, "; unsteady: " + ", ".join(unsteady) if unsteady else ""), flush=True)
        for fault in faults:
            print("FAIL " + fault, flush=True)
        return 1 if faults else 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("system", choices=sorted(SYSTEMS))
    parser.add_argument("work")
    parser.add_argument("--app", required=True, help="the app on that machine")
    parser.add_argument("--fixtures", required=True, help="fixture folders there, joined the way that system joins paths")
    parser.add_argument("--host", required=True, help="user@host for ssh")
    parser.add_argument("--group", type=int, default=8, help="cases to one app start")
    parser.add_argument("--pictures", action="store_true", help="a picture after every press and key")
    parser.add_argument("--microphone-only", action="store_true",
                        help="only answer the microphone prompt a new build raises on the Mac, and run no case")
    parser.add_argument("case", nargs="*")
    args = parser.parse_args(argv)
    needing = [case for case, reason in gui_parts.read_skips("windows").items() if reason == NEEDS_DRIVER]
    cases = args.case or needing
    if not cases and not args.microphone_only:
        raise Failure("no case to run")
    # The app's own machine has a display; nothing here opens a window on this one.
    os.environ["DISPLAY"] = "none"
    os.environ.pop("WAYLAND_DISPLAY", None)
    runner = Runner(args)
    try:
        if args.microphone_only:
            runner.device.prepare(runner.launcher, runner.env)
            print("the app may use the microphone")
            return 0
        return runner.run_all(cases, gui_parts.read_skips(args.system + "-real-input"))
    finally:
        runner.device.close()


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (Failure, OSError, subprocess.SubprocessError) as failure:
        print("FAIL real input: " + str(failure), flush=True)
        sys.exit(1)
