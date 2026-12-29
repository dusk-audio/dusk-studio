"""Exercise the Mac permission step with an isolated desktop and SSH stand-in."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from unittest import mock

repo = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(repo / "scripts/regress"))
from real_input_host import Failure, MacDesktop, Pictures, Runner, SYSTEMS


with tempfile.TemporaryDirectory(prefix="dusk-microphone-") as scratch:
    root = Path(scratch).resolve()
    app = root / "Build 'test' $dir/DuskStudio.app"
    binary = app / "Contents/MacOS/DuskStudio"
    binary.parent.mkdir(parents=True)

    def stub(path, script):
        path.write_text("#!/bin/bash\nset -eu\n" + script)
        path.chmod(0o755)

    stub(binary, 'echo "$$" >"$TRACE/app"\nexec sleep 20\n')
    stub(root / "ssh", 'exec /bin/bash -c "${@: -1}"\n')
    stub(root / "clang", r'''
grep -q responsibility_spawnattrs_setdisclaim
printf '#!/bin/bash\nexec "$@"\n' >"${@: -1}"
chmod +x "${@: -1}"
''')
    stub(root / "osascript", r'''
if [[ "$3" == -e ]]; then
    [[ "$4" == *"activateWithOptions"* && "$4" == *"$(cat "$TRACE/app")"* ]]
    echo yes >"$TRACE/active"
    exit 0
fi
[[ "$1 $2" == '-l JavaScript' && "$3" == */allow-prompts.js && "$5" == "$BINARY" ]]
grep -q 'validationApplication(pid, executable)' "$3"
echo "$$" >"$TRACE/handler"
cat "$4" >"$TRACE/watched"
for i in {1..100}; do
    if [[ -s "$TRACE/app" ]]; then break; fi
    sleep 0.01
done
[[ "$(cat "$TRACE/app")" == "$(cat "$TRACE/watched")" ]]
if [[ "$DECISION" == ambiguous ]]; then
    echo "Another Dusk Studio instance makes prompt ownership ambiguous" >&2
    exit 1
fi
echo '{"action":"watching"}' >&2
echo '{"action":"allow","service":"microphone"}' >&2
exec sleep 20
''')
    stub(root / "log", r'''
pid="$(cat "$TRACE/app")"
[[ "$*" == *"msgID=$pid."* ]]
if [[ "$DECISION" == interrupted ]]; then kill -HUP "$PPID"; fi
echo "AUTHREQ_CTX: msgID=$pid.1, service=kTCCServiceMicrophone,"
echo "AUTHREQ_RESULT: msgID=$pid.1, authValue=$DECISION"
''')
    desktop = MacDesktop.__new__(MacDesktop)
    desktop.ssh = [str(root / "ssh")]
    desktop.pictures = Pictures(False)
    desktop.pictures.begin(root)
    env = {"DUSK_REAL_INPUT_APP": str(app), "DUSK_REAL_INPUT_FIXTURES": str(root)}
    for decision in ("2", "0", "ambiguous", "interrupted"):
        for name in ("app", "handler", "watched", "prompts.log"):
            (root / name).unlink(missing_ok=True)
        with mock.patch.dict(os.environ, PATH=f"{root}:{os.environ['PATH']}", TMPDIR=str(root),
                             TRACE=str(root), BINARY=str(binary), DECISION=decision):
            try:
                desktop.prepare(env)
                assert decision == "2", "denied microphone reported as allowed"
            except Failure as exc:
                assert decision != "2", exc
        assert int((root / "watched").read_text()) == int((root / "app").read_text())
        log = (root / "prompts.log").read_text()
        if decision == "ambiguous":
            assert "ambiguous" in log and '"action":"allow"' not in log
        else:
            assert '"action":"allow"' in log
        if decision == "0":
            assert "microphone is denied" in log
        if decision == "interrupted":
            assert "stopped before the microphone decision" in log
        for name in ("app", "handler"):
            pid = int((root / name).read_text())
            assert not Path(f"/proc/{pid}").exists(), f"{name} still running"
        assert not list(root.glob("dusk-mic.*")), "remote profile was left behind"

    # A failed SSH start must never fall back to a second, unbounded SSH call.
    with mock.patch("subprocess.run", side_effect=subprocess.TimeoutExpired("ssh", 90)) as stalled:
        try:
            desktop.prepare(env)
        except Failure:
            pass
        else:
            raise AssertionError("the SSH session timed out but the microphone passed")
        assert stalled.call_count == 1 and stalled.call_args.kwargs["timeout"] == 90

    stub(binary, r'''
echo "$$" >"$TRACE/app"
[[ "$DUSKSTUDIO_RUN_SCENARIOS" == gui:gui.test && "$DUSKSTUDIO_REAL_INPUT_DRIVER" == mac ]]
[[ "$DUSKSTUDIO_FIXTURE_DIR" == "$TRACE" ]]
for i in {1..500}; do
    if [[ -s "$TRACE/active" ]]; then
        echo "[PASS] gui.test (1 ms)"
        echo "=== scenarios: 1 pass, 0 fail, 0 skip ==="
        exit 0
    fi
    sleep 0.01
done
exit 2
''')
    (root / "prompts.log").write_text("microphone\n")
    args = SimpleNamespace(work=root, host="fake", system="mac", app=str(app), fixtures=str(root), pictures=False)
    with mock.patch.dict(SYSTEMS, mac=mock.Mock()), mock.patch.dict(
            os.environ, PATH=f"{root}:{os.environ['PATH']}", TMPDIR=str(root), TRACE=str(root),
            BINARY=str(binary), DISPLAY="none", DECISION="2"):
        runner = Runner(args)
        for index in range(2):
            for name in ("app", "active", "handler", "watched"):
                (root / name).unlink(missing_ok=True)
            done, trouble = runner.run(f"hands-on-{index}", ["gui.test"])
            assert not trouble and not done.missing(), (trouble, done.log)
            assert (root / "active").exists()
            assert int((root / "watched").read_text()) == int((root / "app").read_text())
            for name in ("app", "handler"):
                assert not Path(f"/proc/{int((root / name).read_text())}").exists()
        log = (root / "prompts.log").read_text()
        assert log.startswith("microphone\n") and log.count('"action":"allow"') == 2, log

        # A complete app summary alone must not certify the permission step.
        stub(root / "ssh", 'echo "[PASS] gui.test (1 ms)"\necho "=== scenarios: 1 pass, 0 fail, 0 skip ==="\n')
        done, trouble = runner.run("lost-log", ["gui.test"])
        assert not done.missing() and "permission" in trouble

        # EOF can stop a child in the middle of writing its PID. Check the
        # supervisor's whole group, including children that never ran a line.
        stub(root / "ssh", r'''
head -1 | setsid --wait /bin/bash -c 'echo "$$" >"$TRACE/group"; exec /bin/bash -c "$1"' supervisor "${@: -1}"
''')
        stub(binary, 'exec sleep 20\n')
        stub(root / "osascript", r'''
if [[ "$3" == -e ]]; then touch "$TRACE/active"; exit 0; fi
echo '{"action":"watching"}'
exec sleep 20
''')
        (root / "active").unlink(missing_ok=True)
        done, trouble = runner.run("lost-contact", ["gui.test"])
        assert trouble and not (root / "active").exists()
        assert "The driver disconnected" in (root / "lost-contact/mac/app.err").read_text()
        group = int((root / "group").read_text())
        try:
            os.killpg(group, 0)
        except ProcessLookupError:
            pass
        else:
            raise AssertionError(f"disconnected supervisor left processes in group {group}")
        assert not list(root.glob("dusk-mic.*"))

    # The installed app must use the same PID-bound helper as the build.
    package = (repo / "scripts/regress/mac-package.sh").read_text()
    assert "vnc click" not in package and "MIC_ALLOW" not in package

    def package_function(name):
        start = package.index(f"\n{name}() {{")
        return package[start:package.index("\n}\n\n", start) + 2]

    script = r'''
set -euo pipefail
REPO_ROOT=$1 RUN_DIR=$2 WA_ONLY=$3 DECISION=$4
source "$REPO_ROOT/scripts/regress/common.sh"
MAC_HOST=air MAC_TREE=tree MAC_HOME=/Users/test VNC_PYTHON=python3 FIXTURES_READY=1
WA_ROWS=(window-activation:launch)
real_input_host() {
    [[ "$*" == "python3 mac air /Applications/DuskStudio.app /Users/test/tree/tests/fixtures --microphone-only" ]] || return 2
    [[ "$REAL_INPUT_WORK" == "$RUN_DIR/microphone" ]] || return 2
    mkdir -p "$REAL_INPUT_WORK"
    [[ "$DECISION" != missing ]] || return 0
    echo '{"action":"watching","pid":22}' >"$REAL_INPUT_WORK/prompts.log"
    [[ "$DECISION" == allowed ]]
}
leg_scenarios_headless() { echo RAN-engine; }
leg_scenarios_gui() { echo RAN-gui; }
leg_window_activation() { echo RAN-activation; }
''' + package_function("leg_mic_permission") + package_function("regress_last_passed") + package_function("run_suites")
    for only in ("0", "1"):
        for decision in ("allowed", "denied", "missing"):
            result = subprocess.run(["bash", "-c", script + "\nrun_suites", "bash", str(repo),
                                     str(root / f"package-{only}-{decision}"), only, decision],
                                    check=True, text=True, capture_output=True, timeout=10)
            assert ("RAN-activation" in result.stdout) == (decision == "allowed"), result.stdout
            assert ("RAN-gui" in result.stdout) == (only == "0" and decision == "allowed"), result.stdout
            assert ("[FAIL] mic-permission" in result.stdout) == (decision != "allowed"), result.stdout

    watcher = r'''
set -euo pipefail
source "$1/scripts/regress/common.sh"
RUN_DIR=$2 WATCH_SINCE=start DECISION=$3
mkdir "$RUN_DIR"
mac_run() {
    [[ "$DECISION" != lost ]] || return 1
    if [[ "$DECISION" == unexpected ]]; then
        echo 'AUTHREQ_PROMPTING: msgID=22.1, service=kTCCServiceSystemPolicyDocumentsFolder, binary_path=/Applications/DuskStudio.app/Contents/MacOS/DuskStudio'
    fi
    echo "regress:since now"
}
sleep() { command sleep 0.01; }
''' + package_function("prompt_watch") + package_function("start_watcher") + package_function("prompts_leg")
    for decision in ("normal", "lost", "unexpected"):
        result = subprocess.run(["bash", "-c", watcher + "\nstart_watcher\nprompts_leg", "bash", str(repo),
                                 str(root / f"watch-{decision}"), decision],
                                check=True, text=True, capture_output=True, timeout=5)
        assert ("[FAIL] privacy-prompts" in result.stdout) == (decision != "normal"), result.stdout

    home = root / "package home"
    tree = home / "tree"
    config = tree / "scripts/regress/mac/configure.sh"
    config.parent.mkdir(parents=True)
    (home / "run").mkdir()
    (home / "src/DAF").mkdir(parents=True)
    (tree / "DAF_REV").write_text("b" * 40 + "\n")
    stub(home / "mac-configure.sh", r'''
cd ~/src/dusk-studio
[[ "$PWD" == "$REGRESS_SOURCE" && "$REGRESS_DAF" == "$HOME/src/DAF" ]]
[[ "$*" == "$HOME/tree/build-tests -DDUSKSTUDIO_NATIVE_LV2=ON -DDAF_PATH=$HOME/src/DAF -UDUSK_PLUGINS_PATH -DDUSKSTUDIO_BUILD_TESTS=ON" ]]
echo configured
''')
    stub(config, '"$REGRESS_CONFIGURE" "$1" -DDUSKSTUDIO_NATIVE_LV2=ON "${@:2}"\n')
    stub(home / "git", r'''
case "$*" in
    *status*) [[ "$TEST_MODE" != dirty ]] || echo modified ;;
    *rev-parse*) [[ "$TEST_MODE" == wrong ]] && echo wrong || cat "$HOME/tree/DAF_REV" ;;
    *) exit 2 ;;
esac
''')
    fixture_script = r'''
set -euo pipefail
source "$1/scripts/regress/common.sh"
export TREE=tree RUN=run HOME=$2 PATH="$2:$PATH" TEST_MODE=$3
mac_run() { bash -euo pipefail; }
''' + package_function("leg_configure_fixtures") + package_function("mac_fixture_leg")

    def fixture_check(leg, mode):
        return subprocess.run(["bash", "-c", fixture_script + "\n" + leg, "bash", str(repo), str(home), mode],
                              capture_output=True, text=True, timeout=5)

    for mode in ("ready", "dirty", "wrong", "missing"):
        if mode == "missing":
            config.unlink()
        result = fixture_check("leg_configure_fixtures", mode)
        assert (result.returncode == 0) == (mode == "ready"), (mode, result)
        assert ("configured" in result.stdout) == (mode == "ready"), (mode, result)
    table = tree / "src/engine/scenario/ScenarioFixtures.cpp"
    table.parent.mkdir(parents=True)
    table.write_text('    { "test.lv2", "tests/test.lv2" },\n')
    bundle = tree / "build-tests/tests/test.lv2"
    bundle.mkdir(parents=True)
    (bundle / "manifest.ttl").write_text("    lv2:binary <test_fixture.so> ;\n")
    assert "[FAIL] scenario-fixtures" in fixture_check("mac_fixture_leg", "empty").stdout
    (bundle / "test_fixture.so").write_text("built")
    assert "[PASS] scenario-fixtures" in fixture_check("mac_fixture_leg", "built").stdout
