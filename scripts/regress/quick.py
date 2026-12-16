"""Pick CTest indices for a local edit. Always include a small DSP/session smoke set."""

import json
from pathlib import Path
import re
import subprocess
import sys


def output(*args):
    return subprocess.check_output(args, text=True)


def key(name):
    return re.sub("[^a-z0-9]", "", name.lower())


def select(paths, cases, inventory):
    components = {key(Path(path).stem) for path in paths if path.startswith(("src/", "tests/"))}
    components = {stem for stem in components if len(stem) >= 3}
    files = {Path(path).name for path in paths if path.startswith("tests/")}
    selected = set()
    for case in cases:
        source = Path(case["source-location"]["filename"])
        if source.name in files or any(stem in key(source.stem) for stem in components):
            selected.add(case["name"])
    if any(path.startswith(("scripts/regress", "tests/regress_orchestration")) for path in paths):
        selected.add("regression-runner-contract")
    if any(path.startswith((".github/", "packaging/", "cmake/")) or path.endswith("CMakeLists.txt") for path in paths):
        selected.add("release-mechanics-contract")
    smoke = ("BrickwallLimiter:", "SessionSerializer round-trip", "manual-coverage-contract")
    for index, title in re.findall(r"^\s*Test\s+#(\d+): (.+)$", inventory, re.M):
        if title in selected or title.startswith(smoke) or any(stem in key(title) for stem in components):
            yield index


if __name__ == "__main__":
    base = subprocess.run(["git", "merge-base", "HEAD", "origin/main"], capture_output=True, text=True)
    changed = output("git", "diff", "--name-only", "-z", base.stdout.strip() or "HEAD")
    new = output("git", "ls-files", "--others", "--exclude-standard", "-z")
    paths = set((changed + new).split("\0")) - {""}
    cases = json.loads(output("build-tests/tests/dusk-studio-tests", "--list-tests", "--reporter", "JSON"))
    indices = list(select(paths, cases["listings"]["tests"], output("ctest", "--test-dir", "build-tests", "-N")))
    if not indices:
        sys.exit("No quick checks found. Check the test build and CTest inventory.")
    print(f"quick selected {len(indices)} CTest cases from {len(paths)} changed paths and smoke checks", file=sys.stderr)
    print(",".join(indices))
