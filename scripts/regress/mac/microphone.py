"""Run over SSH. The app and permission helper are both children of this process."""

from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import select
import signal
import subprocess
import sys
import tempfile
import time

stopping = False


def stop(number, frame):
    # Let any in-flight Popen acquire the child before unwinding its scope.
    global stopping
    stopping = True


@contextmanager
def child(command, **options):
    if stopping:
        sys.exit("The validation session ended")
    process = subprocess.Popen(command, stdin=subprocess.DEVNULL, **options)
    try:
        yield process
    finally:
        process.kill()
        process.wait(timeout=3)


def check(app, handler, start, actions):
    deadline = time.monotonic() + 60
    predicate = f'process == "tccd" AND eventMessage CONTAINS "msgID={app.pid}."'
    while time.monotonic() < deadline:
        if stopping or app.poll() is not None or handler.poll() is not None:
            sys.exit("The validation session stopped before the microphone decision")
        if '"action":"watching"' not in actions.read_text():
            time.sleep(0.2)
            continue
        log = subprocess.run(["log", "show", "--start", start, "--style", "compact", "--predicate", predicate],
                             check=True, stdout=subprocess.PIPE, text=True, timeout=5).stdout
        if stopping or app.poll() is not None or handler.poll() is not None:
            sys.exit("The app or permission helper stopped before the microphone decision")
        asked = set(re.findall(r"AUTHREQ_(?:CTX|PROMPTING): msgID=([0-9.]+),.*service=kTCCServiceMicrophone", log))
        # authValue 1 means the prompt is still open.
        answers = [value for msg, value in re.findall(r"AUTHREQ_RESULT: msgID=([0-9.]+), authValue=(\d+)", log)
                   if msg in asked and value != "1"]
        if answers:
            if answers[-1] != "2":
                sys.exit("The microphone is denied for this build")
            print(json.dumps({"pid": app.pid, "microphone": "allowed"}))
            return
        time.sleep(1)
    sys.exit("No microphone decision within 60 s")


def report_actions(actions):
    watching = False
    for line in actions:
        print("[mac-permission] " + line.rstrip(), file=sys.stderr, flush=True)
        watching |= '"action":"watching"' in line
    return watching


def run_cases(app, handler, actions):
    active = False
    started = contact = time.monotonic()
    while app.poll() is None:
        if stopping or time.monotonic() - contact > 20:
            sys.exit("Lost contact with the driver")
        if select.select([sys.stdin], [], [], 0.1)[0]:
            if not sys.stdin.readline():
                sys.exit("The driver disconnected")
            contact = time.monotonic()
        if app.poll() is not None:
            break
        if handler.poll() is not None:
            sys.exit("The permission helper stopped during the cases")
        watching = report_actions(actions)
        if not active:
            if time.monotonic() - started > 90:
                sys.exit("The app did not start within 90 s")
            if watching:
                # Opening the bundle can start a second instance.
                activate = ('ObjC.import("AppKit"); '
                            f'const app = $.NSRunningApplication.runningApplicationWithProcessIdentifier({app.pid}); '
                            'if (!app.isActive && !app.activateWithOptions($.NSApplicationActivateIgnoringOtherApps)) '
                            'throw new Error("The app did not come to the front")')
                subprocess.run(["osascript", "-l", "JavaScript", "-e", activate], check=True, timeout=5)
                active = True
    if not active:
        sys.exit("The app stopped before the permission helper was ready")
    sys.exit(app.returncode)


def run(work, request):
    binary = (Path(request["app"]) / "Contents/MacOS/DuskStudio").resolve(strict=True)
    home = work / "home"
    config = home / ".config/Dusk Studio"
    for directory in (config, work / "music", work / "tmp", work / "runtime"):
        directory.mkdir(mode=0o700, parents=True)
    (config / "app-config.properties").write_text("scan_plugins_on_startup=0\n")
    profile = dict(os.environ, HOME=str(home), TMPDIR=str(work / "tmp"), XDG_CONFIG_HOME=str(home / ".config"),
                   XDG_DATA_HOME=str(home / ".local/share"), XDG_CACHE_HOME=str(home / ".cache"),
                   XDG_STATE_HOME=str(home / ".local/state"), XDG_RUNTIME_DIR=str(work / "runtime"),
                   DUSKSTUDIO_CONFIG_DIR=str(config), DUSKSTUDIO_MUSIC_DIR=str(work / "music"))
    hands_on = "cases" in request
    if hands_on:
        fixtures = ":".join(str(Path(path).resolve()) for path in request["fixtures"].split(":"))
        profile.update(DUSKSTUDIO_REAL_INPUT_DRIVER="mac", DUSKSTUDIO_RUN_SCENARIOS=request["cases"],
                       DUSKSTUDIO_FIXTURE_DIR=fixtures)
    else:
        profile["DUSKSTUDIO_SKIP_STARTUP_DIALOG"] = "1"
    launcher, script, pid = work / "own-app", work / "allow-prompts.js", work / "pid"
    script.write_text(request["prompts"])
    subprocess.run(["clang", "-O1", "-x", "c", "-", "-o", launcher], input=request["launcher"],
                   text=True, check=True, timeout=10)
    start = time.strftime("%Y-%m-%d %H:%M:%S")
    stream = None if hands_on else subprocess.DEVNULL
    with child([launcher, binary], env=profile, stdout=stream, stderr=stream) as app:
        pid.write_text(str(app.pid))
        actions = work / "prompts.log"
        with actions.open("w") as output, actions.open() as events:
            try:
                command = ["osascript", "-l", "JavaScript", script, pid, binary, "3600" if hands_on else "75"]
                with child(command, stdout=output, stderr=subprocess.STDOUT) as handler:
                    if hands_on:
                        run_cases(app, handler, events)
                    else:
                        check(app, handler, start, actions)
            finally:
                if hands_on:
                    report_actions(events)
                else:
                    print(actions.read_text(), end="", flush=True)


for interrupt in (signal.SIGHUP, signal.SIGINT, signal.SIGTERM):
    signal.signal(interrupt, stop)
with tempfile.TemporaryDirectory(prefix="dusk-mic.") as scratch:
    run(Path(scratch), json.loads(sys.stdin.readline()))
