#!/usr/bin/env python3
"""Contract of scripts/regress/gui_parts.py: the parts of the window suite add
up to the whole suite, and nothing that went wrong in one of them gets lost.
A fake app stands in for the real one."""

import importlib.util
import json
import os
import pathlib
import stat
import subprocess
import sys
import tempfile
import time

REPO = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
SCRIPT = REPO / "scripts/regress/gui_parts.py"
spec = importlib.util.spec_from_file_location("gui_parts", SCRIPT)
gui_parts = importlib.util.module_from_spec(spec)
sys.dont_write_bytecode = True
spec.loader.exec_module(gui_parts)

LIST = """device.list_all [device]
engine.starts
session.mint [helper,session]
gui.first [gui]
gui.helper_mint [gui,helper]
gui.budget [gui,renderer-budget]
gui.long
gui.second [gui, panel]
gui.third
gui.fourth
gui.fifth
"""
ENGINE_CASES = ["device.list_all", "engine.starts"]
CASES = ["gui.first", "gui.budget", "gui.long", "gui.second", "gui.third", "gui.fourth", "gui.fifth"]

# Behaviour per case comes from <state>/<case>: "fail" always fails, "once" fails
# the first time, "die" ends the app, "dirty" passes and then fails on its dirt,
# "cut" fails and on its own passes in an app that ends before its summary,
# "skip" skips, "skip-once" and "skip-fail" pass and fail on the second try,
# "crash" fails once in an app that then dies on its way out, "hang" never ends.
FAKE_APP = r'''
import os, pathlib, sys, time
spec, log, seconds = sys.argv[1:]
state = pathlib.Path(os.environ["FAKE_STATE"])
names = pathlib.Path(spec).read_text().removeprefix("gui:").split(",")
# A file per run: two apps that append to one can write over each other on Windows
(state / "runs" / f"{time.time_ns()}-{os.getpid()}").write_text(",".join(names))
out, counts = open(log, "w", encoding="utf-8-sig"), [0, 0, 0]
if (state / "dead-start").exists():
    (state / "dead-start").unlink()
    sys.exit(141)
for name in names:
    mode = (state / name).read_text() if (state / name).exists() else "pass"
    print("[RUN] " + name, file=out)
    if mode == "die":
        out.close()
        sys.exit(139)
    if mode in ("once", "skip-once", "crash"):
        (state / name).write_text("pass")
    if mode == "skip-fail":
        (state / name).write_text("fail")
    if mode == "hang":
        (state / "hanging").touch()
        time.sleep(60)
    if mode == "cut" and len(names) == 1:
        print(f"[PASS] {name} (7 ms)", file=out)
        sys.exit(0)
    if mode in ("fail", "once", "cut", "crash"):
        print(f"[FAIL] {name}: it broke (12 ms)", file=out); counts[1] += 1
    elif mode.startswith("skip"):
        print(f"[SKIP] {name}: not here", file=out); counts[2] += 1
    elif mode == "dirty":
        print(f"[PASS] {name} (7 ms)\n[DIRTY] {name}: a panel stayed\n"
              f"[FAIL] {name}: left the window dirty: a panel stayed", file=out); counts[1] += 1
    else:
        print(f"[PASS] {name} (7 ms)", file=out); counts[0] += 1
print("=== scenarios: %d pass, %d fail, %d skip ===" % tuple(counts), file=out)
out.close()
sys.exit(139 if mode == "crash" else 1 if counts[1] else 0)
'''


def prepare(root, part="1/1", instances=1, rerun=True, suite="window", skips=None, **modes):
    state = pathlib.Path(tempfile.mkdtemp(dir=root))
    for name, mode in modes.items():
        (state / name.replace("gui_", "gui.", 1)).write_text(mode)
    (state / "list").write_text(LIST)
    (state / "app.py").write_text(FAKE_APP)
    (state / "runs").mkdir()
    (state / "times").write_text("gui.long\t9000\ngui.first\t1000\n")
    command = [sys.executable, str(SCRIPT), "run", "--suite", suite, "--list", str(state / "list"), "--part", part,
               "--times", str(state / "none"), "--times", str(state / "times"),
               "--instances", str(instances), "--budget", "20", "--out", str(state / "out"),
               "--record", str(state / "kept" / "times")]
    command += ["--rerun-failed"] if rerun else []
    command += ["--skips", skips] if skips else []
    return state, [*command, "--", sys.executable, str(state / "app.py")], dict(os.environ, FAKE_STATE=str(state))


def run(root, **options):
    state, command, environment = prepare(root, **options)
    done = subprocess.run(command, env=environment, timeout=60)
    runs = [file.read_text() for file in sorted((state / "runs").iterdir())]
    return (done.returncode, json.loads((state / "out/result.json").read_text()),
            (state / "out/all.log").read_text(), runs, state)


def faults(*reports, skips=None, count=len(CASES), system="linux"):
    return gui_parts.check(list(reports), system, skips or {}, count)


def main():
    cases, timed = gui_parts.read_catalog(LIST)
    assert cases == CASES and timed == {"gui.budget"}, (cases, timed)
    assert gui_parts.read_catalog(LIST, "engine") == (ENGINE_CASES, set())

    # Every split covers the suite once, in suite order within an instance, and
    # the longest case does not share its part while another part is idle.
    times = {"gui.long": 9000, "gui.first": 1000}
    for parts in range(1, 8):
        for instances in (1, 2):
            seen = []
            for part in range(1, parts + 1):
                groups, alone = gui_parts.deal_part(cases, timed, times, part, parts, instances)
                assert instances == 2 or not alone
                assert "gui.budget" not in sum(groups, []) or instances == 1
                for names in (*groups, alone):
                    assert names == sorted(names, key=cases.index), names
                    seen += names
            assert sorted(seen) == sorted(cases), (parts, instances, seen)
    assert gui_parts.deal(["gui.first", "gui.second", "gui.long"], times, 2) \
        == [["gui.long"], ["gui.first", "gui.second"]]
    for instances in (1, 2):
        busy = [gui_parts.deal_part(cases, timed, times, part, 2, instances, (1, 900)) for part in (1, 2)]
        assert not any(sum(busy[0][0], [])) and not busy[0][1], busy
        assert sorted(sum(busy[1][0], []) + busy[1][1]) == sorted(cases), busy
        assert gui_parts.deal_part(cases, timed, times, 1, 1, instances, (2, 900)) \
            == gui_parts.deal_part(cases, timed, times, 1, 1, instances)

    with tempfile.TemporaryDirectory() as root:
        code, whole, log, runs, state = run(root)
        assert code == 0 and not faults(whole), (code, faults(whole))
        assert runs == [",".join(CASES)] and log.endswith("=== scenarios: 7 pass, 0 fail, 0 skip ===\n"), log
        assert gui_parts.read_times([state / "kept/times"]) == dict.fromkeys(CASES, 7)

        # Two instances: the frame-rate case runs after both, with nothing beside it.
        code, both, log, runs, _ = run(root, instances=2)
        assert code == 0 and runs[-1] == "gui.budget" and len(runs) == 3, runs
        assert not faults(both) and "=== scenarios: 7 pass, 0 fail, 0 skip ===" in log

        halves = [run(root, part=f"{n}/2")[1] for n in (1, 2)]
        assert not faults(*halves), faults(*halves)
        assert any("results came from [2]" in f for f in faults(halves[1]))
        assert any("was in no part" in f for f in faults(halves[1]))
        assert any("reported twice" in f for f in faults(halves[0], halves[0], halves[1]))
        lost = json.loads(json.dumps(halves[0]))
        lost["results"].pop()
        assert any("has no result" in f for f in faults(lost, halves[1]))
        assert any("lib.ps1 counts 8" in f for f in faults(*halves, count=8))

        # A failure stays one, on its own too; one that then passes is named.
        code, broken, log, runs, _ = run(root, gui_long="fail")
        assert code != 0 and runs == [",".join(CASES), "gui.long"], runs
        assert faults(broken) == ["gui.long failed: it broke; on its own: it broke"], faults(broken)
        code, shaky, log, runs, _ = run(root, gui_long="once")
        assert code == 0 and not faults(shaky) and shaky["unsteady"] == [{"case": "gui.long", "first": "it broke"}]
        assert "[UNSTEADY] gui.long" in log and "gui.long" in gui_parts.summary_text([shaky], "linux", [])
        code, once, _, runs, _ = run(root, gui_long="once", rerun=False)
        assert code != 0 and len(runs) == 1 and faults(once), "a run without --rerun-failed tried again"
        code, cut, _, runs, _ = run(root, gui_long="cut")
        assert code != 0 and len(runs) == 2 and faults(cut) and not cut["unsteady"], "a cut-off second try counted"
        code, dirty, _, _, _ = run(root, gui_long="dirty")
        assert code != 0 and any("left the window dirty" in f for f in faults(dirty)), faults(dirty)

        # The case passes on its own, the crash behind it stays.
        code, crashed, _, runs, _ = run(root, gui_fifth="crash")
        assert code != 0 and len(runs) == 2 and crashed["unsteady"], runs
        assert faults(crashed) == ["part 1: every case reported, then the app ended with status 139"], faults(crashed)

        # A skip that is not on the list gets a second try, a listed one does not.
        code, stalled, _, runs, _ = run(root, skips="linux", gui_third="skip-once")
        assert code == 0 and runs[1:] == ["gui.third"] and not faults(stalled), faults(stalled)
        assert stalled["unsteady"] == [{"case": "gui.third", "first": "not here"}], stalled["unsteady"]
        code, stalled, _, runs, _ = run(root, skips="linux", gui_third="skip")
        assert len(runs) == 2 and faults(stalled) == ["gui.third skipped, which linux must not: not here"], runs
        code, stalled, _, runs, _ = run(root, skips="linux", gui_third="skip-fail")
        assert code != 0 and faults(stalled) == ["gui.third failed: it broke"], faults(stalled)

        # More failures than chance explains get no second try.
        code, _, _, runs, _ = run(root, **{name.replace(".", "_"): "once" for name in CASES[:6]})
        assert code != 0 and len(runs) == 1, runs

        # A dead app fails the suite, and its later cases still run.
        code, dead, log, runs, _ = run(root, gui_budget="die")
        assert code != 0 and runs == [",".join(CASES), ",".join(CASES[2:])], runs
        assert any("status 139 in or before gui.budget" in f for f in faults(dead)), faults(dead)
        assert "=== scenarios: " not in log

        # One that dies before its first case ran nothing and is started again.
        code, again, _, runs, _ = run(root, **{"dead-start": "x"})
        assert code == 0 and len(runs) == 2 and again["restarted"] == ["instance1 (status 141)"], again
        assert "- part 1, instance1 (status 141)" in gui_parts.summary_text([again], "linux", [])

        # The suite without a window: its own cases, by name, and no count to meet.
        code, engine, log, runs, _ = run(root, suite="engine")
        assert code == 0 and runs == [",".join(ENGINE_CASES)] and "2 pass, 0 fail, 0 skip" in log, runs
        assert not faults(engine, count=None)

        # A stop ends the apps too, also while one runs from the main thread, as the
        # frame-rate case does after both instances. Windows has no signal to catch.
        for instances, hanging in ((1, "gui_long"), (2, "gui_budget")) if os.name == "posix" else ():
            state, command, environment = prepare(root, instances=instances, **{hanging: "hang"})
            stopped = subprocess.Popen(command, env=environment)
            deadline = time.monotonic() + 20
            while not (state / "hanging").exists() and time.monotonic() < deadline:
                time.sleep(0.02)
            stopped.terminate()
            assert stopped.wait(timeout=20) == 143, stopped.returncode
            deadline = time.monotonic() + 10
            while (alive := subprocess.run(["pgrep", "-f", str(state / "app.py")], capture_output=True).stdout) \
                    and time.monotonic() < deadline:
                time.sleep(0.02)
            assert not alive, "a stopped part left its app running"

        # A skip needs its place on the list, its exact reason, and to happen.
        code, skipped, _, _, _ = run(root, gui_third="skip")
        assert code == 0 and faults(skipped) == ["gui.third skipped, which linux must not: not here"]
        assert not faults(skipped, skips={"gui.third": "not here"})
        assert any("another reason" in f for f in faults(skipped, skips={"gui.third": "other"}))
        assert any("has to leave the list" in f for f in faults(whole, skips={"gui.third": "not here"}))
        assert any("does not have" in f for f in faults(whole, skips={"gui.gone": "x"}))

        # Windows has no LV2 host and no PipeWire, so no case needs a place on the list
        # to skip for want of one there. Elsewhere, or for another fixture, it does.
        def skipping(reason):
            rows = [dict(row, detail=reason) if row["case"] == "gui.third" else row for row in skipped["results"]]
            return dict(skipped, results=rows)
        for reason in ("missing fixture: any_case.lv2", "built without the native LV2 host",
                       "built without the native PipeWire backend"):
            assert not faults(skipping(reason), system="windows"), reason
            assert faults(skipping(reason)) == [f"gui.third skipped, which linux must not: {reason}"]
        for reason in ("missing fixture: any_case.clap", "missing fixture: any_case.lv2 and more"):
            assert faults(skipping(reason), system="windows") == [f"gui.third skipped, which windows must not: {reason}"]

    windows = gui_parts.read_skips("windows")
    assert len(windows) > 40 and windows["gui.alert_real_picks"] == "requires a driver sending real pointer input"
    for system in ("windows", "windows-engine"):
        absent = gui_parts.absent_reason(system)
        assert not [name for name, reason in gui_parts.read_skips(system).items() if absent.match(reason)], \
            f"{system} lists a skip its missing LV2 host or PipeWire already allows"
    assert gui_parts.catalog_count() > 400
    for system in ("linux", "mac", "linux-engine", "mac-engine", "windows-engine"):
        assert gui_parts.read_skips(system), system
    known = gui_parts.read_times([REPO / "tools/gui-case-times.tsv"])
    assert len(known) > 400, "tools/gui-case-times.tsv lost its times"
    if os.name == "posix":
        for script in ("scripts/regress/gui_parts.py", "scripts/regress/mac-gui-part.sh"):
            assert (REPO / script).stat().st_mode & stat.S_IXUSR, f"{script} is not executable"
    print("gui parts: ok")


main()
