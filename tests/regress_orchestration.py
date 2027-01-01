#!/usr/bin/env python3
import fcntl
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time


repo = Path(sys.argv[1]).resolve()


def wait_for(predicate, what="regression runner did not reach the expected state"):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.01)
    raise AssertionError(what)


# An exited process reads Z until its parent reaps it and X while that happens,
# and then its /proc entry goes; none of those is running.
def running(pid):
    try:
        return Path(f"/proc/{pid}/stat").read_text().split(") ", 1)[1][0] not in "ZX"
    except (FileNotFoundError, ProcessLookupError, IndexError):
        return False


# A shell starts a background job with SIGINT ignored, and bash cannot trap a signal
# that it inherits ignored, so the runners started here would never see a Ctrl-C.
signal.signal(signal.SIGINT, signal.default_int_handler)

with tempfile.TemporaryDirectory(prefix="dusk-regress-contract-") as scratch:
    root = Path(scratch)
    runner_tmp = root / "tmp"
    runner_tmp.mkdir()
    locks = root / "locks"
    child_environment = dict(os.environ, DUSK_REGRESS_RECORD_FILE=str(root / "results.tsv"),
                             TMPDIR=str(runner_tmp), DUSK_REGRESS_LOCK_DIR=str(locks))
    child_environment.pop("DUSK_REGRESS_REBUILD", None)
    select = runpy.run_path(str(repo / "scripts/regress/quick.py"))["select"]
    inventory = """  Test  #1: low shelf
  Test  #2: unrelated
  Test #13: regression-runner-contract
  Test #14: manual-coverage-contract
  Test #17: release-mechanics-contract
"""
    cases = [{"name": "low shelf", "source-location": {"filename": "/work/tests/channel_strip_eq.cpp"}}]
    assert list(select({"src/dsp/ChannelStrip.h"}, cases, inventory)) == ["1", "14"]
    assert list(select({"scripts/regress.sh", ".github/workflows/linux-build.yml"}, cases, inventory)) == ["13", "14", "17"]
    dry = dict(child_environment, DUSK_REGRESS_DRY_RUN="1")
    for args, expected in ((["quick", "--gui", "gui.aux_sources"], "gui=gui.aux_sources budget=900"),
                           (["quick", "--gui", "all"], "gui=all budget=3600"),
                           (["standard", "--gui", "gui:all"], "gui=all budget=3600"),
                           (["quick", "--gui", "gui.aux_sources, all"], "budget=3600"),
                           (["quick", "--gui", "tag:gui"], "budget=3600"),
                           (["release"], "GitHub's checks, then hands-on mac, windows, linux"),
                           (["release", "--no-scenarios"], None),
                           (["standard"], "engine=all"), (["standard", "--ctest", "one"], None),
                           (["quick", "--gui"], None), (["quick", "--clean"], None)):
        result = subprocess.run(["bash", str(repo / "scripts/regress.sh"), *args], env=dry,
                                capture_output=True, text=True, timeout=5)
        if expected is None:
            assert result.returncode != 0, args
        else:
            assert result.returncode == 0 and expected in result.stdout, (args, result.stderr)

    sandbox_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
bb_begin interrupted-scratch
env "${SANDBOX_ENV[@]}" python3 -c '
import os, pathlib, tempfile
scratch = pathlib.Path(tempfile.mkdtemp(prefix="duskstudio-scenario-"))
(scratch / "restore.json").write_text("{}")
os._exit(0)
'
bb_end 0
'''
    result = subprocess.run(["bash", "-c", sandbox_harness],
                            env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo),
                                     DUSK_REGRESS_SCENARIO_KEEP="0"),
                            capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert not any(runner_tmp.iterdir()), "interrupted scenario scratch escaped its sandbox"

    # The case sits on the first line of a listing longer than a pipe holds, so a
    # reader that stops at the match leaves the writer a closed pipe.
    listing_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
SCENARIOS_LIST_READ=1
SCENARIOS_LIST="$(printf 'gui.first_case\n'; head -c 300000 /dev/zero | tr '\0' 'x')"
scenarios_has_case gui.first_case
! scenarios_has_case gui.missing_case
'''
    result = subprocess.run(["bash", "-c", listing_harness],
                            env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo)),
                            capture_output=True, text=True, timeout=30)
    assert result.returncode == 0, ("a listed scenario was not found", result.returncode, result.stderr)

    signal_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
APP_BIN=/bin/true
xvfb_run() {
    printf '%s\n%s\n%s\n' "$BASHPID" "$dir" "$(readlink "$dir/runtime")" > "$SIGNAL_READY"
    if [[ -n "$SIGNAL_FINISH" ]]; then return "$SIGNAL_FINISH"; fi
    read -r _ < "$SIGNAL_GATE"
}
if [[ "$SIGNAL_CALLER" == substitution ]]; then
    output="$(sandboxed_app_run 60 list)"
else
    sandboxed_app_run 60 list &
    wait $!
fi
'''
    for caller, finish in ((caller, finish) for caller in ("substitution", "background") for finish in ("", "0", "42")):
        ready = root / f"signal-{caller}-{finish}.ready"
        gate = root / f"signal-{caller}-{finish}.gate"
        os.mkfifo(gate)
        with os.fdopen(os.open(gate, os.O_RDWR), "w"):
            launched = subprocess.Popen(
                ["bash", "-c", signal_harness], start_new_session=True,
                env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo),
                         SIGNAL_CALLER=caller, SIGNAL_READY=str(ready), SIGNAL_GATE=str(gate), SIGNAL_FINISH=finish,
                         DUSK_REGRESS_SCENARIO_KEEP="0"),
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            paths = []
            try:
                wait_for(lambda: ready.exists() and len(ready.read_text().splitlines()) == 3)
                pid, *paths = ready.read_text().splitlines()
                if not finish:
                    os.kill(int(pid), signal.SIGTERM)
                stdout, stderr = launched.communicate(timeout=10)
                assert launched.returncode == (int(finish) if finish else 143), (caller, finish, launched.returncode, stdout, stderr)
                assert not any(Path(path).exists() for path in paths), (caller, paths)
            finally:
                if launched.poll() is None:
                    os.killpg(launched.pid, signal.SIGKILL)
                launched.wait()
                for path in paths:
                    shutil.rmtree(path, ignore_errors=True)

    # The real xvfb_run, with an Xvfb that outlives its shell: setpriv is made
    # a pass-through, as on a host without it.
    fake_bin = root / "fake-xvfb-bin"
    fake_bin.mkdir()
    (fake_bin / "setpriv").write_text('#!/bin/bash\nshift 2\nexec "$@"\n')
    (fake_bin / "Xvfb").write_text(
        '#!/bin/bash\necho $$ >"$FAKE_XVFB_PID"\necho 99 >&3\nexec sleep 600 </dev/null >/dev/null 2>&1\n')
    fake_app = root / "fake-app"
    fake_app.write_text(
        '#!/bin/bash\nread -r -a timeout_stat </proc/$PPID/stat\n'
        'printf "%s\\n%s\\n" "${timeout_stat[3]}" "$XDG_RUNTIME_DIR" >"$SIGNAL_READY"\n'
        'read -r _ <"$SIGNAL_GATE"\n')
    for script in (fake_bin / "setpriv", fake_bin / "Xvfb", fake_app):
        script.chmod(0o755)
    xvfb_signal_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/xvfb.sh"
APP_BIN="$FAKE_APP"
sandboxed_app_run 60 list
'''
    ready = root / "xvfb-signal.ready"
    gate = root / "xvfb-signal.gate"
    xvfb_pid_file = root / "xvfb-signal.pid"
    os.mkfifo(gate)
    with os.fdopen(os.open(gate, os.O_RDWR), "w") as gate_writer:
        launched = subprocess.Popen(
            ["bash", "-c", xvfb_signal_harness], start_new_session=True,
            env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo), FAKE_APP=str(fake_app),
                     FAKE_XVFB_PID=str(xvfb_pid_file), SIGNAL_READY=str(ready), SIGNAL_GATE=str(gate),
                     PATH=f"{fake_bin}:{os.environ['PATH']}", DUSK_REGRESS_SCENARIO_KEEP="0"),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        xvfb_pid = None
        try:
            wait_for(lambda: ready.exists() and len(ready.read_text().splitlines()) == 2)
            shell_pid, runtime = ready.read_text().splitlines()
            xvfb_pid = int(xvfb_pid_file.read_text())
            os.kill(int(shell_pid), signal.SIGTERM)
            gate_writer.write("go\n")
            gate_writer.flush()
            stdout, stderr = launched.communicate(timeout=10)
            assert launched.returncode == 143, (launched.returncode, stdout, stderr)
            assert not Path(runtime).exists(), runtime
            left = sorted(path.name for path in runner_tmp.iterdir())
            assert not left, ("a signalled run left its Xvfb files", left)
            wait_for(lambda: not running(xvfb_pid), "a signalled run left its Xvfb running")
        finally:
            if launched.poll() is None:
                os.killpg(launched.pid, signal.SIGKILL)
            launched.wait()
            if xvfb_pid is not None and running(xvfb_pid):
                os.kill(xvfb_pid, signal.SIGKILL)
            for path in runner_tmp.iterdir():
                if path.is_dir():
                    shutil.rmtree(path, ignore_errors=True)
                else:
                    path.unlink()

    # The app binds $XDG_RUNTIME_DIR/dusk-studio/instance-<16 hex>.sock, so a
    # launch gets its single-instance slot only while that fits sun_path.
    long_tmp = runner_tmp / ("a-folder-name-long-enough-to-overrun-a-single-instance-socket-" + "x" * 32)
    long_tmp.mkdir()
    assert len(str(long_tmp)) >= 90, long_tmp
    bind_slot = root / "bind-slot.py"
    bind_slot.write_text(
        "import os, socket, stat\n"
        "runtime = os.environ['XDG_RUNTIME_DIR']\n"
        "print('runtime', runtime, oct(stat.S_IMODE(os.stat(runtime).st_mode)))\n"
        "os.mkdir(os.path.join(runtime, 'dusk-studio'), 0o700)\n"
        "with socket.socket(socket.AF_UNIX) as slot:\n"
        "    slot.bind(os.path.join(runtime, 'dusk-studio', 'instance-0123456789abcdef.sock'))\n"
        "print('bound')\n")
    sandbox_slot_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
bb_begin long-tmpdir-slot
printf 'first %s\n' "$(readlink "$BB_SDIR/runtime")"
sandbox_env "$BB_SDIR"
env "${SANDBOX_ENV[@]}" python3 -I "$DUSK_REGRESS_TEST_BIND"
bb_end 0
'''
    # A runtime base short in characters and long in bytes: 59 characters and
    # 89 bytes with the helper's dusk-rt.XXXXXX.
    wide_runtime = Path(tempfile.mkdtemp(prefix="d" + "\u00e9" * 30, dir="/tmp"))
    pipewire_stub = Path(tempfile.mkdtemp(prefix="dusk-pw-stub.", dir="/tmp"))
    pipewire_socket = socket.socket(socket.AF_UNIX)
    pipewire_socket.bind(str(pipewire_stub / "pipewire-0"))
    gnome_slot_harness = r'''
set -uo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/gnome-session.sh"
gnome_session_setup long-tmpdir-gnome
printf 'first %s\n' "$GNOME_RT"
XDG_RUNTIME_DIR="$GNOME_RT" python3 -I "$DUSK_REGRESS_TEST_BIND" || exit 1
'''
    try:
        # The second case is a session whose own runtime dir is too long to use.
        for runtime_base in (os.environ.get("XDG_RUNTIME_DIR"), str(long_tmp), str(wide_runtime)):
            for name, harness in (("sandbox_env", sandbox_slot_harness), ("gnome-session.sh", gnome_slot_harness)):
                environment = dict(child_environment, TMPDIR=str(long_tmp), DUSK_REGRESS_TEST_ROOT=str(repo),
                                   DUSK_REGRESS_TEST_BIND=str(bind_slot), DUSK_REGRESS_SCENARIO_KEEP="0",
                                   DUSK_REGRESS_PIPEWIRE_DIR=str(pipewire_stub), LC_ALL="C.UTF-8")
                if runtime_base is None:
                    environment.pop("XDG_RUNTIME_DIR", None)
                else:
                    environment["XDG_RUNTIME_DIR"] = runtime_base
                result = subprocess.run(["bash", "-c", harness], env=environment,
                                        capture_output=True, text=True, timeout=20)
                where = (name, runtime_base, result.stdout, result.stderr)
                assert result.returncode == 0, where
                first = result.stdout.split("first ", 1)[1].split("\n", 1)[0]
                runtime, mode = result.stdout.split("runtime ", 1)[1].split("\n", 1)[0].rsplit(" ", 1)
                assert runtime == first, where
                assert len(os.fsencode(runtime) + b"/dusk-studio/instance-0123456789abcdef.sock") < 108, where
                assert mode == "0o700", where
                assert "bound" in result.stdout, where
                assert not runtime.startswith("/var/tmp"), where
                assert not Path(runtime).exists(), ("runtime dir outlived the leg",) + where
                assert not any(long_tmp.iterdir()), ("scratch outlived the leg",) + where
        interrupted_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
trap 'bb_end 0 >/dev/null 2>&1 || true; regress_run_exit_hooks' EXIT
bb_begin interrupted-slot
printf 'first %s\n' "$(readlink "$BB_SDIR/runtime")"
kill -INT $$
sleep 5
'''
        result = subprocess.run(["bash", "-c", interrupted_harness],
                                env=dict(child_environment, TMPDIR=str(long_tmp), DUSK_REGRESS_TEST_ROOT=str(repo),
                                         DUSK_REGRESS_SCENARIO_KEEP="0"),
                                capture_output=True, text=True, timeout=20)
        runtime = result.stdout.split("first ", 1)[1].split("\n", 1)[0]
        assert runtime and not Path(runtime).exists(), ("an interrupted leg left its runtime dir", result)
        assert not any(long_tmp.iterdir()), ("an interrupted leg left its scratch", result)
        embed_probe = ("import importlib.util, sys\n"
                       "spec = importlib.util.spec_from_file_location('embed', sys.argv[1])\n"
                       "embed = importlib.util.module_from_spec(spec)\n"
                       "spec.loader.exec_module(embed)\n"
                       "made = embed.runtime_dir()\n"
                       "made.rmdir()\n"
                       "sys.stdout.buffer.write(bytes(made))\n")
        result = subprocess.run([sys.executable, "-c", embed_probe, str(repo / "scripts/regress/native-wayland-embedding.py")],
                                env=dict(child_environment, XDG_RUNTIME_DIR=str(wide_runtime), LC_ALL="C.UTF-8"),
                                capture_output=True, timeout=20)
        assert result.returncode == 0 and len(result.stdout) <= 64, \
            ("the embedding probe's runtime dir is over 64 bytes", result)
    finally:
        pipewire_socket.close()
        shutil.rmtree(pipewire_stub)
        shutil.rmtree(wide_runtime)
    long_tmp.rmdir()

    scripts = root / "scripts"
    runners = scripts / "regress"
    runners.mkdir(parents=True)
    shutil.copyfile(repo / "scripts/regress.sh", scripts / "regress.sh")
    logs_root = root / "stub-runners"
    logs_runners = logs_root / "scripts/regress"
    logs_runners.mkdir(parents=True)
    shutil.copyfile(repo / "scripts/regress.sh", logs_root / "scripts/regress.sh")
    for runner, platform in (("linux", "linux"), ("mac", "mac"), ("windows-source", "windows"),
                             ("windows", "windows"), ("windows-hands-on", "windows"), ("github-checks", "github")):
        (logs_runners / f"{runner}.sh").write_text(
            "#!/usr/bin/env bash\n"
            f'status="${{REGRESS_TEST_{platform.upper()}:-PASS}}"\n'
            'printf "args:%s\\n" "$*"\n'
            f'echo {runner} >>"{logs_root}/order"\n'
            '[[ "$status" != INT ]] || exit 130\n'
            'if [[ "$status" == SLEEP ]]; then\n'
            '    sleep 3600 &\n'
            '    child=$!\n'
            f'    trap \'kill $child; echo $$ >"{logs_root}/{runner}.term"; exit 143\' TERM\n'
            f'    echo $$ >"{logs_root}/{runner}.sleeping"\n'
            '    wait "$child"\n'
            'fi\n'
            f'[[ -z "${{DUSK_REGRESS_RECORD_FILE:-}}" ]] || printf "{platform}\\t%s\\tstub\\t0\\t\\n" "$status" >>"$DUSK_REGRESS_RECORD_FILE"\n'
            '[[ "$status" == PASS ]]\n'
        )
    clean_trace = logs_root / "clean.args"
    (logs_runners / "clean.sh").write_text(
        "#!/usr/bin/env bash\n"
        f"printf '%s\\n' \"$@\" >'{clean_trace}'\n"
        'status="${REGRESS_TEST_CLEAN:-PASS}"\n'
        '[[ -z "${DUSK_REGRESS_RECORD_FILE:-}" ]] || printf "mac\\t%s\\tclean\\t0\\t\\n" "$status" >>"$DUSK_REGRESS_RECORD_FILE"\n'
        '[[ "$status" == PASS ]]\n'
    )
    logs_tmp = logs_root / "tmp"
    logs_tmp.mkdir()
    def regress(*arguments, **statuses):
        clean_trace.unlink(missing_ok=True)
        environment = dict(child_environment, TMPDIR=str(logs_tmp), **statuses)
        environment.pop("DUSK_REGRESS_RECORD_FILE")
        result = subprocess.run(["/bin/bash", str(logs_root / "scripts/regress.sh"), *arguments],
                                env=environment, capture_output=True, text=True, timeout=20)
        cleaned = clean_trace.read_text().splitlines() if clean_trace.exists() else None
        return result, cleaned

    def order_of(*arguments, **statuses):
        (logs_root / "order").unlink(missing_ok=True)
        result, cleaned = regress(*arguments, **statuses)
        assert cleaned is None, (arguments, cleaned)
        order = logs_root / "order"
        return result, order.read_text().split() if order.exists() else []

    # A push is checked on this box alone; GitHub does the rest.
    result, order = order_of("prepush", "--gui", "gui.window_keys")
    assert result.returncode == 0 and order == ["linux"], (result.stdout, result.stderr, order)
    assert "args:quick --gui gui.window_keys" in result.stdout, result.stdout
    result, order = order_of("prepush", REGRESS_TEST_LINUX="FAIL")
    assert result.returncode == 1, result.stdout
    for system, runner, given in (("linux", "linux", "args:hands-on --release-checks"),
                                  ("mac", "mac", "args:--hands-on --release-checks"),
                                  ("windows", "windows-hands-on", "args:--release-checks")):
        result, order = order_of("hands-on", system, "--release-checks")
        assert result.returncode == 0 and order == [runner] and given in result.stdout, (system, result.stdout, order)
    for arguments in (["hands-on"], ["hands-on", "all"], ["hands-on", "--host", "u@h"]):
        result, order = order_of(*arguments)
        assert result.returncode == 2 and not order, (arguments, result.stdout, result.stderr)

    # A release: GitHub first, then one system after another, and nothing goes on
    # after a failure.
    result, order = order_of("release")
    assert result.returncode == 0 and "regress release: OK" in result.stdout, (result.stdout, result.stderr)
    assert order == ["github-checks", "mac", "windows-hands-on", "linux"], order
    assert "args:hands-on --release-checks --wait-for-guest" in result.stdout, result.stdout
    result, order = order_of("release", REGRESS_TEST_GITHUB="FAIL")
    assert result.returncode == 1 and order == ["github-checks"], (result.stdout, order)
    assert result.stdout.count("something before it failed") == 3, result.stdout
    result, order = order_of("release", REGRESS_TEST_WINDOWS="FAIL")
    assert result.returncode == 1 and order == ["github-checks", "mac", "windows-hands-on"], (result.stdout, order)
    result, order = order_of("release", REGRESS_TEST_MAC="INT")
    assert result.returncode == 130 and order == ["github-checks", "mac"], (result.stdout, order)
    result, order = order_of("release", "--clean")
    assert result.returncode == 2 and not order, (result.stdout, result.stderr)

    for arguments, host in ((["mac", "--clean", "--host", "u@h"], ["mac", "--host", "u@h"]),
                            (["windows-source", "--clean"], ["windows"]),
                            (["clean", "windows"], ["windows"])):
        result, cleaned = regress(*arguments)
        assert result.returncode == 0, (arguments, result.stdout, result.stderr)
        assert cleaned == host, (arguments, cleaned)
        assert "--clean" not in result.stdout, ("--clean reached a platform runner", result.stdout)
    result, cleaned = regress("mac", "--clean", REGRESS_TEST_MAC="FAIL")
    assert result.returncode == 1 and cleaned == ["mac"], (result.returncode, cleaned)
    result, cleaned = regress("mac", "--clean", REGRESS_TEST_MAC="INT")
    assert result.returncode == 130 and cleaned is None, ("an interrupted run was cleaned", result.returncode, cleaned)
    result, cleaned = regress("mac", REGRESS_TEST_MAC="PASS")
    assert result.returncode == 0 and cleaned is None, cleaned
    result, cleaned = regress("linux", "--clean")
    assert result.returncode == 2 and cleaned is None, (result.returncode, result.stderr)
    result, cleaned = regress("all", "--clean", REGRESS_TEST_MAC="INT")
    assert result.returncode == 130 and cleaned is None, ("an interrupted all --clean cleaned", result.stdout)
    assert result.stdout.count("args:") == 2 and "stopped in mac" in result.stdout, \
        ("all ran on after an interrupt", result.stdout)
    result, cleaned = regress("all", "--clean")
    assert result.returncode == 0 and cleaned == ["all"], (result.stdout, cleaned)

    # A TERM to regress.sh alone reaches the runner it waits for, nothing is
    # cleaned and no other system starts.
    term_environment = dict(child_environment, TMPDIR=str(logs_tmp), REGRESS_TEST_MAC="SLEEP")
    term_environment.pop("DUSK_REGRESS_RECORD_FILE")
    sleeping, ended = logs_root / "mac.sleeping", logs_root / "mac.term"
    for arguments, started in ((["mac", "--clean"], ["mac"]), (["release"], ["github-checks", "mac"])):
        for trace in (clean_trace, sleeping, ended, logs_root / "order"):
            trace.unlink(missing_ok=True)
        wrapper = subprocess.Popen(["/bin/bash", str(logs_root / "scripts/regress.sh"), *arguments],
                                   env=term_environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, start_new_session=True)
        try:
            wait_for(lambda: sleeping.exists() and sleeping.read_text().strip())
            wrapper.send_signal(signal.SIGTERM)
            stdout, stderr = wrapper.communicate(timeout=10)
            assert wrapper.returncode == 143, (arguments, wrapper.returncode, stdout, stderr)
            assert ended.exists(), ("the TERM did not reach the runner", arguments)
            assert not clean_trace.exists(), ("a terminated run was cleaned", arguments)
            assert (logs_root / "order").read_text().split() == started, arguments
        finally:
            for pid, kill in ((wrapper.pid, os.killpg),
                              (int(sleeping.read_text()) if sleeping.exists() else None, os.kill)):
                if pid is not None and running(pid):
                    try:
                        kill(pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
            wrapper.wait()

    # Runners may take their locks at the same moment, and after a reboot the lock folder is not there yet: every one of them has to
    # get its lock, whichever makes the folder.
    taker = (
        'source "$1/scripts/regress/common.sh"\n'
        'until [[ -e "$2" ]]; do :; done\n'
        'regress_host_lock "$3" shared && echo locked\n')
    for round_ in range(5):
        race_dir = root / f"lock-race-{round_}" / "dusk-regress"
        go = root / f"lock-race-{round_}.go"
        takers = [subprocess.Popen(["bash", "-c", taker, "taker", str(repo), str(go), host],
                                   env=dict(child_environment, DUSK_REGRESS_LOCK_DIR=str(race_dir)),
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                  for host in ("mac", "windows", "mac", "windows", "mac", "windows")]
        go.touch()
        outcomes = [taker_process.communicate(timeout=20) for taker_process in takers]
        assert all(out.strip() == "locked" for out, _ in outcomes), ("a lock taker lost the race", outcomes)
        assert oct(race_dir.stat().st_mode & 0o777) == "0o700", oct(race_dir.stat().st_mode)
    for name, make in (("open-mode", lambda d: d.mkdir(mode=0o755)),
                       ("a-link", lambda d: d.symlink_to(root / "lock-race-0" / "dusk-regress"))):
        bad = root / f"lock-bad-{name}" / "dusk-regress"
        bad.parent.mkdir()
        make(bad)
        result = subprocess.run(["bash", "-c", 'source "$1/scripts/regress/common.sh"; regress_host_lock mac shared',
                                 "taker", str(repo)], env=dict(child_environment, DUSK_REGRESS_LOCK_DIR=str(bad)),
                                capture_output=True, text=True, timeout=10)
        assert result.returncode != 0 and "not a private folder" in result.stderr, (name, result)

    def lock_is_held(host):
        with open(locks / f"{host}.lock", "a") as probe:
            try:
                fcntl.flock(probe, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                return True
            fcntl.flock(probe, fcntl.LOCK_UN)
            return False

    shutil.copyfile(repo / "scripts/regress/mac.sh", runners / "mac.sh")
    shutil.copyfile(repo / "scripts/regress/common.sh", runners / "common.sh")
    shutil.copyfile(repo / "scripts/regress/real-input-host.sh", runners / "real-input-host.sh")
    (root / "DONOR_REV").write_text("0" * 40 + "\n")
    (root / "DAF_REV").write_text("2" * 40 + "\n")
    (root / "RUST_TOOLCHAIN").write_text("1.87.0\n")
    mocks = root / "bin"
    mocks.mkdir()
    remote_home = root / "remote"
    remote_home.mkdir()

    def stub_rustup(home):
        rustup = home / ".cargo/bin/rustup"
        rustup.parent.mkdir(parents=True)
        rustup.write_text("#!/bin/sh\necho 'rustc 1.87.0 (17067e9ac 2025-05-09)'\n")
        rustup.chmod(0o755)

    stub_rustup(remote_home)
    mock_scripts = {
        "git": "#!/bin/bash\nif [[ $1 == show ]]; then cat \"${2#*:}\"; else echo 0123456789abcdef; fi\n",
        "ssh": "#!/usr/bin/python3\nimport subprocess, sys, time\n"
               "if ' dusk-cancel ' in sys.argv[-1]: time.sleep(0.1)\n"
               "launcher = \"import os, sys\\nif os.fork(): os._exit(0)\\n"
               "os.setsid()\\nos.execv('/bin/bash', ['bash', '-c', sys.argv[1]])\"\n"
               "p = subprocess.Popen([sys.executable, '-c', launcher, sys.argv[-1]], "
               "stdout=subprocess.PIPE, stderr=subprocess.PIPE)\n"
               "out, err = p.communicate()\n"
               "sys.stdout.buffer.write(out)\nsys.stderr.buffer.write(err)\nsys.exit(p.returncode)\n",
        "bash": "#!/bin/bash\n"
                "if [[ $1 != -s ]]; then exec /bin/bash \"$@\"; fi\n"
                "sleep 60 &\n"
                f"echo $! > '{root}/remote-child'\n"
                "wait\n",
    }
    for name, contents in mock_scripts.items():
        path = mocks / name
        path.write_text(contents)
        path.chmod(0o755)
    environment = dict(child_environment, HOME=str(remote_home),
                       PATH=f"{mocks}:{os.environ['PATH']}")
    process = subprocess.Popen(
        ["/bin/bash", str(scripts / "regress.sh"), "mac"], env=environment,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        start_new_session=True,
    )
    remote_pid = None
    try:
        marker = root / "remote-child"
        wait_for(lambda: marker.exists() and marker.read_text().strip())
        remote_pid = int(marker.read_text())
        # SSH disconnects leave this separate remote group alive.
        assert os.getpgid(remote_pid) != process.pid
        assert lock_is_held("mac"), "a running mac leg does not hold the mac host lock"
        refused = subprocess.run(["/bin/bash", str(repo / "scripts/regress/clean.sh"), "mac"],
                                 env=environment, capture_output=True, text=True, timeout=10)
        assert refused.returncode == 1 and "a run on this box is using the mac host" in refused.stdout, \
            ("a clean ran beside a live mac run", refused.stdout, refused.stderr)
        # Ctrl-C reaches the whole foreground group.
        os.killpg(process.pid, signal.SIGINT)
        stdout, stderr = process.communicate(timeout=20)
        assert process.returncode == 130, (process.returncode, stdout, stderr)
        assert "not acknowledged" not in stdout + stderr, (stdout, stderr)
        wait_for(lambda: not running(remote_pid), "the remote run outlived the cancellation the runner waited for")
    finally:
        for pid in (remote_pid, process.pid):
            if pid is not None and running(pid):
                try:
                    os.killpg(os.getpgid(pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
        process.wait()

    # The leg's own part: gui_parts.py is covered by tests/gui_parts.py.
    cache = root / "cache" / "gui-case-ms.tsv"
    launcher = root / "gui-launch.sh"
    launcher.write_text(r'''#!/usr/bin/env bash
set -eu
names="$(sed 's/^gui://' "$1")"
marker="${DUSK_REGRESS_TEST_CACHE%/*}"
mkdir -p "$marker"
[[ "$DUSK_REGRESS_APP" == /the/app && "$DUSK_REGRESS_FIXTURE_ROOTS" == /the/fixtures && "$3" == 5 ]] || exit 9
printf '[RUN] %s\n' "$names" >"$2"
case "$names" in
    gui.first|gui.second) sleep 0.1; touch "$marker/$names" ;;
    gui.timed) [[ -f "$marker/gui.first" && -f "$marker/gui.second" ]] || exit 1 ;;
    *) exit 1 ;;
esac
printf '[PASS] %s (7 ms)\n=== scenarios: 1 pass, 0 fail, 0 skip ===\n' "$names" >>"$2"
''')
    environment = dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo),
                       DUSK_REGRESS_TEST_CACHE=str(cache), DUSK_REGRESS_TEST_LAUNCHER=str(launcher))
    harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
GUI_TIMES_FILE="$DUSK_REGRESS_TEST_CACHE"
GUI_LAUNCH=(bash "$DUSK_REGRESS_TEST_LAUNCHER")
DUSK_REGRESS_GUI_SHARDS=2
APP_BIN=/the/app
SCENARIO_FIXTURE_ROOTS=/the/fixtures
scenarios_list() { printf 'gui.first\ngui.timed [gui,renderer-budget]\ngui.second\n'; }
scenarios_gui_sharded_leg scenarios-gui 5
scenarios_list() { printf 'device.list_all\n'; }
scenarios_gui_sharded_leg scenarios-none 5
regress_summary 'GUI schedule'
'''
    result = subprocess.run(["bash", "-c", harness], env=environment,
                            capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert "=== scenarios: 3 pass, 0 fail, 0 skip ===" in result.stdout, result.stdout
    assert re.search(r"^PASS +scenarios-gui ", result.stdout, re.M), result.stdout
    assert re.search(r"^SKIP +scenarios-none .*gui scenarios not in this binary", result.stdout, re.M), result.stdout
    assert sorted(cache.read_text().splitlines()) == ["gui.first\t7", "gui.second\t7", "gui.timed\t7"], \
        "fresh timing cache is missing a case"

    configured_source = remote_home / "source $literal; dedicated"
    configured_daf = remote_home / "DAF $literal; dedicated"
    configured_helper = remote_home / "configure $literal; dedicated"
    app_build = configured_source / "app build"
    test_build = configured_source / "test build"
    trace = root / "configured-trace.jsonl"
    configured_source.mkdir()
    configured_daf.mkdir()
    for build in (app_build, test_build):
        (build / "_deps/dusk-plugins/.git").mkdir(parents=True)
        (build / "CMakeCache.txt").write_text("DUSK_PLUGINS_PATH:PATH=\n")
    fake_app = app_build / "DuskStudio_artefacts/Release/DuskStudio.app/Contents/MacOS/DuskStudio"
    fake_app.parent.mkdir(parents=True)
    recorder = '''#!/usr/bin/python3
import json,os,pathlib,sys
with open(os.environ['REGRESS_TEST_TRACE'],'a') as out:
    out.write(json.dumps({'command':pathlib.Path(sys.argv[0]).name,'args':sys.argv[1:],
                          'cwd':os.getcwd(),'fixtures':os.environ.get('DUSKSTUDIO_FIXTURE_DIR'),
                          'tmpdir':os.environ.get('TMPDIR')})+'\\n')
if 'REGRESS_TEST_STEAL_CLAIM' in os.environ and pathlib.Path(sys.argv[0]).name == 'cmake':
    for claim in pathlib.Path(os.environ['HOME'], '.cache/dusk-regress').glob('source-claim-*'):
        claim.write_text(os.environ['REGRESS_TEST_STEAL_CLAIM'])
if pathlib.Path(sys.argv[0]).name == 'cmake' and sys.argv[1:2] == ['--build']:
    if 'dusk-studio-tests' in sys.argv:
        (pathlib.Path(sys.argv[2]) / 'dusk-studio-multi-bus-clap-fixture.clap').touch()
    lines = int(os.environ.get('REGRESS_TEST_BUILD_LINES', 0))
    for line in range(lines): print(f'[{line + 1}/{lines}] Building CXX object')
if os.environ.get('REGRESS_TEST_HOLD') and pathlib.Path(sys.argv[0]).name == 'cmake':
    import time
    deadline = time.monotonic() + 120
    while not os.path.exists(os.environ['REGRESS_TEST_HOLD']):
        if time.monotonic() > deadline:
            sys.exit('the test never let the held build go on')
        time.sleep(0.05)
'''
    git_mock = recorder + '''
args=sys.argv[1:]
cwd=os.getcwd()
if args[:1]==['-C']:
    cwd=args[1]
    args=args[2:]
if args[:1]==['pull']:
    sys.exit('Dedicated validation must not pull a developer dependency')
if args[:1]==['checkout'] and '--detach' in args and os.environ.get('REGRESS_TEST_RESTORE_FAIL'):
    sys.exit('error: pathspec did not match')
if args[:2]==['status','--porcelain'] and len(args)==2 and os.environ.get('REGRESS_TEST_DIRTY'): print(' M file')
elif args[:1]==['status'] and cwd==os.environ['REGRESS_TEST_DAF_ROOT']:
    if os.environ.get('REGRESS_TEST_DAF_DIRTY'): print(' M file')
elif args[:1]==['status'] and cwd==os.environ.get('REGRESS_TEST_DIRTY_DONOR'):
    print(' M plugins/shared-daf/dsp/FourKEQDSP.hpp')
elif args[:1]==['show']:
    commit, name=args[1].split(':')
    assert commit==os.environ.get('REGRESS_TEST_REPORT_SHA','1'*40)
    print(pathlib.Path(name).read_text().strip())
elif args[:1]==['config']:
    print(os.environ['REGRESS_TEST_MARKER'])
elif args[:1]==['rev-parse']:
    if '--abbrev-ref' in args: print('HEAD')
    elif cwd==os.environ['REGRESS_TEST_DAF_ROOT']: print(os.environ['REGRESS_TEST_DAF_HEAD'])
    elif cwd.endswith('/_deps/dusk-plugins'): print(('3' if cwd==os.environ.get('REGRESS_TEST_OLD_DONOR') else '0')*40)
    elif args[-1].endswith('^{tree}'): print('1'*40)
    elif cwd==os.environ.get('REGRESS_TEST_WRONG_CHECKOUT'): print('4'*40)
    else: print(os.environ.get('REGRESS_TEST_REPORT_SHA','1'*40))
'''
    for name, contents in {
        "git": git_mock,
        "bash": '#!/bin/bash\nexec /bin/bash "$@"\n',
        # An interrupted ssh leaves the far side running.
        "ssh": "#!/usr/bin/python3\nimport subprocess,sys\n"
               "p = subprocess.Popen(['/bin/bash','-c',sys.argv[-1]],start_new_session=True)\n"
               "try: sys.exit(p.wait())\nexcept KeyboardInterrupt: sys.exit(255)\n",
        "mktemp": '''#!/usr/bin/python3
import os,sys,tempfile
args=sys.argv[1:]
if '-t' not in args: os.execv('/usr/bin/mktemp',['mktemp']+args)
prefix=args[args.index('-t')+1]+'-'
if '-d' in args: print(tempfile.mkdtemp(prefix=prefix,dir=os.environ['REGRESS_TEST_TMP']))
else:
    fd,path=tempfile.mkstemp(prefix=prefix,dir=os.environ['REGRESS_TEST_TMP'])
    os.close(fd)
    print(path)
''',
        "cmake": recorder,
        "ctest": recorder,
        "otool": "#!/bin/bash\necho '    minos 11.0'\n",
        "sw_vers": "#!/bin/bash\necho 26.6.2\n",
    }.items():
        path = mocks / name
        path.write_text(contents)
        path.chmod(0o755)
    configured_helper.write_text(recorder)
    configured_helper.chmod(0o755)
    # What the runner starts from the checkout there: the configure step hands over to
    # the helper, and each suite says what gui_parts.py would.
    (configured_source / "scripts/regress/mac").mkdir(parents=True)
    (configured_source / "scripts/regress/mac/configure.sh").write_text('exec "$REGRESS_CONFIGURE" "$@"\n')
    (configured_source / "scripts/regress/mac/suite").write_text(recorder)
    (configured_source / "scripts/regress/mac-suite.sh").write_text(
        'python3 "${0%/*}/mac/suite" "$@"\necho "=== scenarios: 3 pass, 0 fail, 1 skip ==="\n'
        '[[ "$3" != window ]] || echo \'[PERMISSION] {"action":"watching","pid":13}\'\n'
        '[[ "$3" == window ]] && name=gui.device_stop_session_switch_files_take_in_its_session '
        '|| name=take.delete_take_removes_its_regions_and_undo_restores_ids\n'
        '[[ -z "${REGRESS_TEST_UNSTEADY:-}" ]] || echo "[UNSTEADY] $name: did not pass, then passed on its own: no"\n'
        '[[ -z "${REGRESS_TEST_UNSTEADY:-}" ]] || echo "[RESTARTED] instance1 (status 141) ran no case and was started again"\n'
        '[[ "$3" != "${REGRESS_TEST_BAD_SUITE:-}" ]]\n')
    fake_app.write_text(recorder + """
print('[PASS] fixture (1 ms)')
if os.environ.get('DUSKSTUDIO_RUN_SELFTEST'):
    fixture = pathlib.Path(os.environ['REGRESS_TEST_BUILD']) / 'dusk-studio-multi-bus-clap-fixture.clap'
    if os.environ.get('DUSKSTUDIO_CLAP_STATE_FIXTURE') == str(fixture) and fixture.is_file():
        print('[OK] Clone track native insert: CLAP identity and state clone and undo')
    else:
        print('[SKIP] Clone track native insert: no fixture')
        sys.exit(1)
    print('=== End of Self-Test ===')
""")
    fake_app.chmod(0o755)
    shutil.copy(fake_app, fake_app.with_name("dusk-studio-plugin-host"))
    remote_tmp = root / "remote-tmp"
    remote_tmp.mkdir()
    environment = dict(child_environment, HOME=str(remote_home), PATH=f"{mocks}:{os.environ['PATH']}",
                       REGRESS_TEST_TRACE=str(trace), REGRESS_TEST_MARKER="true",
                       REGRESS_TEST_DAF_HEAD="2" * 40, REGRESS_TEST_DAF_ROOT=str(configured_daf),
                       REGRESS_TEST_TMP=str(remote_tmp),
                       DUSK_REGRESS_MAC_REPO=str(configured_source),
                       DUSK_REGRESS_MAC_DAF=str(configured_daf),
                       DUSK_REGRESS_MAC_CONFIGURE=str(configured_helper),
                       DUSK_REGRESS_MAC_BUILD_DIR="app build",
                       DUSK_REGRESS_MAC_TEST_BUILD_DIR="test build",
                       DUSK_REGRESS_MAC_FREE_COLD_GB="0", DUSK_REGRESS_MAC_FREE_WARM_GB="0")

    def configured_run(overrides, *arguments):
        trace.write_text("")
        result = subprocess.run(["/bin/bash", str(runners / "mac.sh"), *arguments],
                                env=dict(environment, **overrides), capture_output=True,
                                text=True, timeout=30)
        calls = [json.loads(line) for line in trace.read_text().splitlines()]
        return result, calls

    def run_folders(home):
        return sorted((home / ".cache/dusk-regress").glob("regress-*")) + \
            sorted((home / ".cache/dusk-regress").glob("source-claim*"))

    # Two source runs started together: one claims the checkout, the other is
    # refused in mac-preflight, before it pushes or runs anything there. The
    # winner's build waits until the other run has ended, so the two overlap
    # however the scheduler orders them.
    release = root / "claim-release"
    runs = []
    for name in ("first", "second"):
        run_trace = root / f"claim-{name}.jsonl"
        run_trace.write_text("")
        runs.append((run_trace, subprocess.Popen(
            ["/bin/bash", str(runners / "mac.sh")],
            env=dict(environment, REGRESS_TEST_TRACE=str(run_trace), REGRESS_TEST_HOLD=str(release)),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)))
    try:
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline and all(run.poll() is None for _, run in runs):
            time.sleep(0.05)
        ended_first = [run.returncode for _, run in runs if run.poll() is not None]
    finally:
        release.touch()
    outcomes = []
    for run_trace, run in runs:
        stdout, stderr = run.communicate(timeout=60)
        outcomes.append((run.returncode, stdout, stderr,
                         [json.loads(line) for line in run_trace.read_text().splitlines()]))
    release.unlink()
    passed = [o for o in outcomes if o[0] == 0]
    refused = [o for o in outcomes if o[0] != 0]
    assert len(passed) == 1 and len(refused) == 1, [o[:3] for o in outcomes]
    assert len(ended_first) == 1 and ended_first[0] != 0, ("the refused run did not end while the other was held",
                                                          ended_first)
    code, stdout, stderr, calls = refused[0]
    # Both are this runner's runs, so it is the claim, taken under the mutex,
    # that refuses the second, not the check for an older runner's live call.
    assert "FAIL   mac-preflight" in stdout and "another source run holds" in stderr, (stdout, stderr)
    assert "older runner" not in stderr, stderr
    assert not any(call["args"][:1] == ["push"] or call["command"] in ("cmake", "ctest", configured_helper.name)
                   for call in calls), ("the refused run touched the node", calls)
    assert not run_folders(remote_home), ("a run left its folder or claim", run_folders(remote_home))

    # A run from an older runner shows only as a live process group in its
    # folder; a claim whose run is gone is taken over.
    old_slot = remote_home / ".cache/dusk-regress/regress-old-999"
    old_slot.mkdir(parents=True)
    old_run = subprocess.Popen(["bash", "-c", "sleep 3600; exit 0", "dusk-regress", "regress-old-999"],
                               start_new_session=True, stdin=subprocess.DEVNULL,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        (old_slot / "pid").write_text(f"{old_run.pid}\n")
        wait_for(lambda: Path(f"/proc/{old_run.pid}/cmdline").read_bytes().endswith(b"regress-old-999\0"))
        result, calls = configured_run({})
        assert result.returncode != 0 and "older runner is live on the node: regress-old-999" in result.stderr, \
            (result.stdout, result.stderr)
        assert not any(call["args"][:1] == ["push"] for call in calls), calls
    finally:
        os.killpg(old_run.pid, signal.SIGKILL)
        old_run.wait()
    shutil.rmtree(old_slot)
    claim = next(iter((remote_home / ".cache/dusk-regress").glob("source-claim-*")), None)
    assert claim is None, ("a refused run left a claim", claim)
    checksum = subprocess.run(["cksum"], input=str(configured_source.resolve()), capture_output=True,
                              text=True, check=True).stdout.split()[0]
    stale_claim = remote_home / ".cache/dusk-regress" / f"source-claim-{checksum}"
    # A claim cut short (a full disk, or a crash between the truncate and the
    # write) has no newline at its end, or nothing in it, which is no claim.
    for text in ("regress-gone-1\n", "regress-gone-1", ""):
        stale_claim.write_text(text)
        result, calls = configured_run({})
        assert result.returncode == 0, (text, result.stdout, result.stderr)
        assert ("taking over the claim of regress-gone-1" in result.stdout) == bool(text), (text, result.stdout)
        assert f"claimed {configured_source.resolve()} for this run" in result.stdout, (text, result.stdout)
        assert not run_folders(remote_home), run_folders(remote_home)

    # A restore that fails is a failed row and the exit tries it again; while
    # the checkout is not back, the run keeps its folder and its claim, so no
    # other run takes the checkout from under it.
    result, calls = configured_run({"REGRESS_TEST_RESTORE_FAIL": "1"})
    assert result.returncode != 0 and "FAIL   mac-restore" in result.stdout, (result.stdout, result.stderr)
    assert "FAIL   footprint" in result.stdout and "the run's folder is kept" in result.stdout, result.stdout
    assert result.stderr.count("error: could not restore") == 2, result.stderr
    kept = run_folders(remote_home)
    assert [p.name.split("-")[0] for p in kept] == ["regress", "source"], kept
    assert kept[1].read_text().strip() == kept[0].name, "the kept claim does not name the kept folder"
    result, calls = configured_run({})
    assert result.returncode != 0 and "another source run holds" in result.stderr, (result.stdout, result.stderr)
    for path in kept:
        shutil.rmtree(path) if path.is_dir() else path.unlink()

    # A claim lost in mid run (another run took it): the next call stops with
    # 76 before it starts anything, the checkout is left to the other run, and
    # the folder goes; the other run's claim stays. A claim cut short there is
    # not this run's either.
    for text in ("regress-thief-1\n", "regress-thief-1", ""):
        result, calls = configured_run({"REGRESS_TEST_STEAL_CLAIM": text})
        assert result.returncode != 0 and "this run no longer holds" in result.stderr, (text, result.stdout, result.stderr)
        assert f"its claim names '{text.strip() or 'nobody'}'" in result.stderr, (text, result.stderr)
        assert "lost its claim" in result.stderr and "not acknowledged" not in result.stderr, (text, result.stderr)
        assert not any(call["command"] == "ctest" for call in calls), calls
        left = run_folders(remote_home)
        assert len(left) == 1 and left[0].read_text() == text, (text, left)
        left[0].unlink()

    # A claim's run is live while its folder was written in the last 600 s.
    checksum = subprocess.run(["cksum"], input=str(configured_source.resolve()), capture_output=True,
                              text=True, check=True).stdout.split()[0]
    claim_file = remote_home / ".cache/dusk-regress" / f"source-claim-{checksum}"
    holder = remote_home / ".cache/dusk-regress/regress-holder-1"
    for seconds, live, ending in ((540, True, "\n"), (540, True, ""), (660, False, "\n"), (660, False, "")):
        holder.mkdir(parents=True, exist_ok=True)
        (holder / "source").write_text(f"{configured_source}\n")
        claim_file.write_text("regress-holder-1" + ending)
        stamp = time.time() - seconds
        os.utime(holder, (stamp, stamp))
        result, calls = configured_run({})
        if live:
            assert result.returncode != 0 and "another source run holds" in result.stderr, \
                (seconds, ending, result.stderr)
        else:
            assert result.returncode == 0 and "taking over the claim of regress-holder-1" in result.stdout, \
                (seconds, ending, result.stdout, result.stderr)
    shutil.rmtree(holder)
    assert not run_folders(remote_home), run_folders(remote_home)

    # The same checkout under another spelling of its path is the same claim.
    holder.mkdir(parents=True)
    (holder / "source").write_text(f"{configured_source}\n")
    claim_file.write_text("regress-holder-1\n")
    respelled = f"{configured_source.parent}/./{configured_source.name}/"
    result, calls = configured_run({"DUSK_REGRESS_MAC_REPO": respelled})
    assert result.returncode != 0 and "another source run holds" in result.stderr, \
        ("a second spelling of the checkout's path took it", result.stdout, result.stderr)
    # A holder whose folder is old still holds while its process group runs
    # on without its leader: a run killed before its exit trap, its build
    # still going.
    orphan = subprocess.Popen(["bash", "-c", f"'{sys.executable}' -c 'import time; time.sleep(3600)' >/dev/null &\n"
                               "echo $!"], start_new_session=True, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    try:
        orphan_member = int(orphan.communicate(timeout=5)[0])
        (holder / "pid").write_text(f"{orphan.pid}\n")
        stamp = time.time() - 660
        os.utime(holder, (stamp, stamp))
        result, calls = configured_run({})
        assert running(orphan_member), "the leaderless group's member did not stay up"
        assert result.returncode != 0 and "another source run holds" in result.stderr \
            and f"process group {orphan.pid}" in result.stderr, \
            ("a claim was taken over while its run's process group still ran", result.stdout, result.stderr)
    finally:
        try:
            os.killpg(orphan.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    shutil.rmtree(holder)
    claim_file.unlink()

    # Claims are read and written under a lock held with the process that took
    # it: one held, however old its file, keeps a run from claiming until it
    # is let go, and the exit's release of a claim waits for it too, so a run
    # that took the claim over in between keeps it.
    claim_lock_file = remote_home / ".cache/dusk-regress/source-claim.lock"

    mac_source = (runners / "mac.sh").read_text()
    wait_marker = '''if (my $ready = $ENV{REGRESS_TEST_LOCK_WAIT}) {
                    open(my $out, ">", $ready) or die $!;
                    print $out "waiting\\n";
                    close($out);
                }
                exit 1 if time > $until;'''
    assert mac_source.count("exit 1 if time > $until;") == 1
    (runners / "mac.sh").write_text(mac_source.replace("exit 1 if time > $until;", wait_marker))

    lock_probe = root / "probe-claim-lock.py"
    lock_probe.write_text('''import fcntl, sys
with open(sys.argv[1], "a") as handle:
    try:
        fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        held = False
    except BlockingIOError:
        held = True
    assert held == (sys.argv[2] == "held"), "claim transition did not hold the lock"
''')
    lock_functions = mac_source.split("MAC_CLAIM_LOCK=$(cat <<'REMOTE'\n", 1)[1].split("\nREMOTE\n", 1)[0]
    supervisor = mac_source.split("MAC_SUPERVISOR=$(cat <<'REMOTE'\n", 1)[1].split("\nREMOTE\n", 1)[0]
    probe = 'python3 "$REGRESS_TEST_LOCK_PROBE" "$HOME/.cache/dusk-regress/source-claim.lock" held\n'
    supervisor = supervisor.replace('    holder=""\n', "    " + probe + '    holder=""\n', 1)
    publish_pid = "printf '%s\\n' \"$$\" >\"$slot/pid\"\n"
    assert publish_pid in supervisor
    supervisor = supervisor.replace(publish_pid, publish_pid + probe, 1)
    holder.mkdir()
    claim_file.write_text(holder.name + "\n")
    stamp = time.time() - 660
    os.utime(holder, (stamp, stamp))
    try:
        result = subprocess.run(
            ["/bin/bash", "-c", lock_functions + "\n" + supervisor, "dusk-regress", holder.name],
            input='python3 "$REGRESS_TEST_LOCK_PROBE" "$HOME/.cache/dusk-regress/source-claim.lock" free\n',
            env=dict(environment, REGRESS_SOURCE=str(configured_source), REGRESS_DAF=str(configured_daf),
                     REGRESS_CONFIGURE=str(configured_helper), REGRESS_BUILD=str(app_build),
                     REGRESS_TEST_BUILD=str(test_build), REGRESS_CLAIMED="1",
                     REGRESS_TEST_LOCK_PROBE=str(lock_probe)),
            start_new_session=True, capture_output=True, text=True, timeout=10)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert time.time() - holder.stat().st_mtime < 30, "call startup did not refresh the run"
        interrupted_unlock = lock_functions.replace("claim_unlock() {", "release_held_claim() {") + r'''
claim_unlock() {
    release_held_claim
    if [[ "${REGRESS_TEST_INTERRUPT_UNLOCK:-}" == 1 ]]; then
        REGRESS_TEST_INTERRUPT_UNLOCK=0
        printf 'successor\n' > "$HOME/.cache/dusk-regress/source-claim.lock"
        kill -TERM "$BASHPID"
    fi
}
'''
        result = subprocess.run(
            ["/bin/bash", "-c", interrupted_unlock + "\n" + supervisor, "dusk-regress", holder.name],
            input="exit 0\n", start_new_session=True, capture_output=True, text=True, timeout=10,
            env=dict(environment, REGRESS_SOURCE=str(configured_source), REGRESS_DAF=str(configured_daf),
                     REGRESS_CONFIGURE=str(configured_helper), REGRESS_BUILD=str(app_build),
                     REGRESS_TEST_BUILD=str(test_build), REGRESS_CLAIMED="1",
                     REGRESS_TEST_LOCK_PROBE=str(lock_probe), REGRESS_TEST_INTERRUPT_UNLOCK="1"))
        assert result.returncode == 143, (result.stdout, result.stderr)
        assert claim_lock_file.exists() and claim_lock_file.read_text() == "successor\n", \
            "interrupted unlock removed the successor's lock"
    finally:
        shutil.rmtree(holder)
        claim_file.unlink()
        claim_lock_file.unlink(missing_ok=True)

    def lock_claims():
        handle = open(claim_lock_file, "a")
        fcntl.flock(handle, fcntl.LOCK_EX)
        stamp = time.time() - 3600
        os.utime(claim_lock_file, (stamp, stamp))
        return handle

    held = lock_claims()
    lock_waiting = root / "claim-lock-waiting"
    waiting = subprocess.Popen(["/bin/bash", str(runners / "mac.sh")],
                               env=dict(environment, REGRESS_TEST_LOCK_WAIT=str(lock_waiting)),
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        wait_for(lock_waiting.exists, "the child never attempted the held claim lock")
        assert waiting.poll() is None and not claim_file.exists(), \
            ("a run claimed the checkout while another held the claim lock", waiting.poll())
    finally:
        held.close()
        if sys.exc_info()[0] is not None:
            waiting.terminate()
            waiting.communicate(timeout=20)
    stdout, stderr = waiting.communicate(timeout=60)
    assert waiting.returncode == 0 and "claimed " in stdout, (stdout, stderr)
    assert not run_folders(remote_home), run_folders(remote_home)

    held = None
    lock_waiting.unlink()
    release_at = root / "claim-release-hold"
    releasing = subprocess.Popen(["/bin/bash", str(runners / "mac.sh")],
                                 env=dict(environment, REGRESS_TEST_HOLD=str(release_at),
                                          REGRESS_TEST_LOCK_WAIT=str(lock_waiting)),
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        wait_for(lambda: claim_file.exists() and not claim_lock_file.exists(), "the run did not claim the checkout")
        held = lock_claims()
        release_at.touch()
        wait_for(lock_waiting.exists, "the release never attempted the held claim lock")
        assert releasing.poll() is None and claim_file.exists(), \
            ("the run let go of its claim without the claim lock", releasing.poll())
    finally:
        if held is not None:
            held.close()
        release_at.touch()
        if sys.exc_info()[0] is not None:
            releasing.terminate()
            releasing.communicate(timeout=20)
    stdout, stderr = releasing.communicate(timeout=60)
    release_at.unlink()
    assert releasing.returncode == 0, (stdout, stderr)
    claim_lock_file.unlink(missing_ok=True)
    assert not run_folders(remote_home), run_folders(remote_home)

    short_home = Path(tempfile.mkdtemp(prefix="d", dir="/tmp"))
    stub_rustup(short_home)
    try:
        result, calls = configured_run({"HOME": str(short_home)})
        assert result.returncode == 0, (result.stdout, result.stderr)
        ctest = next(call for call in calls if call["command"] == "ctest")
        run_tmp = Path(ctest["tmpdir"])
        assert run_tmp.name == "t" and run_tmp.parent.parent == short_home / ".cache/dusk-regress", ctest
        assert len(str(run_tmp)) + len("/dusk-si-XXXXXX/dusk-studio/instance.sock") < 104, run_tmp
        assert not run_tmp.parent.exists() and not run_folders(short_home), "the run's folder outlived it"
        result, calls = configured_run({"HOME": str(short_home), "DUSK_REGRESS_MAC_FREE_WARM_GB": "999999"})
        assert result.returncode != 0 and "a warm run needs 999999 GB" in result.stderr, (result.stdout, result.stderr)
        assert not any(call["command"] == "cmake" for call in calls), calls
        assert not run_folders(short_home), "a refused run left its folder"
        shutil.rmtree(short_home / ".cargo")
        result, calls = configured_run({"HOME": str(short_home)})
        assert result.returncode != 0 and "Rust 1.87.0 is not installed on the node" in result.stderr, \
            (result.stdout, result.stderr)
        assert not any(call["command"] == "cmake" for call in calls), calls
        assert not run_folders(short_home), "a run refused for Rust left its folder"
    finally:
        shutil.rmtree(short_home)

    result, calls = configured_run({})
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert "[PASS] footprint" in result.stdout and "warm trees app build " in result.stdout, result.stdout
    for name in ("DAF_REV", "DONOR_REV", "RUST_TOOLCHAIN"):
        assert any(c["args"] == ["show", "1" * 40 + ":" + name] for c in calls), calls
    assert any(c["args"][:1] == ["push"] and c["args"][-1].startswith("1" * 40 + ":refs/heads/regress-")
               for c in calls), calls
    assert not run_folders(remote_home), ("a passing run left its folder", run_folders(remote_home))
    # This HOME is too long for a socket path under the run's folder, so the
    # tests keep the node's TMPDIR.
    assert all(call["tmpdir"] == environment["TMPDIR"] for call in calls), calls

    assert any(call["command"] == configured_helper.name and
               call["args"][0] == str(app_build) for call in calls), calls
    assert any(call["command"] == configured_helper.name and
               call["args"][0] == str(test_build) for call in calls), calls
    for build in (app_build, test_build):
        assert any(call["command"] == "cmake" and
                   call["args"][:2] == ["--build", str(build)] for call in calls), calls
    assert any(call["command"] == "ctest" and
               call["args"][:2] == ["--test-dir", str(test_build)] and
               "--no-tests=error" in call["args"] for call in calls), calls
    suites = [call["args"] for call in calls if call["command"] == "suite"]
    assert [args[:3] for args in suites] == [[str(fake_app), f"{test_build}:{configured_source}/tests/fixtures", "engine"]], suites
    for call in calls:
        assert "/src/dusk-studio" not in str(call), call
        assert "/src/DAF" not in str(call), call
        assert call["args"][:1] != ["pull"], call

    (remote_home / "src").mkdir(exist_ok=True)
    (remote_home / "src/dusk-studio").symlink_to(configured_source, target_is_directory=True)
    for dirty, dependency in (({"REGRESS_TEST_DAF_DIRTY": "1"}, "DAF"),
                              ({"REGRESS_TEST_DIRTY_DONOR": str(app_build / "_deps/dusk-plugins")}, "dusk-plugins")):
        result, calls = configured_run(dict(dirty, DUSK_REGRESS_MAC_REPO=""))
        assert result.returncode != 0 and dependency in result.stderr, (result.stdout, result.stderr)
        assert not any(call["command"] == "cmake" or call["args"][:1] == ["push"] for call in calls), calls
    (remote_home / "src/dusk-studio").unlink()

    # The node's status board reads the run's own feed, board/<run>.feed there. The
    # copy of the output that the feed is made from gets a Ctrl-C too, and the feed can
    # break off or stop taking anything: none of that may end the run or hold it up.
    board_folder = remote_home / ".cache/dusk-regress/board"
    screen = root / "board-screen"
    (runners / "mac").mkdir()
    (runners / "mac/status-board.js").write_text("// board\n")
    for name, contents in {
        "ioreg": "#!/bin/bash\n[[ -z ${REGRESS_TEST_LOCKED:-} ]] || echo '\"CGSSessionScreenIsLocked\"=Yes'\n",
        "osascript": f"#!/bin/bash\necho \"board ${{@: -1}}\" >>'{screen}'\n",
        "caffeinate": f"#!/bin/bash\necho awake >>'{screen}'\n",
        "vnc-python": f"""#!/bin/bash
if [[ ${{@: -1}} == unlock ]]; then echo unlock >>'{screen}'; else echo allowed >"$6/prompts.log"; fi
""",
        "pkill": "#!/bin/bash\n[[ -z ${REGRESS_TEST_STALL_FEED:-} ]] || "
                 "{ echo $$ >\"$REGRESS_TEST_STALL_FEED\"; exec sleep 600; }\n",
    }.items():
        (mocks / name).write_text(contents)
        (mocks / name).chmod(0o755)
    environment["DUSK_REGRESS_VNC_PYTHON"] = str(mocks / "vnc-python")

    def feeds():
        return sorted(feed.stem for feed in board_folder.glob("*.feed"))

    def fed(run):
        feed = board_folder / f"{run}.feed"
        return [line.partition(" ")[2] for line in feed.read_text().splitlines()] if feed.exists() else []

    held_trace = root / "held-trace.jsonl"

    def held_run(hold, *arguments):
        held_trace.write_text("")
        process = subprocess.Popen(["/bin/bash", str(runners / "mac.sh"), *arguments],
                                   env=dict(environment, REGRESS_TEST_HOLD=str(hold),
                                            REGRESS_TEST_TRACE=str(held_trace)),
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, start_new_session=True)
        return process, f"regress-{'1' * 8}-{process.pid}"

    def wait_for_build(process, board=None):
        # The interrupt tests need a live build after preflight and both
        # configures. Give startup the same budget as configured_run.
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise AssertionError(("runner exited before the held build", process.returncode,
                                      process.communicate(timeout=5)))
            if '"command": "cmake", "args": ["--build"' in held_trace.read_text():
                if board is None or "--- build-app ---" in fed(board):
                    return
            time.sleep(0.05)
        raise AssertionError(("held build did not start", held_trace.read_text()[-1500:],
                              fed(board) if board else []))

    def end_held_run(process, hold):
        hold.touch()
        if process.poll() is None:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
        hold.unlink()

    def left_running():
        commands = []
        for entry in Path("/proc").glob("[0-9]*/cmdline"):
            try:
                command = entry.read_bytes().replace(b"\0", b" ").decode(errors="replace")
            except OSError:
                continue
            if str(root) in command:
                commands.append(command)
        return commands

    # Only a run that needs the desktop unlocks it and keeps it awake.
    result, calls = configured_run({"REGRESS_TEST_LOCKED": "1"})
    assert result.returncode == 0 and "regress mac: OK" in result.stdout, (result.stdout, result.stderr)
    run, = feeds()
    assert fed(run)[0].startswith("commit ") and fed(run)[1].startswith("plan push-head ") \
        and "--- build-app ---" in fed(run) and fed(run)[-1] == "regress mac: OK", fed(run)
    assert "its status board stays hidden" in result.stdout, result.stdout
    assert screen.read_text() == f"board {run}\n", ("a run without windows woke the Mac", screen.read_text())
    screen.unlink()
    result, calls = configured_run({"REGRESS_TEST_LOCKED": "1"}, "--hands-on")
    assert result.returncode == 0 and "regress mac: OK" in result.stdout, (result.stdout, result.stderr)
    run, = feeds()
    assert sorted(screen.read_text().splitlines()) == ["awake", f"board {run}", "unlock"], screen.read_text()
    prompt_log = re.search(r"^Mac permission log: (.+)$", result.stdout, re.M)
    assert prompt_log and Path(prompt_log[1]).read_text() == "allowed\n", result.stdout

    for fault in ({"REGRESS_TEST_WRONG_CHECKOUT": str(configured_source)},
                  {"REGRESS_TEST_STEAL_CLAIM": "other-run"}):
        result, calls = configured_run(dict(fault, DUSK_REGRESS_VNC_PYTHON=str(mocks / "cmake")), "--gui-scenarios")
        assert result.returncode != 0, (result.stdout, result.stderr)
        assert not any(call["command"] in ("DuskStudio", "ctest", "suite")
                       or "--microphone-only" in call["args"] for call in calls), calls
        if "REGRESS_TEST_WRONG_CHECKOUT" in fault:
            assert "mac checkout" in result.stderr, result.stderr
            assert not any(call["command"] in ("cmake", configured_helper.name) for call in calls), calls
        else:
            assert "lost its claim" in result.stderr, result.stderr
            left, = run_folders(remote_home)
            assert left.read_text() == "other-run"
            left.unlink()

    # It leaves the test tree as the last source run built it, on whatever donor
    # that was. A source run builds that tree and has to refuse it.
    old_donor = {"REGRESS_TEST_OLD_DONOR": str(test_build / "_deps/dusk-plugins")}
    result, calls = configured_run(old_donor, "--hands-on")
    assert result.returncode == 0 and "regress mac: OK" in result.stdout, (result.stdout, result.stderr)
    result, calls = configured_run(old_donor)
    assert result.returncode != 0 and re.search(r"\[FAIL\] donor-check", result.stdout), (result.stdout, result.stderr)
    result, calls = configured_run({"REGRESS_TEST_OLD_DONOR": str(app_build / "_deps/dusk-plugins")}, "--hands-on")
    assert result.returncode != 0 and re.search(r"\[FAIL\] donor-check", result.stdout), (result.stdout, result.stderr)

    # A node that stops reading while the build prints more than the pipes hold.
    mac_source = (runners / "mac.sh").read_text()
    patience = 'attempt < 100; ++attempt)); do\n        kill -0 "$MAC_COPY_PID"'
    assert mac_source.count(patience) == 1
    (runners / "mac.sh").write_text(mac_source.replace(patience, patience.replace("100", "10")))
    stalled = root / "board-stalled"
    try:
        result, calls = configured_run({"REGRESS_TEST_STALL_FEED": str(stalled), "REGRESS_TEST_BUILD_LINES": "20000"})
        assert result.returncode == 0 and "regress mac: OK" in result.stdout, (result.stdout[-2000:], result.stderr)
        assert "[20000/20000] Building" in result.stdout, "the run's own output was cut short"
        wait_for(lambda: not left_running(), "a stalled feed outlived its run")
        assert not lock_is_held("mac"), "a stalled feed kept the mac host lock"
    finally:
        os.killpg(os.getpgid(int(stalled.read_text())), signal.SIGKILL)
        (runners / "mac.sh").write_text(mac_source)

    # Runs beside one that is still building, in its checkout and in another one.
    other_source = remote_home / "other checkout"
    shutil.copytree(configured_source, other_source)
    elsewhere = {"DUSK_REGRESS_MAC_REPO": str(other_source)}
    hold = root / "board-hold"
    process, held = held_run(hold)
    try:
        wait_for_build(process, held)
        output = f"pipe:[{os.fstat(process.stdout.fileno()).st_ino}]"
        feed_groups = set()
        for entry in Path("/proc").glob("[0-9]*"):
            try:
                if os.getsid(int(entry.name)) != process.pid:
                    continue
                group, name = os.getpgid(int(entry.name)), (entry / "comm").read_text().strip()
                open_files = {os.readlink(link) for link in (entry / "fd").iterdir()}
            except OSError:
                continue
            if group != process.pid:
                feed_groups.add(group)
                assert output not in open_files, ("the feed holds the run's output", name)
            if group != process.pid or name == "tee":
                assert str(locks / "mac.lock") not in open_files, ("the board's side holds the host lock", name)
        assert len(feed_groups) == 1, ("the feed is not one group of its own", feed_groups)

        screen.write_text("")
        result, calls = configured_run({})
        assert result.returncode != 0 and "another source run holds" in result.stderr, (result.stdout, result.stderr)
        assert screen.read_text() == "" and feeds() == [held], ("a refused run got a board", screen.read_text(), feeds())
        result, calls = configured_run(elsewhere)
        assert result.returncode == 0, (result.stdout, result.stderr)
        run, = set(feeds()) - {held}
        assert screen.read_text() == f"board {run}\n" and fed(run)[-1] == "regress mac: OK", (screen.read_text(), fed(run))
        assert fed(held)[-1] == "--- build-app ---", ("another run wrote to this one's feed", fed(held))

        os.killpg(feed_groups.pop(), signal.SIGKILL)
        wait_for(lambda: fed(held)[-1] == "regress mac: lost", "a feed that broke off does not say so")
        screen.write_text("")
        result, calls = configured_run(dict(elsewhere, DUSK_REGRESS_MAC_FREE_WARM_GB="999999"))
        assert result.returncode != 0 and "a warm run needs 999999 GB" in result.stderr, (result.stdout, result.stderr)
        assert screen.read_text() == "" and set(feeds()) == {held, run}, \
            ("an attempt that never ran took the screen beside a run that does", screen.read_text(), feeds())
        hold.touch()
        stdout, stderr = process.communicate(timeout=20)
        assert process.returncode == 0 and "regress mac: OK" in stdout, (process.returncode, stdout, stderr)
    finally:
        end_held_run(process, hold)
    shutil.rmtree(other_source)

    # Otherwise the board shows it, also beside what a dead run left.
    dead = remote_home / ".cache/dusk-regress/regress-dead-1"
    dead.mkdir()
    (board_folder / f"{dead.name}.feed").write_text("1 regress mac: lost\n")
    result, calls = configured_run({"DUSK_REGRESS_MAC_FREE_WARM_GB": "999999"})
    assert result.returncode != 0 and "a warm run needs 999999 GB" in result.stderr, (result.stdout, result.stderr)
    run, = set(feeds()) - {dead.name}
    assert re.match(r"\[FAIL\] mac-preflight +\d+s", fed(run)[2]) and fed(run)[3:] == ["regress mac: FAILED"], fed(run)
    dead.rmdir()

    process, held = held_run(hold)
    try:
        wait_for_build(process, held)
        os.killpg(process.pid, signal.SIGINT)
        stdout, stderr = process.communicate(timeout=20)
    finally:
        end_held_run(process, hold)
    assert process.returncode == 130 and "--- restoring " in stdout and "\nregress mac: stopped\n" in stdout, \
        (process.returncode, stdout, stderr)
    assert fed(held)[-1] == "regress mac: stopped", fed(held)
    assert not run_folders(remote_home), ("an interrupted run left its folder", run_folders(remote_home))
    wait_for(lambda: not left_running(), "an interrupted run left part of its board's side running")
    assert not list(runner_tmp.glob("dusk-mac-run.*")), list(runner_tmp.glob("dusk-mac-run.*"))

    # The macOS check of a commit: GitHub hears that it runs, and how it ended.
    sent = root / "gh-statuses"
    passed = root / "runner-cache/dusk-regress/mac-passed.d" / ("1" * 40)
    (mocks / "gh").write_text(f"""#!/usr/bin/python3
import os, pathlib, sys
sent = pathlib.Path({str(sent)!r})
endpoint = next(arg for arg in sys.argv if arg.startswith('repos/'))
if '/statuses/' in endpoint:
    fields = dict(arg.split('=', 1) for arg in sys.argv if '=' in arg)
    if fields['state'] == 'success':
        claim = pathlib.Path({str(claim_file)!r})
        token, stage = claim.read_text().splitlines()
        assert stage == 'reporting' and not (claim.parent / token).exists()
    if fields['state'] == os.getenv('REGRESS_TEST_REFUSED'):
        sys.exit(1)
    with sent.open('a') as out:
        print(' '.join(sys.argv[1:]), file=out)
    sent.with_name(endpoint.split('/')[-1]).write_text(
        fields['context'] + '\\t' + fields['state'] + '\\t' + fields['description'] + '\\n')
elif '/status?' in endpoint:
    current = sent.with_name(endpoint.split('/')[-2])
    if current.exists(): print(current.read_text(), end='')
elif os.getenv('REGRESS_TEST_UNPUSHED'):
    sys.exit(1)
""")
    (mocks / "gh").chmod(0o755)
    environment["XDG_CACHE_HOME"] = str(root / "runner-cache")
    common = (repo / "scripts/regress/common.sh").read_text(encoding="utf-8")
    required_checks = re.findall(r'^    "(.*)"$', common.split("REGRESS_REQUIRED_CHECKS=(\n", 1)[1].split("\n)", 1)[0], re.MULTILINE)
    mac_check, = [name for name in required_checks if "macOS" in name]

    def reported(overrides):
        sent.write_text("")
        result, calls = configured_run(overrides, "--report")
        lines = sent.read_text().splitlines()
        sha = overrides.get("REGRESS_TEST_REPORT_SHA", "1" * 40)
        assert all(f"/statuses/{sha} " in line and f"-f context={mac_check} -f" in line for line in lines), lines
        return result, calls, [re.search(r"-f state=(\w+) .*-f description=(.*)$", line).groups() for line in lines]

    for overrides, said in (({"REGRESS_TEST_DIRTY": "1"}, "these changes are not in it"),
                            ({"REGRESS_TEST_UNPUSHED": "1"}, "push it first")):
        result, calls, states = reported(overrides)
        assert result.returncode != 0 and said in result.stderr and not states, (result.stdout, result.stderr, states)
        assert not any(call["args"][:1] == ["push"] for call in calls), calls
    result, calls, states = reported({"REGRESS_TEST_BAD_SUITE": "window"})
    assert result.returncode != 0 and [state for state, _ in states] == ["pending", "failure"], (result.stdout, states)
    assert states[1][1].endswith("Did not pass on the Mac: scenarios-gui") and not passed.exists(), states
    retried = "2 on second try, 2 restarts"
    result, calls, states = reported({"REGRESS_TEST_UNSTEADY": "1"})
    assert result.returncode == 0 and [state for state, _ in states] == ["pending", "success"], (result.stdout, result.stderr, states)
    fresh_description = states[1][1]
    warnings = passed.read_text()
    assert len(fresh_description) <= 140 and retried in fresh_description and "3 pass, 0 fail, 1 skip" in fresh_description, states
    for name in ("take.delete_take_removes_its_regions_and_undo_restores_ids",
                 "gui.device_stop_session_switch_files_take_in_its_session"):
        assert name in warnings, warnings
    assert warnings.count("[RESTARTED] instance1 (status 141)") == 2, warnings
    prompt_log = re.search(r"^Mac permission log: (.+)$", result.stdout, re.M)
    assert prompt_log and Path(prompt_log[1]).read_text().splitlines() == [
        "allowed", '{"action":"watching","pid":13}'], result.stdout
    assert any(call["args"] == ["rev-parse", "1" * 40 + "^{tree}"] for call in calls), calls
    assert any(call["args"] == ["show", "1" * 40 + ":DAF_REV"] for call in calls), calls
    assert any(call["args"][:1] == ["push"] and call["args"][-1].startswith("1" * 40 + ":refs/heads/regress-")
               for call in calls), calls
    assert not re.search(r"^SKIP ", result.stdout, re.M), result.stdout
    for leg in ("ctest", "selftest", "scenarios", "ipc-selftest", "microphone", "scenarios-gui"):
        assert re.search(rf"^PASS +{leg} ", result.stdout, re.M), (leg, result.stdout)
    # The commit a squash merge makes has the same files, so it needs no run.
    result, calls, states = reported({"REGRESS_TEST_REPORT_SHA": "5" * 40})
    assert result.returncode == 0 and [state for state, _ in states] == ["success"], (result.stdout, result.stderr, states)
    cached_description = states[0][1]
    assert len(cached_description) <= 140 and retried in cached_description and "same files" in cached_description, states
    assert not any(call["args"][:1] == ["push"] or call["command"] == "cmake" for call in calls), calls
    # A newer failure on the target or on the tested commit rules out the old result.
    for previous, target in (("5", "5"), ("1", "6")):
        passed.write_text(warnings)
        sent.with_name(previous * 40).write_text(f"{mac_check}\tfailure\tnewer run\n")
        result, calls, states = reported({"REGRESS_TEST_REPORT_SHA": target * 40, "REGRESS_TEST_BAD_SUITE": "window"})
        assert result.returncode != 0 and [state for state, _ in states] == ["pending", "failure"], states
        assert not passed.exists()

    # Only the final POST failed. Close the pending check, then resend that run.
    result, calls, states = reported({"REGRESS_TEST_REFUSED": "success"})
    assert result.returncode != 0 and [state for state, _ in states] == ["pending", "error"], states
    assert passed.exists() and "[UNSTEADY]" not in passed.read_text(), passed
    result, calls, states = reported({})
    assert result.returncode == 0 and [state for state, _ in states] == ["success"], states
    assert "0 on second try, 0 restarts" in states[0][1] and not any(call["command"] == "cmake" for call in calls), states
    result, calls, states = reported({"DUSK_REGRESS_REBUILD": "1"})
    assert result.returncode == 0 and [s for s, _ in states] == ["pending", "success"], states
    assert any(c["command"] == "cmake" and "--clean-first" in c["args"] for c in calls), calls

    with (locks / "mac.lock").open("a") as concurrent:
        fcntl.flock(concurrent, fcntl.LOCK_SH)
        for overrides in ({}, {"DUSK_REGRESS_REBUILD": "1"}):
            result, calls, states = reported(overrides)
            assert result.returncode != 0 and "mac host lock" in result.stderr and not states, (result, states)

    holder.mkdir(parents=True)
    (holder / "source").write_text(f"{configured_source}\n")
    claim_file.write_text(holder.name + "\n")
    for overrides in ({}, {"DUSK_REGRESS_REBUILD": "1"}):
        result, calls, states = reported(overrides)
        assert result.returncode != 0 and "another source run holds" in result.stderr and not states, (result, states)
    shutil.rmtree(holder)
    claim_file.write_text(holder.name + "\nreporting\n")
    result, calls, states = reported({})
    assert result.returncode != 0 and "another source run holds" in result.stderr and not states, (result, states)
    claim_file.unlink()
    result, calls, states = reported({"DUSK_REGRESS_REBUILD": "1", "REGRESS_TEST_DAF_DIRTY": "1"})
    assert result.returncode != 0 and [s for s, _ in states] == ["pending", "failure"], (result, states)
    assert "mac-preflight" in states[-1][1] and not passed.exists(), states

    sent.write_text("")
    process, _ = held_run(hold, "--report")
    try:
        wait_for_build(process)
        os.killpg(process.pid, signal.SIGINT)
        stdout, stderr = process.communicate(timeout=20)
    finally:
        end_held_run(process, hold)
    states = re.findall(r"-f state=(\w+)", sent.read_text())
    assert process.returncode == 130 and states == ["pending", "error"] and not passed.exists(), (states, stdout, stderr)
    shutil.rmtree(runners / "mac")

    # The configure step itself: libraries made by another recipe are made again, and a
    # build that lost a plug-in host is refused.
    tree, node_home = root / "configure-tree", root / "configure-home"
    (tree / "scripts/regress/mac").mkdir(parents=True)
    (tree / ".github/workflows").mkdir(parents=True)
    node_home.mkdir()
    shutil.copyfile(repo / "scripts/regress/mac/configure.sh", tree / "scripts/regress/mac/configure.sh")
    shutil.copyfile(repo / ".github/workflows/release.yml", tree / ".github/workflows/release.yml")
    recipe = tree / "scripts/build-macos-runtime-deps.sh"
    original_recipe = f"mkdir -p \"$1\" \"$1.build\" && touch \"$1/.dusk-macos-runtime-deps\" && echo \"$1\" >>'{root}/library-builds'\n"
    recipe.write_text(original_recipe)
    helper = root / "configure-helper"
    helper.write_text("""#!/bin/bash
mkdir -p "$1"
for option in "${@:2}"; do
    case "$option" in
        -DDUSKSTUDIO_*) sed 's/^-D//; s/=/:BOOL=/' <<<"$option" ;;
        -DCMAKE_BUILD_TYPE=*) echo "CMAKE_BUILD_TYPE:STRING=${option#*=}" ;;
    esac
done >"$1/CMakeCache.txt"
printf '%s\n' DUSKSTUDIO_SODIUM_STATIC_LIBRARY:FILEPATH=/s/libsodium.a LibArchive_LIBRARY:FILEPATH=/a/libarchive.a \
    DUSKSTUDIO_SODIUM_INCLUDE_DIR:PATH=/s/include LibArchive_INCLUDE_DIR:PATH=/a/include \
    JUCE_SOURCE_DIR:STATIC=/resolved/juce "CMAKE_HOME_DIRECTORY:INTERNAL=${REGRESS_TEST_HOME:-${1%/*}}" \
    "DAF_SOURCE_DIR:STATIC=${REGRESS_TEST_DAF:-$REGRESS_DAF}" >>"$1/CMakeCache.txt"
[[ -z "${REGRESS_TEST_NO_UI:-}" ]] || sed -i 's/NATIVE_UI:BOOL=ON/NATIVE_UI:BOOL=OFF/' "$1/CMakeCache.txt"
[[ -z "${REGRESS_TEST_MULTICONFIG:-}" ]] || echo "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release" >>"$1/CMakeCache.txt"
[[ -z "${REGRESS_TEST_JUCE_RELATIVE:-}" ]] || echo "JUCE_PATH:UNINITIALIZED=../juce" >>"$1/CMakeCache.txt"
[[ -z "${REGRESS_TEST_NO_LV2:-}" ]] || sed -i 's/LV2:BOOL=ON/LV2:BOOL=OFF/' "$1/CMakeCache.txt"
[[ -z "${REGRESS_TEST_NO_AU:-}" ]] || sed -i 's/AU:BOOL=ON/AU:BOOL=OFF/' "$1/CMakeCache.txt"
[[ -z "${REGRESS_TEST_DEBUG:-}" ]] || sed -i 's/STRING=Release/STRING=Debug/' "$1/CMakeCache.txt"
""")
    helper.chmod(0o755)
    configure_bin = root / "configure-bin"
    configure_bin.mkdir()
    (configure_bin / "git").write_text("""#!/bin/sh
[ "$1" = -C ] && [ "$2" = /resolved/juce ] || exit 1
case "$3" in
    describe) echo "${REGRESS_TEST_JUCE:-8.0.4}" ;;
    status) [ -z "${REGRESS_TEST_JUCE_DIRTY:-}" ] || echo ' M file' ;;
    *) exit 1 ;;
esac
""")
    (configure_bin / "shasum").write_text('#!/bin/sh\nexec sha256sum\n')
    (configure_bin / "otool").write_text("""#!/bin/bash
echo '    minos 11.0'
[[ "$2" != "${REGRESS_TEST_NEWER_OBJECT:-}" ]] || echo '    minos 14.0'
""")
    (configure_bin / "clang").write_text("""#!/bin/bash
[[ "$*" == *'-I/s/include -I/a/include'* && "$*" == *'/s/libsodium.a /a/libarchive.a'* ]] || exit 1
cat >/dev/null
cat >"${@: -1}" <<'PROBE'
#!/bin/bash
echo "1.0.22 ${REGRESS_TEST_SODIUM:-1.0.22} 3.8.7 libarchive ${REGRESS_TEST_ARCHIVE:-3.8.7}"
PROBE
chmod +x "${@: -1}"
""")
    for tool in configure_bin.iterdir():
        tool.chmod(0o755)
    for overrides, builds, said in (({}, 1, ""), ({}, 1, ""), ({"REGRESS_TEST_NO_LV2": "1"}, 1, "NATIVE_LV2:BOOL=ON"),
                                    ({"REGRESS_TEST_NO_AU": "1"}, 1, "NATIVE_AU:BOOL=ON"),
                                    ({"REGRESS_TEST_HOME": str(root)}, 1, "wrong source"),
                                    ({"REGRESS_TEST_DAF": str(root)}, 1, "wrong DAF"),
                                    ({"REGRESS_TEST_NO_UI": "1"}, 1, "ENABLE_NATIVE_UI:BOOL=ON"),
                                    ({"REGRESS_TEST_DEBUG": "1"}, 1, "CMAKE_BUILD_TYPE:STRING=Release"),
                                    ({"REGRESS_TEST_MULTICONFIG": "1"}, 1, "single configuration"),
                                    ({"REGRESS_TEST_JUCE_RELATIVE": "1"}, 1, ""),
                                    ({"REGRESS_TEST_JUCE_DIRTY": "1"}, 1, "local changes"),
                                    ({"REGRESS_TEST_NEWER_OBJECT": "/a/libarchive.a"}, 1, "target macOS 11.0"),
                                    ({"REGRESS_TEST_NEWER_OBJECT": "/s/libsodium.a"}, 1, "target macOS 11.0"),
                                    ({"REGRESS_TEST_SODIUM": "1.0.17"}, 1, "expected libsodium"),
                                    ({"REGRESS_TEST_ARCHIVE": "3.7.1"}, 1, "expected libsodium"),
                                    ({"REGRESS_TEST_JUCE": "8.0.12"}, 1, "is not JUCE 8.0.4"),
                                    ({"changed": "1"}, 2, ""), ({"restore": "1"}, 2, "")):
        if overrides.pop("changed", ""):
            recipe.write_text(recipe.read_text() + "# another recipe\n")
        if overrides.pop("restore", ""):
            recipe.write_text(original_recipe)
        result = subprocess.run(["bash", str(tree / "scripts/regress/mac/configure.sh"), str(tree / "build")],
                                env=dict(child_environment, HOME=str(node_home), REGRESS_CONFIGURE=str(helper),
                                         REGRESS_DAF=str(node_home),
                                         PATH=f"{configure_bin}:{os.environ['PATH']}", **overrides),
                                capture_output=True, text=True, timeout=10)
        assert (result.returncode == 0) == (not said) and said in result.stderr, (overrides, result.stdout, result.stderr)
        prefixes = (root / "library-builds").read_text().splitlines()
        assert len(prefixes) == len(set(prefixes)) == builds, overrides
        assert all((Path(prefix) / ".recipe").exists() and not Path(prefix + ".build").exists() for prefix in prefixes)

    subprocess.run([sys.executable, "-B", str(repo / "tests/mac_launcher.py")], env=child_environment,
                   check=True, timeout=60)
    # What the board makes of those files. Its script is the Mac's own JavaScript.
    if shutil.which("node"):
        subprocess.run(["node", str(repo / "tests/mac_permission_prompts.js")], env=child_environment,
                       check=True, timeout=60)
        result = subprocess.run(["node", str(repo / "tests/mac_status_board.js")], env=child_environment,
                                capture_output=True, text=True, timeout=60)
        assert result.returncode == 0, (result.stdout, result.stderr)

    result, calls = configured_run({
        "DUSK_REGRESS_MAC_REPO": configured_source.name,
        "DUSK_REGRESS_MAC_DAF": configured_daf.name,
        "DUSK_REGRESS_MAC_CONFIGURE": configured_helper.name,
        "DUSK_REGRESS_MAC_BUILD_DIR": str(app_build),
        "DUSK_REGRESS_MAC_TEST_BUILD_DIR": str(test_build),
    })
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert any(call["command"] == "ctest" and
               call["args"][:2] == ["--test-dir", str(test_build)] for call in calls), calls

    alias = configured_source / "same build"
    alias.symlink_to(app_build, target_is_directory=True)
    for directory, cleans in ((alias, 1), (test_build, 2)):
        result, calls = configured_run({"DUSK_REGRESS_REBUILD": "1",
                                        "DUSK_REGRESS_MAC_TEST_BUILD_DIR": str(directory)})
        assert result.returncode == 0, (result.stdout, result.stderr)
        builds = [call["args"] for call in calls if call["command"] == "cmake" and call["args"][:1] == ["--build"]]
        assert "--clean-first" in builds[0] and "dusk-studio-tests" in builds[-1], builds
        assert sum("--clean-first" in args for args in builds) == cleans, builds
        assert any(call["command"] == "DuskStudio" for call in calls), calls

    for overrides in ({"REGRESS_TEST_MARKER": "false"},
                      {"REGRESS_TEST_DAF_HEAD": "3" * 40},
                      {"REGRESS_TEST_DAF_DIRTY": "1"},
                      {"DUSK_REGRESS_MAC_CONFIGURE": ""},
                      {"DAF_REV": "main\n"}):
        daf_rev = overrides.pop("DAF_REV", "2" * 40 + "\n")
        (root / "DAF_REV").write_text(daf_rev)
        result, calls = configured_run(overrides)
        (root / "DAF_REV").write_text("2" * 40 + "\n")
        assert result.returncode != 0, result.stdout
        assert not any(call["args"][:1] == ["push"] for call in calls), calls
        assert not any(call["command"] == configured_helper.name for call in calls), calls

    linux_root = root / "linux-missing-app"
    linux_runners = linux_root / "scripts/regress"
    linux_runners.mkdir(parents=True)
    for name in ("linux.sh", "common.sh", "xvfb.sh", "scenarios.sh", "null-audio.sh", "capture.sh",
                 "idle-wakeups.sh", "perf-ratchet.sh", "console-budget.sh", "rtsan.sh", "native-legs.sh"):
        shutil.copyfile(repo / "scripts/regress" / name, linux_runners / name)
    required_tools = linux_root / "bin"
    required_tools.mkdir()
    for name in ("cmake", "ctest", "Xvfb", "timeout", "flock", "pgrep"):
        tool = required_tools / name
        tool.write_text("#!/bin/sh\necho 'unexpected tool invocation' >&2\nexit 1\n")
        tool.chmod(0o755)
    guest_state = required_tools / "virsh"
    guest_state.write_text('#!/bin/sh\necho "${REGRESS_TEST_GUEST:-shut off}"\n')
    guest_state.chmod(0o755)
    guest_shell = required_tools / "ssh"
    guest_shell.write_text('#!/bin/sh\n[ -n "${REGRESS_TEST_GUEST_RUNS+set}" ] || exit 255\n'
                           "printf 'runs: %s\\r\\n' \"$REGRESS_TEST_GUEST_RUNS\"\n")
    guest_shell.chmod(0o755)
    guest_off = dict(child_environment, PATH=f"{required_tools}:{os.environ['PATH']}",
                     DUSK_REGRESS_LIBVIRT_URI="qemu:///system")
    guest_on = dict(guest_off, REGRESS_TEST_GUEST="running")
    for arguments in (["--scenarios-only"], ["--perf"], ["standard"], ["hands-on"]):
        for guest, said in ((dict(guest_on, REGRESS_TEST_GUEST_RUNS="ctest, cl"), "running ctest, cl"),
                            (guest_on, "cannot be asked")):
            result = subprocess.run(["/bin/bash", str(linux_runners / "linux.sh"), *arguments],
                                    env=guest, capture_output=True, text=True, timeout=5)
            assert result.returncode != 0 and said in result.stderr and "one system at a time" in result.stderr, \
                (arguments, result)
    for arguments, guest in ((["--scenarios-only"], guest_off), (["--scenarios-only", "--gui-scenarios"], guest_off),
                             (["--scenarios-only"], dict(guest_on, REGRESS_TEST_GUEST_RUNS="")),
                             (["--scenarios-only"], dict(guest_on, REGRESS_TEST_GUEST_RUNS="ctest, cl",
                                                         DUSK_REGRESS_LIBVIRT_URI="qemu+ssh://elsewhere/system"))):
        result = subprocess.run(["/bin/bash", str(linux_runners / "linux.sh"), *arguments],
                                env=guest, capture_output=True, text=True, timeout=5)
        assert result.returncode != 0, result.stdout
        assert "app binary missing:" in result.stdout + result.stderr, result
        assert "regress linux: OK" not in result.stdout, result.stdout

    # Where the guest reaches this box: the host is taken out of the libvirt
    # address and through ssh's own configuration, whatever user or port it has.
    lookup = linux_root / "lookup"
    lookup.mkdir()
    for name, code in (("ssh", '[ "$1 $2" = "-G guesthost" ] && echo "hostname real.example"'),
                       ("getent", '[ "$2" = real.example ] && echo "10.0.0.9 STREAM real.example"'),
                       ("ip", '[ "$4" = 10.0.0.9 ] && echo "10.0.0.9 dev eth0 src 10.0.0.2 uid 1000"')):
        (lookup / name).write_text(f"#!/bin/sh\n{code}\n")
        (lookup / name).chmod(0o755)
    for address, expected in (("qemu:///system", "192.168.122.1"), ("qemu+ssh://guesthost/system", "10.0.0.2"),
                              ("qemu+ssh://someone@guesthost:22/system", "10.0.0.2"),
                              ("qemu+ssh://unknown/system", "")):
        result = subprocess.run(["bash", "-c", 'source "$1/common.sh"; regress_guest_host_ip', "-", str(linux_runners)],
                                env=dict(child_environment, PATH=f"{lookup}:{os.environ['PATH']}",
                                         DUSK_REGRESS_LIBVIRT_URI=address),
                                capture_output=True, text=True, timeout=5)
        assert result.stdout.strip() == expected and (result.returncode == 0) == bool(expected), (address, result)
    # A wrong option is named even where the guest's host cannot be found.
    result = subprocess.run(["bash", str(repo / "scripts/regress/windows.sh"), "--bogus"],
                            env=dict(child_environment, DUSK_REGRESS_LIBVIRT_URI="qemu+ssh://unknown.invalid/system"),
                            capture_output=True, text=True, timeout=30)
    assert result.returncode != 0 and "--bogus" in result.stderr and "address" not in result.stderr, result

    (linux_root.parent / "plugins").mkdir(exist_ok=True)
    (linux_root / "DONOR_REV").write_text("0" * 40)
    config = linux_root / ".config/dusk-audio/patreon.json"
    config.parent.mkdir(parents=True)
    config.write_text('{"name_overrides":{"someone":"alias"}}')
    for tool, code in ((required_tools / "gh", "exit 1"), (required_tools / "git", "exit 0"),
                       (linux_root / "scripts/update-patrons.py", "touch dry-run-started")):
        tool.write_text("#!/bin/sh\n" + code + "\n")
        tool.chmod(0o755)
    result = subprocess.run(["bash", str(linux_runners / "linux.sh"), "--scenarios-only", "--release-checks"],
                            env=dict(child_environment, HOME=str(linux_root), DUSK_REGRESS_PATREON_CONFIG=str(config),
                                     PATH=f"{required_tools}:{os.environ['PATH']}"),
                            capture_output=True, text=True, timeout=5)
    assert "STOP: local Patreon" in result.stdout and "[FAIL] patreon-freshness" in result.stdout, result.stdout
    assert not (linux_root / "dry-run-started").exists()

    # Only the macOS check comes from a commit status. A matching name in the wrong
    # list never counts, and nothing else on the commit may have failed.
    (required_tools / "flock").unlink()
    shutil.copyfile(repo / "scripts/regress/github-checks.sh", linux_runners / "github-checks.sh")
    runs, statuses = linux_root / "check-runs", linux_root / "statuses"
    (required_tools / "gh").write_text(f"""#!/bin/sh
case "$*" in
    *annotations*) ;;
    */status*) cat '{statuses}' ;;
    *) cat '{runs}' ;;
esac
""")
    (required_tools / "git").write_text(f"""#!/bin/sh
case "$*" in
    *"^{{tree}}"*) echo '{"1" * 40}' ;;
    rev-parse*) echo '{"5" * 40}' ;;
esac
""")
    passed.write_text(warnings)
    green = [f"{name}\tcompleted\tsuccess\tgithub-actions" for name in required_checks if name != mac_check]
    for more_runs, status, passes in (([], "success", True), ([], "failure", False), ([], "pending", False),
                                      ([], "error", False), ([], None, False),
                                      ([f"{mac_check}\tcompleted\tsuccess\tgithub-actions"], None, False),
                                      (["Window suite (Linux, part 2)\tcompleted\tcancelled"], "success", False),
                                      (["CodeRabbit\tcompleted\tneutral"], "success", True)):
        runs.write_text("\n".join(green + more_runs) + "\n")
        statuses.write_text(f"{mac_check}\tcompleted\t{status}\t{cached_description}\n" if status else "")
        result = subprocess.run(["bash", str(linux_runners / "github-checks.sh")],
                                env=dict(child_environment, HOME=str(linux_root), XDG_CACHE_HOME=str(root / "runner-cache"),
                                         PATH=f"{required_tools}:{os.environ['PATH']}"),
                                capture_output=True, text=True, timeout=5)
        assert (result.returncode == 0) == passes, (more_runs, status, result.stdout, result.stderr)
        if passes:
            assert "gui.device_stop_session_switch_files_take_in_its_session" in result.stdout, result.stdout
            assert "take.delete_take_removes_its_regions_and_undo_restores_ids" in result.stdout, result.stdout
            assert result.stdout.count("[RESTARTED] instance1") == 2, result.stdout
            assert "[WARN] steady" in result.stdout, result.stdout
        assert passes or status == "success" or f"not green on GitHub: {mac_check}" in result.stderr, result.stderr

    runs.write_text("\n".join(green) + "\n")
    for description in ("another writer", cached_description.replace(retried, "0 on second try, 0 restarts"),
                        cached_description):
        if description == cached_description:
            passed.unlink()
        statuses.write_text(f"{mac_check}\tcompleted\tsuccess\t{description}\n")
        result = subprocess.run(["bash", str(linux_runners / "github-checks.sh")],
                                env=dict(child_environment, HOME=str(linux_root), XDG_CACHE_HOME=str(root / "runner-cache"),
                                         PATH=f"{required_tools}:{os.environ['PATH']}"),
                                capture_output=True, text=True, timeout=5)
        assert result.returncode != 0 and "no matching Mac run" in result.stdout + result.stderr, result
    passed.write_text(warnings)
    for other_app in ("", green[0].replace("github-actions", "another-app")):
        runs.write_text("\n".join(green[1:] + ([other_app] if other_app else [])) + "\n")
        statuses.write_text(f"{mac_check}\tcompleted\tsuccess\t{cached_description}\n"
                            f"{required_checks[0]}\tcompleted\tsuccess\tgithub-actions\n")
        result = subprocess.run(["bash", str(linux_runners / "github-checks.sh")],
                                env=dict(child_environment, HOME=str(linux_root),
                                         PATH=f"{required_tools}:{os.environ['PATH']}"),
                                capture_output=True, text=True, timeout=5)
        assert result.returncode != 0 and f"not green on GitHub: {required_checks[0]}" in result.stderr, result

    win_root = root / "windows-source"
    win_runners = win_root / "scripts/regress"
    (win_runners / "windows").mkdir(parents=True)
    shutil.copyfile(repo / "scripts/regress.sh", win_root / "scripts/regress.sh")
    for name in ("windows-source.sh", "common.sh"):
        shutil.copyfile(repo / "scripts/regress" / name, win_runners / name)
    shutil.copytree(repo / "scripts/regress/windows/source", win_runners / "windows/source")
    (win_root / ".github/workflows").mkdir(parents=True)
    snapshot_step = (
        "      - name: Check regression profile snapshots\n"
        "        shell: powershell\n"
        "        run: |\n"
        "          foreach ($snapshotTemp in @($env:TEMP, $env:TEMP.ToLowerInvariant())) {\n"
        "            $env:TEMP = $snapshotTemp\n"
        "            .\\tests\\windows_regress_snapshot.ps1\n"
        "          }\n"
        "\n"
        "      - name: Clone JUCE 8.0.4\n"
        "        shell: bash\n")
    workflow = win_root / ".github/workflows/windows-tests.yml"
    workflow.write_text(
        snapshot_step +
        "          for required in \\\n"
        "            \"cross-platform-validator-contract\"; do\n"
        "            grep -Fq \"$required\" <<< \"$inventory\" || exit 1\n"
        "          for required in \\\n"
        "            \"FileImporter: a matching 32-bit source is not truncated to 24-bit\"; do\n"
        "          ctest --test-dir build-tests --output-on-failure\n")
    for platform in ("linux", "mac"):
        (win_runners / f"{platform}.sh").write_text("#!/usr/bin/env bash\nexit 0\n")
    git_environment = dict(os.environ, GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
                           GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t",
                           GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")

    def git(*args):
        return subprocess.run(["git", "-C", str(win_root), *args], env=git_environment,
                              check=True, capture_output=True, text=True).stdout.strip()

    git("init", "-q")
    git("add", "-A")
    git("commit", "-q", "-m", "base")
    base_sha = git("rev-parse", "HEAD")
    git("update-ref", "refs/remotes/origin/main", base_sha)
    (win_root / "local.txt").write_text("local\n")
    git("add", "-A")
    git("commit", "-q", "-m", "local")
    head_sha = git("rev-parse", "HEAD")

    win_mocks = win_root / "bin"
    win_mocks.mkdir()
    win_trace = win_root / "ssh-trace"
    copied = win_root / "copied"
    copied.mkdir()
    required = ["cross-platform-validator-contract",
                "FileImporter: a matching 32-bit source is not truncated to 24-bit"]
    (win_mocks / "ssh").write_text(f'''#!/usr/bin/python3
import base64, os, re, sys, time
command = sys.argv[-1]
encoded = re.search(r"-EncodedCommand (\\S+);", command)
if not command.strip():
    # ssh with an empty command opens the account's shell, which reads no
    # input here and exits 0.
    with open("{win_trace}", "a") as out:
        out.write("empty\\t\\n")
    sys.exit(0)
if encoded:
    script = base64.b64decode(encoded.group(1)).decode("utf-16-le")
    kind = re.search(r"^\\$rgScript = '([a-z]+)'", script, re.M).group(1)
    assert "function Remove-RegressTree" in script, "inline-lib.ps1 did not travel with " + kind
    assert not re.search(r"^\\s*#", script, re.M), "comment lines travelled with " + kind
    command = "; ".join(line for line in script.splitlines()
                        if re.match(r"\\$(root|coldGb|warmGb) = ", line))
else:
    kind = re.search(r"\\\\regress\\\\([a-z]+)\\.(?:cmd|ps1)", command).group(1)
with open("{win_trace}", "a") as out:
    out.write(kind + "\\t" + command + "\\n")
if kind == "clock":
    skew = int(os.environ.get("REGRESS_TEST_CLOCK_SKEW", "0"))
    print("regress:utc " + str(int(time.time() * 1000) + skew * 1000) + "\\r")
if kind == "preflight" and os.environ.get("REGRESS_TEST_PREFLIGHT_WARN"):
    print("warn: C:\\\\t\\\\src\\\\build-tests holds files stamped as late as 2026-11-16 12:00:00 UTC (1 of them), after the guest's now. REMOVING it\\r")
if kind == "build" and os.environ.get("REGRESS_TEST_STALE"):
    print("ninja: no work to do.\\r")
    print("error: ninja did no work, but files the build reads changed since 1234567, the commit the tree last built (1 of the 3 changed; first src/a.cpp).\\r")
    sys.exit(87)
if kind == "build" and os.environ.get("REGRESS_TEST_BUILT_UNKNOWN"):
    print("ninja: no work to do.\\r")
    print("warn: ninja did no work for the head, and what changed since 1234567 cannot be told; nothing is recorded\\r")
if kind == "build" and os.environ.get("REGRESS_TEST_BUILD_HANG"):
    with open("{win_root}/build-ssh.pid", "w") as out:
        out.write(str(os.getpid()))
    time.sleep(60)
if kind == "build" and os.environ.get("REGRESS_TEST_BUILD_FAIL"):
    print("C:\\\\t\\\\src\\\\src\\\\a.cpp(1): error C2065: y: undeclared identifier\\r")
    print("FAILED: a.obj")
    sys.exit(1)
if kind == "ctest" and " list" in command:
    print("Total Tests: 2")
    for name in os.environ.get("REGRESS_TEST_INVENTORY", "").split("|"):
        print("  Test #1: " + name + "\\r")
elif kind == "ctest":
    print("100% tests passed, 0 tests failed out of 2")
elif kind == "snapshot":
    assert "-ExecutionPolicy Bypass -File C:\\\\Users\\\\marc\\\\dusk-audit-win\\\\regress\\\\snapshot.ps1" in command, command
    script = open("{copied}/snapshot.ps1", newline="").read()
    assert "\\r\\n" in script, "the snapshot script went without CRLF"
    assert "function Remove-RegressTree" not in script, "inline-lib.ps1 travelled with the snapshot step"
    for needle in ("Set-Location -LiteralPath (Join-Path $root 'src')", "$env:TEMP = $tmp",
                   "$root = 'C:\\\\Users\\\\marc\\\\dusk-audit-win'",
                   "foreach ($snapshotTemp in", ".\\\\tests\\\\windows_regress_snapshot.ps1",
                   "$ErrorActionPreference = 'Stop'", "try {{", "}} catch {{"):
        assert needle in script, ("the snapshot step is not the workflow's", needle, script)
    assert script.index("$env:TEMP = $tmp") < script.index("foreach ($snapshotTemp in"), script
    if os.environ.get("REGRESS_TEST_SNAPSHOT_FAIL"):
        print("The snapshot missed owned fixture entries\\r")
        sys.exit(1)
elif kind == "tidy":
    print("removed C:\\\\t\\\\regress\\\\head.bundle (0.0 GB)\\r")
    print("regress:part src 2147483648\\r")
    print("regress:part src\\\\build-tests 1610612736\\r")
    print("regress:footprint 3221225472 10737418240 C:\\\\\\r")
elif kind == "clean":
    if os.environ.get("REGRESS_TEST_CLEAN_REFUSE"):
        print("error: C:\\\\t has no .dusk-regress-tree marker, so it is not removed.\\r")
        print("regress:free 1073741824 C:\\\\\\r")
        sys.exit(1)
    print("removed the source tree C:\\\\t (3.0 GB)\\r")
    print("removed the package run folder C:\\\\l\\\\dusk-regress-1 (0.1 GB)\\r")
    print("warn: left alone, no .dusk-regress-run marker: C:\\\\l\\\\dusk-regress-2\\r")
    print("regress:free 21474836480 C:\\\\\\r")
''')
    (win_mocks / "scp").write_text(f'''#!/usr/bin/python3
import shutil, sys
for arg in sys.argv[1:-1]:
    if arg.endswith((".cmd", ".ps1", ".bundle")):
        shutil.copy(arg, "{copied}")
''')
    for name in ("ssh", "scp"):
        (win_mocks / name).chmod(0o755)
    win_environment = dict(child_environment, PATH=f"{win_mocks}:{os.environ['PATH']}",
                           REGRESS_TEST_INVENTORY="|".join(required + ["Other test"]))
    win_environment.pop("DUSK_REGRESS_RECORD_FILE")

    def windows_source(overrides):
        win_trace.write_text("")
        result = subprocess.run(["/bin/bash", str(win_runners / "windows-source.sh")],
                                env=dict(win_environment, **overrides), capture_output=True,
                                text=True, timeout=20)
        calls = [line.split("\t", 1) for line in win_trace.read_text().splitlines()]
        return result, calls

    result, calls = windows_source({})
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert [kind for kind, _ in calls] == ["clock", "preflight", "update", "snapshot", "build", "mesa",
                                           "ctest", "ctest", "tidy"], calls
    assert calls[4][1].endswith(f"build.cmd {head_sha}; exit $LASTEXITCODE"), calls[4]
    assert "within 60 s" in result.stdout, result.stdout
    assert "[PASS] snapshot-check" in result.stdout, result.stdout
    assert calls[1][1] == "$root = 'C:\\Users\\marc\\dusk-audit-win'; $coldGb = '11'; $warmGb = '6'", calls[1]
    assert "[PASS] footprint" in result.stdout, result.stdout
    assert "warm tree C:\\Users\\marc\\dusk-audit-win 3.0 GB, C:\\ 10.0 GB free" in result.stdout, result.stdout
    assert "tree parts: src 2.0 GB; src\\build-tests 1.5 GB" in result.stdout, result.stdout
    update = calls[2][1]
    assert f"update.cmd {head_sha} {base_sha} C:\\Users\\marc\\dusk-audit-win\\regress\\head.bundle; exit $LASTEXITCODE" in update, update
    assert (copied / "head.bundle").exists()
    for script in ("update.cmd", "build.cmd", "env.cmd", "verify-mesa.ps1"):
        text = (copied / script).read_bytes()
        assert b"\r\n" in text and b"\n" not in text.replace(b"\r\n", b""), script
    for leg in ("vm-preflight", "update", "build", "mesa", "ctest-inventory", "ctest"):
        assert f"[PASS] {leg} " in result.stdout, (leg, result.stdout)

    result, calls = windows_source({"REGRESS_TEST_INVENTORY": required[0]})
    assert result.returncode != 0, result.stdout
    assert "missing from CTest: " + required[1] in result.stderr, result.stderr
    assert [kind for kind, _ in calls][-2:] == ["ctest", "tidy"], calls

    result, calls = windows_source({"REGRESS_TEST_BUILD_FAIL": "1"})
    assert result.returncode != 0, result.stdout
    assert [kind for kind, _ in calls] == ["clock", "preflight", "update", "snapshot", "build", "tidy"], calls
    assert "FAIL   build" in result.stdout and "1 errors, first a.cpp(1): error C2065" in result.stdout, result.stdout
    for leg in ("mesa", "ctest-inventory", "ctest"):
        assert f"SKIP   {leg} " in result.stdout, (leg, result.stdout)

    result, calls = windows_source({"REGRESS_TEST_SNAPSHOT_FAIL": "1"})
    assert result.returncode != 0 and "FAIL   snapshot-check" in result.stdout, result.stdout
    assert [kind for kind, _ in calls][-1] == "tidy", calls
    original_workflow = workflow.read_text()
    for broken in (original_workflow.replace(snapshot_step, ""),
                   original_workflow.replace("        shell: powershell\n", "        shell: pwsh\n", 1),
                   original_workflow.replace("windows_regress_snapshot.ps1", "something_else.ps1")):
        workflow.write_text(broken)
        result, calls = windows_source({})
        assert result.returncode != 0 and "FAIL   snapshot-check" in result.stdout, result.stdout
        assert "snapshot" not in [kind for kind, _ in calls], ("a step that changed shape still ran", calls)
    workflow.write_text(original_workflow)

    # A guest script too long to send inline stops the leg; it never goes out
    # as an empty ssh command, which opens a shell that exits 0.
    preflight_copy = win_runners / "windows/source/preflight.ps1"
    preflight_text = preflight_copy.read_text()
    preflight_copy.write_text(preflight_text + "$rgPadding = '" + "x" * 30000 + "'\n")
    try:
        result, calls = windows_source({})
    finally:
        preflight_copy.write_text(preflight_text)
    assert result.returncode != 0 and "FAIL   vm-preflight" in result.stdout, (result.stdout, calls)
    assert "too long to send inline" in result.stderr + result.stdout, (result.stdout, result.stderr)
    assert [kind for kind, _ in calls] == ["clock"], ("a preflight that could not be sent ran on", calls)

    result, calls = windows_source({"DUSK_REGRESS_WIN_ROOT": "C:\\a b"})
    assert result.returncode != 0 and not calls, (result.stdout, calls)
    result, calls = windows_source({"DUSK_REGRESS_WIN_FREE_WARM_GB": "lots"})
    assert result.returncode != 0 and not calls, (result.stdout, calls)
    result, calls = windows_source({"DUSK_REGRESS_WIN_FREE_COLD_GB": "45", "DUSK_REGRESS_WIN_FREE_WARM_GB": "12"})
    assert calls[1][1].endswith("$coldGb = '45'; $warmGb = '12'"), calls[1]

    # A guest clock hours off refuses the run before anything in the tree moves;
    # one inside the margin passes.
    result, calls = windows_source({"REGRESS_TEST_CLOCK_SKEW": str(3 * 3600)})
    assert result.returncode != 0 and [kind for kind, _ in calls] == ["clock"], (result.stdout, calls)
    assert "the guest's clock reads" in result.stdout and "this box's" in result.stdout, result.stdout
    assert "FAIL   vm-preflight" in result.stdout and "error: the guest's clock reads" in result.stdout.split("FAIL   vm-preflight", 1)[1], \
        result.stdout
    # The runner measures from the middle of its round trip to the guest, so
    # the seconds it prints move with how long that trip took.
    apart = re.search(r"the guest is (\d+) s \(3 h 00 min\) ahead", result.stdout)
    assert apart and abs(int(apart.group(1)) - 10800) < 30, result.stdout
    assert "set the guest's time zone to the host's" in result.stdout, result.stdout
    result, calls = windows_source({"REGRESS_TEST_CLOCK_SKEW": "-7200"})
    assert result.returncode != 0 and [kind for kind, _ in calls] == ["clock"], (result.stdout, calls)
    apart = re.search(r"the guest is (\d+) s \(2 h 00 min\) behind", result.stdout)
    assert apart and abs(int(apart.group(1)) - 7200) < 30, result.stdout
    result, calls = windows_source({"REGRESS_TEST_CLOCK_SKEW": "30"})
    assert result.returncode == 0, (result.stdout, result.stderr)

    # How the leg reads build.cmd's verdict on a build that did no work (the
    # verdict itself is built-check.ps1's, which runs only in the guest): exit
    # 87 is a stale build, which fails and skips what would test it; a warn:
    # line is a WARN and the run goes on.
    result, calls = windows_source({"REGRESS_TEST_STALE": "1"})
    assert result.returncode != 0 and "FAIL   build" in result.stdout, result.stdout
    assert "ninja did no work, but files the build reads changed" in result.stdout.split("FAIL   build", 1)[1], result.stdout
    assert [kind for kind, _ in calls][-2:] == ["build", "tidy"], calls
    for leg in ("mesa", "ctest-inventory", "ctest"):
        assert f"SKIP   {leg} " in result.stdout, (leg, result.stdout)
    result, calls = windows_source({"REGRESS_TEST_BUILT_UNKNOWN": "1"})
    assert result.returncode == 0 and "WARN   build" in result.stdout, result.stdout
    assert "ctest" in [kind for kind, _ in calls], ("a WARN build stopped the run", calls)
    # A warn: line from the preflight (a build folder removed for its future
    # stamps) is a WARN row, not a PASS, and the run goes on.
    result, calls = windows_source({"REGRESS_TEST_PREFLIGHT_WARN": "1"})
    assert result.returncode == 0 and "WARN   vm-preflight" in result.stdout, result.stdout
    assert "REMOVING" in result.stdout.split("WARN   vm-preflight", 1)[1], result.stdout
    assert "update" in [kind for kind, _ in calls], calls

    shutil.copyfile(repo / "scripts/regress/clean.sh", win_runners / "clean.sh")

    def windows_clean(*arguments, **overrides):
        win_trace.write_text("")
        result = subprocess.run(["/bin/bash", str(win_root / "scripts/regress.sh"), "clean", *arguments],
                                env=dict(win_environment, **overrides), capture_output=True,
                                text=True, timeout=20)
        return result, [line.split("\t", 1)[0] for line in win_trace.read_text().splitlines()]

    result, kinds = windows_clean("windows")
    assert result.returncode == 0 and kinds == ["clean"], (result.stdout, result.stderr, kinds)
    assert "[WARN] clean" in result.stdout and "marc@192.168.122.85: 2 removed, C:\\ 20.0 GB free" in result.stdout, result.stdout
    assert "warn: left alone, no .dusk-regress-run marker" in result.stdout, result.stdout
    result, kinds = windows_clean("windows", REGRESS_TEST_CLEAN_REFUSE="1")
    assert result.returncode == 1 and "[FAIL] clean" in result.stdout, result.stdout
    assert "has no .dusk-regress-tree marker" in result.stdout.split("[FAIL] clean", 1)[1], result.stdout
    held = open(locks / "windows.lock", "a")
    fcntl.flock(held, fcntl.LOCK_SH)
    try:
        result, kinds = windows_clean("windows")
        assert result.returncode == 1 and not kinds, ("a clean ran beside a live run", result.stdout, kinds)
        assert "a run on this box is using the windows guest" in result.stdout, result.stdout
    finally:
        held.close()
    result, kinds = windows_clean("nowhere")
    assert result.returncode != 0 and not kinds, (result.stdout, kinds)

    git("checkout", "-q", "--detach", base_sha)
    result, calls = windows_source({})
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert f"update.cmd {base_sha} {base_sha}; exit" in calls[2][1], calls[2]
    git("checkout", "-q", "--detach", head_sha)

    win_trace.write_text("")
    process = subprocess.Popen(
        ["/bin/bash", str(win_root / "scripts/regress.sh"), "windows-source"],
        env=dict(win_environment, REGRESS_TEST_BUILD_HANG="1"),
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        start_new_session=True,
    )
    hung = None
    try:
        marker = win_root / "build-ssh.pid"
        wait_for(lambda: marker.exists() and marker.read_text().strip())
        hung = int(marker.read_text())
        assert lock_is_held("windows"), "a running windows-source leg does not hold the windows host lock"
        kinds_before = len(win_trace.read_text().splitlines())
        refused = subprocess.run(["/bin/bash", str(win_root / "scripts/regress.sh"), "clean", "windows"],
                                 env=win_environment, capture_output=True, text=True, timeout=10)
        assert refused.returncode == 1 and "a run on this box is using the windows guest" in refused.stdout, \
            ("a clean ran beside a live windows-source run", refused.stdout, refused.stderr)
        assert len(win_trace.read_text().splitlines()) == kinds_before, "the refused clean reached the guest"
        # Ctrl-C reaches the whole foreground group.
        os.killpg(process.pid, signal.SIGINT)
        stdout, stderr = process.communicate(timeout=20)
        assert process.returncode == 130, (process.returncode, stdout, stderr)
        wait_for(lambda: not running(hung), "the Windows leg's ssh outlived the interrupt")
        kinds = [line.split("\t", 1)[0] for line in win_trace.read_text().splitlines()]
        assert kinds[-1] == "cancel", kinds
        assert "stopping the run in" in stdout, (stdout, stderr)
        assert "could not confirm" not in stdout + stderr, (stdout, stderr)
    finally:
        for pid in (hung, process.pid):
            if pid is not None and running(pid):
                try:
                    os.killpg(os.getpgid(pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
        process.wait()

    capture_root = root / "capture-leg"
    (capture_root / "docs/images").mkdir(parents=True)
    capture_tmp = capture_root / "tmp"
    capture_tmp.mkdir()
    capture_trace = capture_root / "trace"
    (capture_root / "docs/capture-screenshots.sh").write_text(
        "#!/usr/bin/env bash\n"
        f"printf '%s\\n%s\\n' \"$DUSK_CAPTURE_OUT\" \"$DUSK_CAPTURE_BIN\" >'{capture_trace}'\n"
        'mkdir -p "$DUSK_CAPTURE_OUT" && : >"$DUSK_CAPTURE_OUT/a.png"\n'
        'case "$CAPTURE_TEST_MODE" in\n'
        '  pass) echo "All 3 \u2705 figures are in $DUSK_CAPTURE_OUT." >&2 ;;\n'
        '  missing) printf "error: missing figure: %s\\n" b.png c.png >&2\n'
        '           echo "error: 2 of the 3 \u2705 figures are missing" >&2; exit 1 ;;\n'
        'esac\n'
    )
    capture_tools = capture_root / "bin"
    capture_tools.mkdir()
    for name in ("magick", "pipewire"):
        tool = capture_tools / name
        tool.write_text("#!/bin/sh\nexit 0\n")
        tool.chmod(0o755)
    capture_records = capture_root / "records.tsv"
    capture_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/capture.sh"
REPO_ROOT="$CAPTURE_TEST_ROOT"
REGRESS_PLATFORM=linux
trap regress_run_exit_hooks EXIT
regress_capture_leg /opt/under-test/DuskStudio
'''

    def capture_leg(mode, **extra):
        capture_records.write_text("")
        capture_trace.unlink(missing_ok=True)
        result = subprocess.run(
            ["bash", "-c", capture_harness],
            env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo),
                     DUSK_REGRESS_RECORD_FILE=str(capture_records),
                     CAPTURE_TEST_ROOT=str(capture_root), CAPTURE_TEST_MODE=mode,
                     TMPDIR=str(capture_tmp), PATH=f"{capture_tools}:{os.environ['PATH']}",
                     **extra),
            capture_output=True, text=True, timeout=10)
        assert result.returncode == 0, (result.stdout, result.stderr)
        rows = [line.split("\t") for line in capture_records.read_text().splitlines()]
        assert len(rows) == 1 and rows[0][2] == "capture-screenshots", rows
        out = Path(capture_trace.read_text().splitlines()[0]) if capture_trace.exists() else None
        return rows[0][1], rows[0][4], out

    status, note, out = capture_leg("pass")
    assert status == "PASS" and note == "3 figures", (status, note)
    assert out.parent.parent == capture_tmp, out
    assert capture_trace.read_text().splitlines()[1] == "/opt/under-test/DuskStudio"
    assert not out.parent.exists(), "a passing capture leg kept its scratch folder"

    status, note, out = capture_leg("missing")
    assert status == "FAIL" and "missing b.png, c.png" in note, (status, note)
    assert out.parent.is_dir() and f"output in {out.parent}" in note, note
    assert (out.parent / "capture.log").is_file()

    status, note, out = capture_leg("silent")
    assert status == "FAIL" and "summary line" in note, (status, note)

    status, note, out = capture_leg("pass", DUSK_REGRESS_REAL_AUDIO="1")
    assert status == "SKIP" and out is None, (status, note)
    assert not any((capture_root / "docs/images").iterdir()), "the capture leg wrote to docs/images"

    # The Mac goes back to its previous commit after a run. A submodule only the
    # tested commit has must not stay behind as an untracked checkout.
    host = root / "submodule-host"
    git_env = dict(child_environment, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
                   GIT_AUTHOR_NAME="regress", GIT_AUTHOR_EMAIL="regress@example.invalid",
                   GIT_COMMITTER_NAME="regress", GIT_COMMITTER_EMAIL="regress@example.invalid")

    def git(cwd, *args):
        return subprocess.run(["git", "-c", "protocol.file.allow=always", "-c", "init.defaultBranch=main",
                               *args], cwd=cwd, env=git_env, capture_output=True, text=True,
                              check=True).stdout.strip()

    for name in ("kept", "added"):
        origin = root / f"submodule-{name}"
        origin.mkdir()
        git(origin, "init", "-q")
        (origin / "file").write_text(name)
        git(origin, "add", "file")
        git(origin, "commit", "-q", "-m", name)
    host.mkdir()
    git(host, "init", "-q")
    git(host, "submodule", "add", "-q", str(root / "submodule-kept"), "external/kept")
    git(host, "commit", "-q", "-m", "previous")
    previous = git(host, "rev-parse", "HEAD")
    # git quotes this path in its default ls-tree output.
    added = "external/added n\u00e4me"
    git(host, "submodule", "add", "-q", str(root / "submodule-added"), added)
    git(host, "commit", "-q", "-m", "tested")
    tested = git(host, "rev-parse", "HEAD")
    git(host, "checkout", "-q", previous)
    assert (host / added / ".git").is_file(), "switching back left no checkout to clean up"
    assert git(host, "status", "--porcelain", "--ignore-submodules=all"), "the leftover is not untracked"
    drop = 'set -euo pipefail; source "$1/scripts/regress/common.sh"; regress_drop_added_submodules "$2"'
    for _ in range(2):
        result = subprocess.run(["bash", "-c", drop, "drop", str(repo), tested], cwd=host, env=git_env,
                                capture_output=True, text=True, timeout=10)
        assert result.returncode == 0, (result.stdout, result.stderr)
    assert not (host / added).exists(), "the added submodule's checkout stayed"
    assert (host / "external/kept/file").is_file(), "a submodule the previous commit has was removed"
    assert (host / ".git/modules" / added).is_dir(), "the added submodule's clone was removed"
    assert git(host, "status", "--porcelain", "--ignore-submodules=all") == "", "the tree is not clean"

    # The Mac clean, against a node home with one of everything it must
    # remove and everything it must leave. The live fixtures are Python, never
    # a copy of a system tool: a multi-call coreutils picks its tool from the
    # name it was started under, so a sleep copied to caffeinate can exit at
    # once and look like a process the clean ended.
    node = Path(tempfile.mkdtemp(prefix="dusk-node-", dir=root))
    slots = node / ".cache/dusk-regress"
    fixture_logs = root / "clean-fixtures"
    fixture_logs.mkdir()
    fixtures = {}
    pause = [sys.executable, "-c", "import time; time.sleep(3600)"]
    fixture_environment = dict(os.environ, DUSK_TEST_PAUSE=" ".join(pause[:2]))

    def start_fixture(name, argv, **options):
        with open(fixture_logs / f"{name}.err", "wb") as err:
            fixtures[name] = subprocess.Popen(argv, start_new_session=True, stdin=subprocess.DEVNULL,
                                              stdout=options.pop("stdout", subprocess.DEVNULL), stderr=err,
                                              env=fixture_environment, **options)
        return fixtures[name]

    # Names a fixture that is no longer running, how it ended and what it said.
    def gone(name, pid=None):
        process = fixtures[name]
        if running(pid or process.pid):
            return ""
        code = None if pid else process.poll()
        how = ("its end unknown" if code is None else f"killed by signal {-code}" if code < 0 else f"exit {code}")
        err = (fixture_logs / f"{name}.err").read_text(errors="replace").strip()
        return f"the {name} fixture (pid {pid or process.pid}) is gone, {how}" + (f": {err}" if err else "")

    def process_text(pid, name):
        try:
            return Path(f"/proc/{pid}/{name}").read_bytes().replace(b"\0", b" ").decode().strip()
        except (FileNotFoundError, ProcessLookupError):
            return ""

    clean_lock = None
    try:
        for name in ("regress-dead0001-111", "regress-nopid-222", "regress-live-333", "regress-orphan-555", "other"):
            (slots / name / "t").mkdir(parents=True)
        finished = subprocess.Popen(["true"])
        finished.wait()
        (slots / "regress-dead0001-111/pid").write_text(f"{finished.pid}\n")
        live = start_fixture("live", ["bash", "-c", '$DUSK_TEST_PAUSE "import time; time.sleep(3600)"; exit 0',
                                      "dusk-regress", "regress-live-333"])
        (slots / "regress-live-333/pid").write_text(f"{live.pid}\n")
        # A group whose leader is gone while what it started runs on: a run
        # killed before its exit trap, with its build still going.
        orphan_leader = start_fixture("orphan", ["bash", "-c", '$DUSK_TEST_PAUSE "import time; time.sleep(3600)" >/dev/null &\n'
                                                 'echo $!'], stdout=subprocess.PIPE)
        orphan_member = int(orphan_leader.communicate(timeout=5)[0])
        (slots / "regress-orphan-555/pid").write_text(f"{orphan_leader.pid}\n")
        (slots / "configure-016-selection.sh").write_text("not the runner's\n")
        (slots / "source-claim-111").write_text("regress-gone-1\n")
        (slots / "source-claim-222").write_text("regress-live-333\n")
        reporting = slots / "source-claim-333"
        reporting.write_text("regress-finished-1\nreporting\n")
        clean_lock = open(slots / "source-claim.lock", "a")
        fcntl.flock(clean_lock, fcntl.LOCK_EX)
        for name, marked in (("20261021-223044", False), ("20261115-123300", True), ("notes", False),
                             ("20261116-000001", True), ("20261116-000002", True), ("20261116-000003", True)):
            (node / "dusk-regress-pkg" / name).mkdir(parents=True)
            if marked:
                (node / "dusk-regress-pkg" / name / ".dusk-regress-run").write_text("run\n")
        checkout = node / "src/dusk-studio"
        (checkout / "build").mkdir(parents=True)
        git(checkout, "init", "-q")
        (checkout / "file").write_text("x\n")
        git(checkout, "add", "file")
        git(checkout, "commit", "-q", "-m", "base")
        for branch in ("regress-0123abcd", "regress-pkg-0123456789ab", "regress-feature", "regress-deadbeef"):
            git(checkout, "branch", branch)
        git(checkout, "worktree", "add", "-q", str(node / "src/dusk-studio-regress"), "regress-deadbeef")
        git(checkout, "checkout", "-q", "-b", "regress-a772befe")
        clean_root = root / "mac-clean"
        clean_runners = clean_root / "scripts/regress"
        (clean_runners / "mac").mkdir(parents=True)
        shutil.copyfile(repo / "scripts/regress.sh", clean_root / "scripts/regress.sh")
        for name in ("clean.sh", "common.sh", "mac/clean-node.sh"):
            shutil.copyfile(repo / "scripts/regress" / name, clean_runners / name)
        clean_bin = clean_root / "bin"
        clean_bin.mkdir()
        (clean_bin / "ssh").write_text("#!/usr/bin/python3\nimport subprocess,sys\n"
                                       "sys.exit(subprocess.run(['/bin/bash','-c',sys.argv[-1]]).returncode)\n")
        mounts = clean_root / "mounts.txt"
        (clean_bin / "mount").write_text(f"#!/bin/sh\ncat '{mounts}' 2>/dev/null\nexit 0\n")
        (clean_bin / "caffeinate").write_text(f"#!{sys.executable}\nimport time\ntime.sleep(3600)\n")
        for name in ("ssh", "mount", "caffeinate"):
            (clean_bin / name).chmod(0o755)
        # A group leader alive under the slot's pid, but not this run's; a live
        # caffeinate; a live pid a run listed; a disk image still mounted.
        recycled = start_fixture("recycled", pause)
        (slots / "regress-recycled-444" / "t").mkdir(parents=True)
        (slots / "regress-recycled-444/pid").write_text(f"{recycled.pid}\n")
        caffeinate = start_fixture("caffeinate", [str(clean_bin / "caffeinate")])

        def fixtures_down():
            return "; ".join(why for why in (gone("live"), gone("recycled"), gone("caffeinate"),
                                             gone("orphan", orphan_member)) if why)

        deadline = time.monotonic() + 5
        while not (process_text(live.pid, "cmdline").endswith(" dusk-regress regress-live-333")
                   and process_text(caffeinate.pid, "comm") == "caffeinate" and not fixtures_down()):
            assert time.monotonic() < deadline, ("the live fixtures did not come up", fixtures_down(),
                                                 process_text(live.pid, "cmdline"), process_text(caffeinate.pid, "comm"))
            time.sleep(0.01)
        time.sleep(0.5)
        assert not fixtures_down(), ("a live fixture ended as soon as it started", fixtures_down())
        pkg = node / "dusk-regress-pkg"
        (pkg / "20261116-000001/caffeinate.pid").write_text(f"{caffeinate.pid}\n")
        (pkg / "20261116-000002/pids").write_text(f"{recycled.pid}\n")
        (pkg / "20261116-000003/mnt").mkdir()
        mounts.write_text(f"/dev/disk9s1 on {pkg}/20261116-000003/mnt (hfs, local, read-only)\n")
        clean_environment = dict(git_env, HOME=str(node), PATH=f"{clean_bin}:{os.environ['PATH']}")

        def clean_mac():
            return subprocess.run(["/bin/bash", str(clean_root / "scripts/regress.sh"), "clean", "mac"],
                                  env=clean_environment, capture_output=True, text=True, timeout=30)

        before = sorted(slots.iterdir())
        result = clean_mac()
        assert result.returncode == 0 and "[WARN] clean" in result.stdout, (result.stdout, result.stderr)
        assert "warn: left alone, the claim lock" in result.stdout, result.stdout
        assert sorted(slots.iterdir()) == before, result.stdout
        (slots / "source-claim.lock").unlink()
        clean_lock.close()

        result = clean_mac()
        assert not fixtures_down(), ("a process the clean had to leave alone is gone", fixtures_down())
        # A live process group that is not running the slot's own run (a
        # reused pid) does not keep the slot; one whose leader is gone does.
        assert "with its leader gone: " in result.stdout and "regress-orphan-555" in result.stdout, result.stdout
        assert "removed the run folder" in result.stdout and "regress-recycled-444 (" in result.stdout, result.stdout
        assert result.returncode == 1 and "[FAIL] clean" in result.stdout, (result.stdout, result.stderr)
        assert "8 removed" in result.stdout, result.stdout
        assert "removed the source claim" in result.stdout and "source-claim-111" in result.stdout, result.stdout
        assert "warn: left alone, the claim" in result.stdout and "source-claim-222" in result.stdout, result.stdout
        assert "dusk-studio-regress is checked out on regress-deadbeef" in result.stdout, result.stdout
        for why in ("its caffeinate", "which it started, is alive", "still mounted"):
            assert f"error: left alone, " in result.stdout and why in result.stdout, (why, result.stdout)
        assert sorted(p.name for p in slots.iterdir()) == \
            ["configure-016-selection.sh", "other", "regress-live-333", "regress-orphan-555",
             "source-claim-222", "source-claim-333"], sorted(p.name for p in slots.iterdir())
        assert sorted(p.name for p in pkg.iterdir()) == \
            ["20261116-000001", "20261116-000002", "20261116-000003", "notes"]
        branches = git(checkout, "for-each-ref", "--format=%(refname:short)", "refs/heads").split()
        assert sorted(branches) == ["main", "regress-a772befe", "regress-deadbeef", "regress-feature"], branches
        assert (checkout / "build").is_dir() and "dusk-studio/build" in result.stdout, result.stdout

        for name in ("caffeinate", "recycled", "orphan"):
            os.killpg(fixtures[name].pid, signal.SIGKILL)
            fixtures[name].wait()
        wait_for(lambda: not running(orphan_member), "the orphan fixture's member outlived its group's kill")
        (slots / "source-claim.lock").touch()
        mounts.unlink()
        expired = time.time() - 660
        os.utime(reporting, (expired, expired))
        result = clean_mac()
        assert result.returncode == 0 and "[WARN] clean" in result.stdout, (result.stdout, result.stderr)
        assert "6 removed" in result.stdout and "checked out on regress-a772befe" in result.stdout, result.stdout
        assert "removed the claim lock" in result.stdout, result.stdout
        assert sorted(p.name for p in slots.iterdir()) == \
            ["configure-016-selection.sh", "other", "regress-live-333", "source-claim-222"]
        assert sorted(p.name for p in pkg.iterdir()) == ["notes"]
    finally:
        if clean_lock is not None:
            clean_lock.close()
        for process in fixtures.values():
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.wait()

    # The ownership checks are what keeps a clean off someone else's folder, so
    # each script that must carry one is held to it.
    source = repo / "scripts/regress/windows/source"
    preflight = (source / "preflight.ps1").read_text()
    for needle in ("'.dusk-regress-tree'", "'stamps'", "'regress\\env.cmd'", "Set-Content -LiteralPath $rgMarker",
                   "Test-RegressReparse $root"):
        assert needle in preflight, ("preflight.ps1 lost its ownership check", needle)
    assert preflight.index("Remove-RegressTree $leftover") < preflight.index("Get-RegressFree $root"), \
        "preflight measures the free space before it tidies"
    for needle in ("Get-RegressTree $root", "Remove-RegressTree $build", "LastWriteTimeUtc = $now"):
        assert needle in preflight, ("preflight lost its future-stamp handling", needle)
    assert preflight.index("Get-RegressTree $root") < preflight.index("Get-RegressFree $root"), \
        "preflight measures the free space before it removes a stale build"
    # PowerShell is not run here, so these hold the text to the guest-side
    # behaviour: an output seconds ahead already outlasts the checkout, so the
    # allowance is file-time granularity, not the 60 s clock margin; the walk
    # reaches paths past MAX_PATH; and a folder it could not list in or above
    # the build costs the build rather than passing unseen.
    assert "Get-RegressTree $root $now.AddSeconds(2)" in preflight, \
        "build outputs stamped seconds in the future are kept again"
    for needle in ("$future.Unlisted", "$buildPrefix.StartsWith($_ + '\\'", "could not be listed",
                   "-or $blind.Count -gt 0) {\n    if (-not (Remove-RegressTree $build))",
                   "(Get-RegressPlainPath $_.FullName).StartsWith($buildPrefix"):
        assert needle in preflight, ("preflight lost its handling of folders the walk could not list", needle)
    walk = (source / "inline-lib.ps1").read_text().split("function Get-RegressTree", 1)[1].split("\nfunction ", 1)[0]
    for needle in ("('\\\\?\\' + $path)", "$result.Unlisted.Add(", "New-Object IO.DirectoryInfo $path"):
        assert needle in walk, ("Get-RegressTree lost its long-path walk or its unlisted folders", needle)
    assert "catch { continue }" not in walk, "Get-RegressTree skips a folder it cannot list again"
    library = (repo / "scripts/regress/windows/lib.ps1").read_text()
    # The Windows snapshot pins how many GUI skips the policy names, and only a
    # Windows run reads it, so a skip added without it would surface there alone.
    gui_skips = library.split("function Get-RegressWindowsGuiSkips", 1)[1].split("\n}", 1)[0]
    gui_skip_count = len(re.findall(r"^\s+'gui\.[\w.]+' = '", gui_skips, flags=re.M))
    pinned = re.search(r"\$allowed\.Count -eq (\d+)\)", (repo / "tests/windows_regress_snapshot.ps1").read_text())
    assert pinned and int(pinned.group(1)) == gui_skip_count, \
        ("windows_regress_snapshot.ps1 pins a different number of Windows GUI skips than lib.ps1 names",
         pinned and pinned.group(1), gui_skip_count)
    snapshot = library.split("function Get-RegressSnapshotRows", 1)[1].split("\n# The Explorer launches", 1)[0]
    for needle in ("Get-RegressTree $dir", "$tree.Unlisted.Count -gt 0) { throw"):
        assert needle in snapshot, ("the profile snapshot lost its long-path walk or its unlisted folders", needle)
    assert "-Recurse" not in snapshot and "SilentlyContinue" not in snapshot, \
        "the profile snapshot walks with Get-ChildItem again, which skips paths past MAX_PATH unseen"
    check = (source / "built-check.ps1").read_text()
    for needle in ("diff --name-only $prev $Head", "build.ninja", "-t deps", "exit 87", "': rerun_cmake'",
                   "$forms['../' + $key]", '": phony`r`n"', "'(?m)^#[^\\n]*'"):
        assert needle in check, ("built-check.ps1 lost a part of its check", needle)
    assert check.count("Save-Built") == 2, "built-check.ps1 records the commit somewhere besides a pass"
    assert check.index("exit 87") < check.rindex("Save-Built"), "a stale build is recorded as built"
    build_cmd = (source / "build.cmd").read_text()
    win_ci = (repo / ".github/workflows/windows-tests.yml").read_text()
    cache = (source / "compiler-cache.ps1").read_text()
    assert "$env:SCCACHE_SERVER_PORT = '0'" in cache and "--start-server" in cache
    assert 'set /p "SCCACHE_SERVER_PORT="<"%TEMP%\\sccache.port"' in build_cmd
    version = re.search(r"sccache-v([0-9.]+)-x86_64", cache).group(1)
    assert f"version: v{version}" in win_ci and version in build_cmd
    for launcher in ("CMAKE_C_COMPILER_LAUNCHER", "CMAKE_CXX_COMPILER_LAUNCHER"):
        assert launcher in (source / "configure.cmd").read_text() and launcher in win_ci
    for runner in ((source / "ctest.cmd").read_text(), win_ci):
        assert "--output-on-failure --parallel 2" in runner
    assert "built-check.ps1" in build_cmd and 'stamps\\built-commit" echo %~1' in build_cmd, \
        "build.cmd no longer records a build that did work in the same call"
    clean_ps = (source / "clean.ps1").read_text()
    for needle in ("Test-Path -LiteralPath $rgMarker -PathType Leaf", "Remove-RegressTree $root '.dusk-regress-tree'",
                   "'.dusk-regress-run'", "Remove-RegressTree $run.FullName '.dusk-regress-run'"):
        assert needle in clean_ps, ("clean.ps1 lost its marker check", needle)
    lib = "\n".join(line for line in (source / "inline-lib.ps1").read_text().splitlines()
                    if not line.lstrip().startswith("#"))
    assert "rd /s /q" in lib and "Remove-Item" not in lib and "/MIR" not in lib, \
        "inline-lib.ps1 removes through links again"
    cleanup = (repo / "scripts/regress/windows/cleanup.ps1").read_text()
    assert "Remove-RegressTree $rgRoot '.dusk-regress-run'" in cleanup and "Remove-Item -Recurse" not in cleanup, \
        "cleanup.ps1 lost its marker-last removal"
    for name in ("install.ps1", "installed.ps1"):
        assert "Set-Content -Path \"$rgRoot\\.dusk-regress-run\"" in (repo / "scripts/regress/windows" / name).read_text(), \
            (name, "writes no run marker")
    # A folder run-cleanup kept holds what never reached the host, or Notepad's
    # saved session; the next run names it and leaves it to the clean.
    install = (repo / "scripts/regress/windows/install.ps1").read_text()
    assert install.count("Remove-RegressTree") == 1 and "Remove-RegressTree $rgRoot '.dusk-regress-run'" in install, \
        "install.ps1 removes an earlier run's folder again"
    assert "REGRESS-LEFT an earlier run's folder" in install, "install.ps1 does not name the earlier runs' folders it leaves"
    # Notepad's backup goes only once it is back where Notepad keeps it, and a
    # folder still holding it is kept by run-cleanup and by the clean.
    phase4 = (repo / "scripts/regress/windows/phase4-window-activation.ps1").read_text()
    assert "function Restore-WaNotepadState" in phase4, "phase 4 puts Notepad's session back with no check of each step"
    restore = phase4.split("function Restore-WaNotepadState", 1)[1].split("\n}\n", 1)[0]
    for needle in ("Remove-Item -LiteralPath $live -Recurse -Force -ErrorAction Stop",
                   "Copy-Item -LiteralPath $backup -Destination $live -Recurse -Force -ErrorAction Stop"):
        assert needle in restore, ("Restore-WaNotepadState goes on past a failed step", needle)
    assert restore.index("-Destination $live") < restore.index("Remove-Item -LiteralPath $backup"), \
        "Restore-WaNotepadState drops the backup before it is back"
    assert phase4.count("Copy-Item") == 2 and "$rgNotepadState $live" not in phase4, \
        "phase 4 puts Notepad's session back outside Restore-WaNotepadState"
    assert "phase4.done" in phase4 and "notepad-localstate\" -ErrorAction Stop" in phase4, \
        "phase 4 keeps a partial backup of Notepad's session"
    assert "elseif (Test-Path -LiteralPath \"$rgWaDir\\notepad-localstate\")" in cleanup, \
        "run-cleanup removes a folder that holds Notepad's backup"
    assert "if (Test-Path -LiteralPath \"$activation\\notepad-localstate\") {" in clean_ps, \
        "the clean removes a folder that holds Notepad's backup once phase 4 ended"
    assert "Get-CimInstance Win32_Process -ErrorAction Stop" in lib, \
        "a failed process query reads as an idle tree again"
    trap_at = check.find("\ntrap {")
    assert 0 < trap_at < check.index("ReadAllText"), "built-check.ps1 can record a commit after a failed read"
    assert "touch \"$HOME/$RUN/pids\"" in (repo / "scripts/regress/mac-package.sh").read_text() and \
        "/.dusk-regress-run" in (repo / "scripts/regress/mac-package.sh").read_text(), "mac-package.sh writes no run marker"
    assert "kill" not in (repo / "scripts/regress/mac/clean-node.sh").read_text().replace("killed", ""), \
        "clean-node.sh signals a process"

    # An Xvfb the helper started ends with the shell that started it, also when
    # that shell is killed with a signal it cannot trap.
    if shutil.which("Xvfb") and shutil.which("setpriv"):
        xvfb_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/xvfb.sh"
xvfb_session_start
echo "$XVFB_PID"
read -r _ || true
'''
        shell = subprocess.Popen(["bash", "-c", xvfb_harness], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 text=True, env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo)))
        started = ""
        try:
            started = shell.stdout.readline().strip()
            assert started.isdigit() and running(int(started)), ("the Xvfb helper started no server", started)
            shell.kill()
            shell.wait(timeout=10)
            wait_for(lambda: not running(int(started)), "an Xvfb outlived the killed shell that started it")
        finally:
            if shell.poll() is None:
                shell.kill()
            if started.isdigit() and running(int(started)):
                os.kill(int(started), signal.SIGTERM)

    # When this box has PowerShell, every guest script must parse.
    pwsh = shutil.which("pwsh")
    if pwsh:
        parse = root / "parse.ps1"
        parse.write_text(
            "$bad = 0\n"
            "foreach ($f in $args) {\n"
            "  $t = (Get-Content -Raw -LiteralPath $f) -replace '@@[A-Z]+@@', '1'\n"
            "  $e = $null\n"
            "  [void][System.Management.Automation.Language.Parser]::ParseInput($t, [ref]$null, [ref]$e)\n"
            "  foreach ($x in $e) { \"${f}: line $($x.Extent.StartLineNumber): $($x.Message)\"; $bad++ }\n"
            "}\n"
            "exit $bad\n")
        scripts_ps1 = sorted(str(p) for p in (repo / "scripts/regress/windows").rglob("*.ps1"))
        result = subprocess.run([pwsh, "-NoProfile", "-File", str(parse), *scripts_ps1],
                                capture_output=True, text=True, timeout=60)
        assert result.returncode == 0, ("a guest script does not parse", result.stdout, result.stderr)

    clock_harness = r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
child=""
trap 'if [[ -n "$child" ]]; then kill -9 "$child" 2>/dev/null || true; wait "$child" 2>/dev/null || true; fi' EXIT
bb_begin() { BB_SDIR="$CLOCK_ROOT/sandbox"; mkdir -p "$BB_SDIR"; }
bb_pipewire_clock_body() {
    sleep 300 &
    child=$!
    BB_PID[A]=$child
    BB_TAGS=(A)
    return "$CLOCK_STATUS"
}
bb_pipewire_clock_release() {
    if kill -0 "$child" 2>/dev/null; then exit 91; fi
    touch "$CLOCK_ROOT/reset"
}
leg_bb_pipewire_clock
'''
    for status in (0, 124):
        clock_root = root / f"clock-cleanup-{status}"
        clock_root.mkdir()
        result = subprocess.run(["bash", "-c", clock_harness], capture_output=True, text=True, timeout=10,
                                env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo),
                                         CLOCK_ROOT=str(clock_root), CLOCK_STATUS=str(status)))
        assert result.returncode == status, ("clock reset ran before the child was reaped", result)
        assert (clock_root / "reset").exists(), "clock reset was skipped"

    clock_env_root = root / "clock-environment"
    clock_env_root.mkdir()
    clock_app = clock_env_root / "app"
    clock_app.write_text("#!/bin/bash\n[[ ! -v PIPEWIRE_REMOTE ]] || exit 92\n" +
                        "printf '[PASS] device.pipewire_%s (fixture)\\n' " +
                        "longer_cycle_keeps_playing longer_cycle_keeps_recording rate_change_follows " +
                        "open_adopts_graph_rate " +
                        "longer_cycle_keeps_mastering deferred_rate_change_follows restart_reports_adopted_rate\n")
    clock_app.chmod(0o755)
    result = subprocess.run(["bash", "-c", r'''
set -euo pipefail
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/common.sh"
source "$DUSK_REGRESS_TEST_ROOT/scripts/regress/scenarios.sh"
BB_SDIR="$CLOCK_ROOT"
BB_DEADLINE=$((SECONDS + 10))
XVFB_DISPLAY=:0
SANDBOX_ENV=()
APP_BIN="$CLOCK_ROOT/app"
trap 'bb_end 0' EXIT
bb_pipewire_clock_body
'''], capture_output=True, text=True, timeout=15,
        env=dict(child_environment, DUSK_REGRESS_TEST_ROOT=str(repo), CLOCK_ROOT=str(clock_env_root),
                 PIPEWIRE_REMOTE="pipewire-0"))
    assert result.returncode == 0, ("private clock child inherited PIPEWIRE_REMOTE", result)

    idle_root = root / "idle-wakeups"
    idle_root.mkdir()
    idle_budget = idle_root / "budget.tsv"
    idle_first = idle_root / "first.tsv"
    idle_second = idle_root / "second.tsv"
    idle_table = idle_root / "table.tsv"
    budget_text = ("# header comment\n\nDuskDSP *\t2/block\nDuskMidiOut\t1001\n"
                   "DuskStudio\t100\ngone\t5\n")
    first_text = "1\t10\tDuskStudio\n2\t0\tDuskDSP 0\n3\t0\tDuskDSP 1\n4\t0\tDuskMidiOut\n"
    judge = 'source "$1/scripts/regress/idle-wakeups.sh"; shift; idle_wakeups_judge "$@"'

    def idle_judge(second, mode="check", budget=budget_text, first=first_text, table=idle_table):
        idle_budget.write_text(budget)
        idle_first.write_text(first)
        idle_second.write_text(second)
        # 48 kHz at a 480-frame quantum is 100 blocks a second; the window is 10 s.
        result = subprocess.run(
            ["bash", "-c", judge, "judge", str(repo), str(idle_budget), str(idle_first),
             str(idle_second), "10", "48000", "480", "250", "100", mode, str(table)],
            env=child_environment, capture_output=True, text=True, timeout=10)
        return result.returncode, result.stdout + result.stderr

    within = "1\t60\tDuskStudio\n2\t1000\tDuskDSP 0\n3\t1000\tDuskDSP 1\n4\t10000\tDuskMidiOut\n"
    rc, out = idle_judge(within)
    assert rc == 0, out
    assert "2/block (200/s)" in out and "cpu time 2.50 s over 10.0 s (25.0% of one core)" in out, out
    assert "hint: 'DuskStudio' could come down from 100 to 8" in out, out
    assert "'gone' is budgeted but did not run" in out, out
    assert "DuskDSP *\t2\t2000\t200.000\t2.0000\t" in idle_table.read_text(), idle_table.read_text()

    rc, out = idle_judge(within + "9\t3\tStranger\n")
    assert rc == 1 and "UNLISTED" in out and "'Stranger' is not in" in out, out
    rc, out = idle_judge(within.replace("4\t10000", "4\t10020"))
    assert rc == 1 and "OVER" in out, out
    rc, out = idle_judge(within.replace("3\t1000\tDuskDSP 1", "3\t1001\tDuskDSP 1"))
    assert rc == 1 and "OVER" in out, out

    rc, out = idle_judge(within, mode="update")
    assert rc == 0, out
    assert idle_budget.read_text() == ("# header comment\n\nDuskDSP *\t2/block\nDuskMidiOut\t1001\n"
                                       "DuskStudio\t8\n"), idle_budget.read_text()
    rc, out = idle_judge(within.replace("4\t10000", "4\t10020"), mode="update")
    assert rc == 1, out
    assert "DuskMidiOut\t1001\n" in idle_budget.read_text(), "--update raised a ceiling"
    rc, out = idle_judge(within + "9\t3\tStranger\n", mode="update")
    assert rc == 1 and "Stranger" not in idle_budget.read_text(), "--update added a name"

    # A thread that ends inside the window cannot hide an unlisted name, cannot
    # pass for a budgeted name that did not run, and fails no budgeted check.
    rc, out = idle_judge(within, first=first_text + "8\t5\tGhost\n")
    assert rc == 1 and "'Ghost' is not in" in out, out
    rc, out = idle_judge(within, first=first_text + "8\t5\tgone\n")
    assert rc == 0 and "'gone' is budgeted but did not run" not in out, out
    rc, out = idle_judge(within, mode="update", first=first_text + "8\t5\tgone\n")
    assert rc == 3 and "repeat the run" in out, out
    assert idle_budget.read_text() == budget_text, "--update rewrote the budget from a sample a thread ended in"

    # The non-device total sums every per-second name, here 5 + 1000, and leaves
    # the per-block DuskDSP out. It is never an idle name, and --update lowers it.
    total_budget = budget_text.replace("gone\t5\n", "(non-device total)\t1007\n")
    rc, out = idle_judge(within, budget=total_budget)
    assert rc == 0 and "non-device" in out and "1005.0" in out, out
    assert "'(non-device total)' is budgeted but did not run" not in out, out
    assert "#non_device_per_second\t1005.000" in idle_table.read_text(), idle_table.read_text()
    rc, out = idle_judge(within.replace("1\t60\tDuskStudio", "1\t90\tDuskStudio"), budget=total_budget)
    assert rc == 1 and "OVER" in out, out
    rc, out = idle_judge(within, mode="update", budget=total_budget.replace("\t1007\n", "\t2000\n"))
    assert rc == 0 and "(non-device total)\t1258\n" in idle_budget.read_text(), idle_budget.read_text()
    rc, out = idle_judge(within, budget=total_budget.replace("\t1007\n", "\t5/block\n"))
    assert rc == 2 and "not per block" in out, out

    for broken in ("DuskStudio\t08\n", "DuskStudio 5\n", "DuskStudio\t5\nDuskStudio\t6\n",
                   "DuskStudio\t5/frame\n", "DuskStudio\t-1\n"):
        rc, out = idle_judge(within, budget=broken)
        assert rc == 2, (broken, out)


    console_root = root / "console-budget"
    console_root.mkdir()
    console_budget = console_root / "budget.tsv"
    console_budget_text = "# header comment\n\nfull\t8\t30\nbank\t5\t30\ninteract\t12\t60\n"
    console_command = 'source "$1/scripts/regress/console-budget.sh"; shift; console_budget_judge "$@"'

    # The judged figure is main - frames_cpu + view_ms * rate / 10: here 2 + 1.5 * 3 = 6.5.
    def bench_line(state, view_ms=1.5, main=10.0, frames_cpu=8.0, fps=6.5):
        return (f"CONSOLE-BENCH state={state} strips=24 size=5120x1200 seconds=6.00 frames=39 fps={fps} "
                f"frame_ms=13.00 view_ms={view_ms} frames_cpu={frames_cpu} main={main} llvmpipe=180.00 "
                "render=190.00 process=200.00 threads=[main]:10.00\n")

    def console_judge(runs, budget=console_budget_text):
        console_budget.write_text(budget)
        for stale in console_root.glob("run*.txt"):
            stale.unlink()
        for index, run in enumerate(runs, 1):
            (console_root / f"run{index}.txt").write_text(run)
        result = subprocess.run(
            ["bash", "-c", console_command, "judge", str(repo), str(console_budget), str(console_root),
             str(len(runs))],
            env=child_environment, capture_output=True, text=True, timeout=10)
        return result.returncode, result.stdout + result.stderr

    def bench_run(full=1.5, bank=0.9, interact=1.5, extra=""):
        return (bench_line("full", full) + bench_line("bank", bank) + bench_line("interact", interact) + extra)

    rc, out = console_judge([bench_run()])
    assert rc == 0 and out.count(" ok") == 3 and "    6.50" in out, out
    # 2 + 2 * 3 = 8 passes; 2 + 2.1 * 3 = 8.3 does not.
    rc, out = console_judge([bench_run(full=2.0)])
    assert rc == 0, out
    rc, out = console_judge([bench_run(full=2.1)])
    assert rc == 1 and "OVER" in out, out
    # interact is judged at 60 frames a second: 2 + 1.7 * 6 = 12.2.
    rc, out = console_judge([bench_run(interact=1.7)])
    assert rc == 1 and "OVER" in out, out
    # A state is the lowest of its runs, so one disturbed run does not fail it.
    rc, out = console_judge([bench_run(full=2.1), bench_run(full=1.9)])
    assert rc == 0, out
    rc, out = console_judge([bench_run(extra=bench_line("other"))])
    assert rc == 1 and "UNLISTED" in out, out
    rc, out = console_judge([bench_line("full")])
    assert rc == 1 and "MISSING" in out, out
    rc, out = console_judge(["CONSOLE-BENCH state=full fps=30\n"])
    assert rc == 2, out
    for broken in ("full\t8\n", "full\t08\t30\n", "full 8 30\n", "full\t8\t30\nfull\t9\t30\n",
                   "full\t8\t0\n"):
        rc, out = console_judge([bench_run()], budget=broken)
        assert rc == 2, (broken, out)

print("regression runner: interrupt cleanup, runtime dirs under a long TMPDIR, the order of a release, "
      "capture leg, timing cache, Mac paths, "
      "missing app, Windows source leg, added submodule checkouts, the host locks, the host clean pass "
      "idle wake-up budgets, the perf ratchet, the console budget, and an Xvfb that ends with its shell"
      + ("" if shutil.which("pwsh") else "; no pwsh here, so the guest scripts were not parsed")
      + ("" if shutil.which("node") else "; no node here, so the text of the Mac's status board was not checked"))
