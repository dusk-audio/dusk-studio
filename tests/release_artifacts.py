#!/usr/bin/env python3
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile


repo = Path(sys.argv[1]).resolve()


def executable(path, contents):
    path.write_text(contents)
    path.chmod(0o755)


def package_macos(root):
    scripts = root / "scripts"
    scripts.mkdir(parents=True)
    shutil.copyfile(repo / "scripts/package-macos.sh", scripts / "package-macos.sh")
    entitlements = root / "packaging/macos/entitlements.plist"
    entitlements.parent.mkdir(parents=True)
    entitlements.write_text("fixture entitlements\n")
    build = root / "build with spaces"
    app = build / "DuskStudio_artefacts/Release/DuskStudio.app"
    app.mkdir(parents=True)
    old = build / "dusk-studio-0.0.0-macOS-arm64.dmg"
    old.write_text("stale package\n")
    mocks = root / "bin"
    mocks.mkdir()
    executable(mocks / "codesign", f"#!{sys.executable}\n" + """
import json, os, sys
with open(os.environ['PACKAGE_TEST_CODESIGN'], 'a') as out:
    out.write(json.dumps(sys.argv[1:]) + '\\n')
""")
    executable(mocks / "cpack", f"#!{sys.executable}\n" + """
import os, pathlib, sys
args = sys.argv[1:]
out = pathlib.Path(args[args.index('-B') + 1]) if '-B' in args else pathlib.Path.cwd()
out.mkdir(parents=True, exist_ok=True)
mode = os.environ['PACKAGE_TEST_MODE']
if mode == 'failed': sys.exit(19)
if mode != 'none': (out / 'dusk-studio-9.9.9-macOS-arm64.dmg').write_text('fresh package\\n')
if mode == 'multiple': (out / 'extra.dmg').write_text('ambiguous package\\n')
""")
    trace = root / "codesign.jsonl"
    environment = dict(os.environ, PATH=f"{mocks}:{os.environ['PATH']}",
                       BUILD_DIR=str(build), PACKAGE_TEST_CODESIGN=str(trace))
    destination = root / "dusk-studio-9.9.9-macOS-arm64.dmg"
    for mode in ("fresh", "none", "multiple", "failed"):
        result = subprocess.run(
            ["bash", str(scripts / "package-macos.sh")],
            env=dict(environment, PACKAGE_TEST_MODE=mode), capture_output=True,
            text=True, timeout=10,
        )
        if mode == "fresh":
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert destination.exists(), "the current CPack DMG was not published"
            assert destination.read_text() == "fresh package\n", destination.read_text()
            checksums = (root / "SHA256SUMS.macos").read_text()
            expected_hash = hashlib.sha256(destination.read_bytes()).hexdigest()
            assert checksums == f"{expected_hash}  {destination.name}\n", checksums
            destination.unlink()
            (root / "SHA256SUMS.macos").unlink()
        else:
            assert result.returncode != 0, (mode, result.stdout, result.stderr)
            assert not destination.exists(), "failed CPack output was published"
            assert not (root / "SHA256SUMS.macos").exists(), "failed package was hashed"
        assert old.read_text() == "stale package\n", "a previous build DMG was consumed"
    calls = [json.loads(line) for line in trace.read_text().splitlines()]
    assert len(calls) == 8 and all(call[-1] == str(app) for call in calls), calls


def smoke_fixture(root, prelude=""):
    scripts = root / "scripts"
    scripts.mkdir(parents=True)
    shutil.copyfile(repo / "scripts/release-smoke-test.sh", scripts / "release-smoke-test.sh")
    executable(scripts / "verify-package-contents.sh", "#!/bin/sh\nexit 0\n")
    packaging = root / "packaging"
    packaging.mkdir()
    (packaging / "release-signing.pub").write_text("-----BEGIN PGP PUBLIC KEY BLOCK-----\nfixture\n")
    mocks = root / "bin"
    mocks.mkdir()
    executable(mocks / "DuskStudio", "#!/bin/sh\n" + prelude + """
if [ "$1" = --version ]; then
    case "$SMOKE_TEST_MODE" in
        hung-version) exec /bin/sleep 60 ;;
        wrong-version) echo 'Dusk Studio 9.9.90' ;;
        *) echo 'Dusk Studio 9.9.9' ;;
    esac
    echo 'Platform: TestOS 9.9.9'
    exit 0
fi
[ "$DUSKSTUDIO_RUN_SELFTEST" = 1 ] || exit 2
echo '[PASS] Pipeline'
if [ "$SMOKE_TEST_MODE" = incomplete ]; then exit 0; fi
echo '=== End of Self-Test ==='
""")
    executable(mocks / "dusk-studio-plugin-host", "#!/bin/sh\n" + prelude + """
[ "$1" = --scan-native ] && [ "$2" = clap ] && [ -f "$3" ] && [ ! -s "$3" ] || exit 3
echo '==DUSK_SCAN_BEGIN=='
echo '{"version":1,"descriptors":[]}'
if [ "$SMOKE_TEST_MODE" = truncated ]; then exit 0; fi
echo '==DUSK_SCAN_END=='
if [ "$SMOKE_TEST_MODE" = crashed ]; then exit 139; fi
""")
    return scripts, mocks


def smoke_checksum(root):
    scripts, mocks = smoke_fixture(root)
    # Advance the watchdog quickly while the hung binary sleeps in real time.
    executable(mocks / "sleep", "#!/bin/sh\nexec /bin/sleep 0.05\n")
    executable(mocks / "gpg", "#!/bin/sh\nexit \"${SMOKE_TEST_GPG_STATUS:-0}\"\n")
    executable(mocks / "hdiutil", f"#!{sys.executable}\n" + """
import pathlib, shutil, sys
if sys.argv[1] == 'attach':
    mount = pathlib.Path(sys.argv[sys.argv.index('-mountpoint') + 1])
    app = mount / 'DuskStudio.app/Contents/MacOS/DuskStudio'
    app.parent.mkdir(parents=True)
    for binary in (app, app.with_name('dusk-studio-plugin-host')):
        shutil.copy(pathlib.Path(__file__).with_name(binary.name), binary)
""")
    artifact_dir = root / "downloads with spaces"
    artifact_dir.mkdir()
    covered = artifact_dir / "dusk-studio-9.9.9-macOS-arm64.dmg"
    selected = artifact_dir / "dusk-studio-9.9.9-macOS-x86_64.dmg"
    covered.write_bytes(b"covered artifact A\n")
    selected.write_bytes(b"selected artifact B\n")
    covered_row = f"{hashlib.sha256(covered.read_bytes()).hexdigest()}  {covered.name}\n"
    digest = hashlib.sha256(selected.read_bytes()).hexdigest()
    selected_row = f"{digest}  {selected.name}\n"
    manifest = artifact_dir / "SHA256SUMS"
    (artifact_dir / "SHA256SUMS.asc").write_text("fixture signature\n")
    environment = dict(os.environ, PATH=f"{mocks}:{os.environ['PATH']}")
    cases = (
        ("unlisted", covered_row, False, "0"),
        ("listed", covered_row + selected_row, True, "0"),
        ("binary-marker", f"{digest} *{selected.name}\n", True, "0"),
        ("duplicate", selected_row + selected_row, False, "0"),
        ("wrong-hash", covered_row + f"{'0' * 64}  {selected.name}\n", False, "0"),
        ("malformed", f"{'z' * 64}  {selected.name}\n", False, "0"),
        ("bad-signature", selected_row, False, "1"),
    )
    for name, contents, succeeds, gpg_status in cases:
        manifest.write_text(contents)
        result = subprocess.run(
            ["bash", str(scripts / "release-smoke-test.sh"), "macos", str(selected)],
            env=dict(environment, SMOKE_TEST_GPG_STATUS=gpg_status, SMOKE_TEST_MODE="success"),
            capture_output=True, text=True, timeout=10,
        )
        assert (result.returncode == 0) == succeeds, (name, result.stdout, result.stderr)
        assert "SKIP  checksum signature" not in result.stdout, result.stdout
        if name in ("unlisted", "duplicate", "wrong-hash", "malformed"):
            assert "FAIL  " in result.stdout and "checksum" in result.stdout, result.stdout
    manifest.write_text(selected_row)
    for mode, check in (("crashed", "plugin scan"), ("truncated", "plugin scan"),
                        ("incomplete", "self-test"), ("wrong-version", "--version"),
                        ("hung-version", "--version")):
        result = subprocess.run(
            ["bash", str(scripts / "release-smoke-test.sh"), "macos", str(selected)],
            env=dict(environment, SMOKE_TEST_GPG_STATUS="0", SMOKE_TEST_MODE=mode),
            capture_output=True, text=True, timeout=10,
        )
        assert result.returncode == 1 and f"FAIL  {check}" in result.stdout, (
            mode, result.stdout, result.stderr)
        assert f"PASS  {check}" not in result.stdout, result.stdout
        if mode == "hung-version":
            assert "did not terminate" in result.stdout, result.stdout


def smoke_powershell(root):
    scripts, mocks = smoke_fixture(root)
    smoke_script = scripts / "release-smoke-test.ps1"
    shutil.copyfile(repo / "scripts" / smoke_script.name, smoke_script)
    executable(mocks / "7z", """#!/bin/sh
for arg in "$@"; do
    case "$arg" in
        -o*) exec cp "$(dirname "$0")/DuskStudio" "${arg#-o}/DuskStudio.exe" ;;
    esac
done
exit 2
""")
    selected = root / "dusk-studio-9.9.9-Windows-x64.msi"
    selected.write_bytes(b"fixture MSI")
    for mode in ("success", "wrong-version"):
        result = subprocess.run(
            ["pwsh", "-NoProfile", "-File", str(smoke_script), str(selected)],
            env=dict(os.environ, PATH=f"{mocks}:{os.environ['PATH']}", SMOKE_TEST_MODE=mode),
            capture_output=True, text=True, timeout=20,
        )
        assert result.returncode == (0 if mode == "success" else 1), (result.stdout, result.stderr)
        if mode == "wrong-version":
            assert "FAIL  --version reported" in result.stdout, result.stdout


def smoke_display(root):
    scripts, mocks = smoke_fixture(root, """
echo "$DISPLAY ${WAYLAND_DISPLAY-unset}" >>"$SMOKE_TEST_TRACE"
""")
    (scripts / "regress").mkdir()
    shutil.copyfile(repo / "scripts/regress/xvfb.sh", scripts / "regress/xvfb.sh")
    executable(mocks / "Xvfb", """#!/bin/sh
[ "$SMOKE_TEST_MODE" = ready ] && [ "$1" = -displayfd ] && [ "$2" = 3 ] || exit 1
echo 123 >&3
exec sleep 30
""")
    selected = root / "dusk-studio-9.9.9-Linux-x86_64.tar.xz"
    with tarfile.open(selected, "w:xz") as package:
        for binary in ("DuskStudio", "dusk-studio-plugin-host"):
            package.add(mocks / binary, arcname=f"package/DuskStudio/{binary}")
    trace = root / "launches"
    for mode in ("failed", "ready"):
        result = subprocess.run(
            ["bash", str(scripts / "release-smoke-test.sh"), "linux", str(selected)],
            env=dict(os.environ, PATH=f"{mocks}:{os.environ['PATH']}", DISPLAY=":0",
                     WAYLAND_DISPLAY="wayland-0", SMOKE_TEST_TRACE=str(trace), SMOKE_TEST_MODE=mode),
            capture_output=True, text=True, timeout=15,
        )
        if mode == "failed":
            assert result.returncode == 1 and "FAIL  Xvfb" in result.stdout, (
                result.stdout, result.stderr)
            assert not trace.exists(), "a packaged program ran after Xvfb failed"
        else:
            assert result.returncode == 0, (result.stdout, result.stderr)
            assert trace.read_text().splitlines() == [":123 unset"] * 3, trace.read_text()


checks = {"package-macos": package_macos, "smoke-checksum": smoke_checksum}
if sys.platform.startswith("linux"):
    checks["smoke-display"] = smoke_display
if os.name == "posix" and shutil.which("pwsh"):
    checks["smoke-powershell"] = smoke_powershell
for name in sys.argv[2:] or checks:
    with tempfile.TemporaryDirectory(prefix=f"dusk-{name}-") as scratch:
        checks[name](Path(scratch))
    print(f"{name}: synthetic artifact regression passed")
