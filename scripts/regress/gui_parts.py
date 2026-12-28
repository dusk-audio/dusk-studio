#!/usr/bin/env python3
"""Runs the window suite (the gui.* scenarios) in parts, and counts the parts.
With --suite engine it does the same for the scenarios that need no window.

run     deals the suite out, runs one part of it on this machine and writes what
        every case did to <out>/result.json, with one log of the lot in
        <out>/all.log.
check   reads the results of all parts and fails unless every case the build has
        ran exactly once and nothing skipped for a reason that is not on the
        list.
next    names a part of the window suite that no machine has taken, for GitHub's
        Macs, which share the parts between as many machines as there are.
judge   does the part of check that one part's results allow.
times   prints a case-times table made from results.

The suite is dealt longest case first to the least loaded part, by recorded
times, and each app instance runs its cases in suite order: the suite is written
and proven in that order, so a case meets no predecessor it never had. Every
machine deals the whole suite and takes its own part, so the parts need no
common coordinator, only the same case list and the same times.

The app itself is started by a launcher, called as
    <launcher...> <spec file> <log file> <seconds>
which runs the app once with the spec the file holds, writes its stdout and
stderr to the log and exits with the app's status, 124 after a timeout.
"""

import argparse
import json
import os
import pathlib
import re
import signal
import subprocess
import sys
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
WINDOWS_LIB = ROOT / "scripts/regress/windows/lib.ps1"
SKIPS_FILE = ROOT / "tools/gui-case-skips.tsv"
UNTIMED_MS = 3000
# What the app does between two cases, which no case's own time holds. It adds up
# in a part that got many short ones.
BETWEEN_MS = 500
# Past this many failures a second try says nothing about chance.
RERUN_LIMIT = 5
# An app that dies takes the rest of its cases with it. They get a new instance,
# up to this often, so one bad case does not hide the others.
RESUME_LIMIT = 3

CASE_ROW = {
    "window": re.compile(r"^(gui\.[A-Za-z0-9_]+)(?: \[([^\]]*)\])?$"),
    "engine": re.compile(r"^((?!gui\.)[a-z0-9_]+\.[A-Za-z0-9_.]+)(?: \[([^\]]*)\])?$")}
RESULT_ROW = re.compile(r"^\[(PASS|FAIL|SKIP)\] ([^ :]+)(.*)$")
FOOTER_ROW = re.compile(r"^=== scenarios: (\d+) pass, (\d+) fail, (\d+) skip ===$")
MS = re.compile(r"\((\d+) ms\)$")


def read_catalog(text, suite="window"):
    """The ordinary cases a scenario list has for a suite, and those that need
    the machine to themselves: editor frame rates on software GL depend on how
    many instances render at once."""
    cases, timed = [], set()
    for line in text.splitlines():
        row = CASE_ROW[suite].match(line.strip())
        if not row:
            continue
        name, tags = row[1], {tag.strip() for tag in (row[2] or "").split(",")}
        if "helper" in tags:
            continue
        if name in cases:
            raise SystemExit(f"gui_parts: {name} is in the scenario list twice")
        cases.append(name)
        if "renderer-budget" in tags:
            timed.add(name)
    return cases, timed


def read_times(paths):
    times = {}
    for path in paths:
        try:
            text = pathlib.Path(path).read_text(encoding="utf-8")
        except FileNotFoundError:
            continue
        for line in text.splitlines():
            name, _, ms = line.partition("\t")
            if name.startswith("gui.") and ms.isdigit():
                times.setdefault(name, int(ms))
    return times


def deal(cases, times, count, load=None):
    """Splits cases into count lists of about equal time, each in suite order."""
    load = load if load is not None else [0] * count
    order = {name: index for index, name in enumerate(cases)}
    lists = [[] for _ in range(count)]
    for name in sorted(cases, key=lambda n: (-times.get(n, UNTIMED_MS), order[n])):
        target = load.index(min(load))
        load[target] += times.get(name, UNTIMED_MS) + BETWEEN_MS
        lists[target].append(name)
    return [sorted(names, key=order.get) for names in lists]


def deal_part(cases, timed, times, part, parts, instances):
    """The case lists of one part's instances, and the list that runs after
    them on its own."""
    load = [0] * parts
    if instances == 1:
        return [deal(cases, times, parts, load)[part - 1]], []
    alone = deal([c for c in cases if c in timed], times, parts, load)[part - 1]
    # While those run the other instances of their machine stand still.
    load = [ms * instances for ms in load]
    mine = deal([c for c in cases if c not in timed], times, parts, load)[part - 1]
    return deal(mine, times, instances), alone


class Launch:
    """What one run of the app printed."""

    def __init__(self, names, log, status, seconds):
        self.names, self.log, self.status, self.seconds = names, log, status, seconds
        self.results, self.strays, self.footer, self.started = {}, [], None, False
        for line in log.splitlines():
            line = line.rstrip("\r")
            if line.startswith("[RUN]"):
                self.started = True
            footer = FOOTER_ROW.match(line)
            if footer:
                self.footer = tuple(int(n) for n in footer.groups())
            row = RESULT_ROW.match(line)
            if not row:
                continue
            verdict, name, detail = row.groups()
            if name not in names:
                self.strays.append(line)
                continue
            before = self.results.get(name)
            # A passing case that left dirt behind gets a second, failing row.
            if before and not (before["verdict"] == "PASS" and verdict == "FAIL"):
                self.strays.append(f"{line} (reported twice)")
                continue
            ms = MS.search(detail)
            self.results[name] = {
                "case": name, "verdict": verdict,
                "ms": int(ms[1]) if ms else (before or {}).get("ms", 0),
                "detail": MS.sub("", detail).strip(" :")}

    def failed(self):
        return [n for n in self.names if self.results.get(n, {}).get("verdict") == "FAIL"]

    def missing(self):
        return [n for n in self.names if n not in self.results]

    def ended_well(self):
        """The app closed by itself. It ends with status 1 when a case failed."""
        return self.status == 0 or (self.status == 1 and bool(self.failed()))

    def whole(self):
        """The app got to its end and reported what it was asked for, nothing else."""
        return self.footer is not None and not self.strays and not self.missing()


class Part:
    def __init__(self, args):
        self.args = args
        self.out = pathlib.Path(args.out).resolve()
        self.out.mkdir(parents=True, exist_ok=True)
        self.launches, self.problems, self.restarted = [], [], []
        self.unsteady, self.serial = [], 0
        self.running, self.lock, self.stopping = set(), threading.Lock(), False

    def launch(self, names, budget, tries=2):
        with self.lock:
            self.serial += 1
            tag = f"instance{self.serial}"
        spec, log = self.out / f"{tag}.spec", self.out / f"{tag}.log"
        selector = "gui:" if self.args.suite == "window" else ""
        spec.write_text(selector + ",".join(names), encoding="utf-8")
        environment = dict(os.environ)
        if self.args.instances > 1:
            # llvmpipe would give every instance a thread per core.
            environment["LP_NUM_THREADS"] = "2"
        while not self.stopping:
            log.write_bytes(b"")
            begun = time.monotonic()
            process = subprocess.Popen(
                [*self.args.launcher, str(spec), str(log), str(budget)],
                env=environment, stdin=subprocess.DEVNULL)
            with self.lock:
                self.running.add(process)
            status = process.wait()
            with self.lock:
                self.running.discard(process)
            # Windows PowerShell starts the log with a byte order mark.
            done = Launch(names, log.read_text(encoding="utf-8-sig", errors="replace"), status,
                          time.monotonic() - begun)
            tries -= 1
            # An instance that dies before its first case ran nothing (seen once
            # as SIGPIPE with four starting together), so it is started again.
            if status == 0 or done.started or tries == 0:
                return done
            with self.lock:
                self.restarted.append(f"{tag} (status {status})")
        raise SystemExit("gui_parts: stopped")

    def run_group(self, names):
        """Runs one instance's cases, and in a new instance what a dead one
        never reached."""
        launches = []
        for _ in range(RESUME_LIMIT + 1):
            done = self.launch(names, self.args.budget)
            launches.append(done)
            names = done.missing()[1:]
            if not names or not self.args.rerun_failed:
                break
        with self.lock:
            self.launches += launches

    def run(self):
        args = self.args
        cases, timed = read_catalog(pathlib.Path(args.list).read_text(encoding="utf-8-sig"), args.suite)
        if not cases:
            raise SystemExit(f"gui_parts: the scenario list has no {args.suite} case")
        times = read_times(args.times)
        groups, alone = deal_part(cases, timed, times, args.part[0], args.part[1], args.instances)
        begun = time.monotonic()
        threads = [threading.Thread(target=self.run_group, args=(names,), daemon=True)
                   for names in groups if names]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        if alone:
            self.run_group(alone)
        dealt = [name for names in groups for name in names] + alone
        results = self.collect(dealt)
        if args.rerun_failed:
            self.rerun_failed(results)
        report = {
            "part": args.part[0], "parts": args.part[1], "catalog": cases,
            "dealt": dealt, "results": [results[n] for n in dealt if n in results],
            "problems": self.problems, "unsteady": self.unsteady,
            "restarted": self.restarted, "seconds": round(time.monotonic() - begun)}
        (self.out / "result.json").write_text(json.dumps(report, indent=1), encoding="utf-8")
        self.write_log(dealt, results)
        if args.record:
            record_times(args.record, results.values())
        return self.verdict(results)

    def collect(self, dealt):
        results = {}
        for done in self.launches:
            for name, row in done.results.items():
                results[name] = row
            for stray in done.strays:
                self.problems.append(f"a case that was not dealt here, or was reported before: {stray}")
            missing = done.missing()
            if missing:
                how = "timed out or was killed" if done.status in (124, 137) else f"ended with status {done.status}"
                self.problems.append(f"the app {how} in or before {missing[0]}, {len(missing)} case(s) unreported")
            elif not done.ended_well():
                self.problems.append(f"every case reported, then the app ended with status {done.status}")
            elif done.footer is None:
                self.problems.append("an instance printed no '=== scenarios: ' line")
        for name in dealt:
            if name not in results:
                self.problems.append(f"{name} did not report")
        return results

    def rerun_failed(self, results):
        """A second try for a failed case, and for one that skipped for a reason
        that is not on the list: some skip when the machine stalled too long to
        judge what they measure."""
        listed = read_skips(self.args.skips) if self.args.skips else None
        absent = absent_reason(self.args.skips) if self.args.skips else None
        failed = [n for n, row in results.items() if row["verdict"] == "FAIL"
                  or (row["verdict"] == "SKIP" and listed is not None
                      and not may_skip(n, row["detail"], listed, absent))]
        if not failed or len(failed) > RERUN_LIMIT:
            return
        for name in failed:
            first = results[name]
            done = self.launch([name], min(self.args.budget, 180), tries=1)
            second = done.results.get(name)
            again = second["detail"] if second and second["verdict"] == "FAIL" else ""
            if done.status == 0 and done.whole() and second["verdict"] == "PASS":
                results[name] = dict(second, first=first["detail"])
                self.unsteady.append({"case": name, "first": first["detail"]})
            elif first["verdict"] == "SKIP":
                if second and second["verdict"] == "FAIL":
                    results[name] = dict(second, first=first["detail"])
            else:
                first["second"] = again or f"no clean pass, status {done.status}"

    def write_log(self, dealt, results):
        """One log in the app's own format. Each instance's summary line is
        renamed, so the log ends in the suite's only if all of them got there."""
        lines = []
        for index, done in enumerate(self.launches, 1):
            lines.append(f"### gui instance {index} of {len(self.launches)} (rc {done.status})")
            lines += [("    instance summary: " + line[len("=== scenarios: "):])
                      if line.startswith("=== scenarios: ") else line for line in done.log.splitlines()]
        lines += [f"[FAIL] {self.args.suite} suite: {problem}" for problem in self.problems]
        lines += [f"[UNSTEADY] {row['case']}: did not pass, then passed on its own: {row['first']}"
                  for row in self.unsteady]
        lines += [f"[RESTARTED] {start} ran no case and was started again" for start in self.restarted]
        if all(done.footer for done in self.launches) and len(results) == len(dealt):
            counts = {v: sum(row["verdict"] == v for row in results.values()) for v in ("PASS", "FAIL", "SKIP")}
            lines.append(f"=== scenarios: {counts['PASS']} pass, {counts['FAIL']} fail, {counts['SKIP']} skip ===")
        (self.out / "all.log").write_text("\n".join(lines) + "\n", encoding="utf-8")

    def verdict(self, results):
        if not self.problems and all(row["verdict"] != "FAIL" for row in results.values()):
            return 0
        return next((done.status for done in self.launches if done.status), 1)

    def stop(self):
        """Called from a signal handler, which may have interrupted the holder of
        the lock, so it takes none."""
        self.stopping = True
        for process in list(self.running):
            process.terminate()


def record_times(path, rows):
    path = pathlib.Path(path)
    times = {row["case"]: row["ms"] for row in rows if row["ms"]}
    for name, ms in read_times([path]).items():
        times.setdefault(name, ms)
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        fresh = path.with_name(f"{path.name}.{os.getpid()}")
        fresh.write_text("".join(f"{n}\t{ms}\n" for n, ms in times.items()), encoding="utf-8")
        fresh.replace(path)
    except OSError as error:
        print(f"gui_parts: the case times were not kept: {error}", file=sys.stderr)


def read_skips(system):
    """The cases a system may skip, each with the only reason it may give."""
    if system == "windows":
        text = WINDOWS_LIB.read_text(encoding="utf-8")
        body = text.split("function Get-RegressWindowsGuiSkips {", 1)[1].split("\n}\n", 1)[0]
        return dict(re.findall(r"^\s*'(gui\.[A-Za-z0-9_]+)' = '([^']*)'$", body, re.MULTILINE))
    skips = {}
    for line in SKIPS_FILE.read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or not line.strip():
            continue
        where, name, reason = line.split("\t")
        if where == system:
            skips[name] = reason
    return skips


def absent_reason(system):
    """What every case may skip for on a system that lacks a whole plug-in format or
    audio server, or None."""
    if not system.startswith("windows"):
        return None
    text = WINDOWS_LIB.read_text(encoding="utf-8")
    return re.compile(re.search(r"function Get-RegressWindowsAbsentReason \{ return '([^']*)' \}", text)[1])


def may_skip(name, reason, skips, absent):
    return skips.get(name) == reason or bool(absent and absent.match(reason))


def catalog_count():
    text = WINDOWS_LIB.read_text(encoding="utf-8")
    return int(re.search(r"function Get-RegressWindowsGuiCatalogCount \{ return (\d+) \}", text)[1])


def row_fault(row, system, skips, absent):
    """Why a case's result does not count as passed, or None."""
    name = row["case"]
    if row["verdict"] == "FAIL":
        second = f"; on its own: {row['second']}" if row.get("second") else ""
        return f"{name} failed: {row['detail']}{second}"
    if row["verdict"] == "SKIP" and not may_skip(name, row["detail"], skips, absent):
        return (f"{name} skipped for another reason than the listed one: {row['detail']}" if name in skips
                else f"{name} skipped, which {system} must not: {row['detail']}")
    if row["verdict"] == "PASS" and name in skips:
        return f"{name} passed, so its skip has to leave the list for {system}"
    return None


def check(reports, system, skips, expected_count):
    """Every reason the parts together are not one whole, passing suite. Only the
    window suite has an expected_count."""
    absent = absent_reason(system)
    faults = []
    if not reports:
        return ["no part left a result"]
    parts = reports[0]["parts"]
    numbers = sorted(report["part"] for report in reports)
    if numbers != list(range(1, parts + 1)):
        faults.append(f"{parts} parts were planned, results came from {numbers}")
    catalog = reports[0]["catalog"]
    if any(report["catalog"] != catalog or report["parts"] != parts for report in reports):
        faults.append("the parts did not deal the same suite")
    if expected_count is not None and len(catalog) != expected_count:
        faults.append(f"the build has {len(catalog)} window cases, lib.ps1 counts {expected_count}")
    dealt = {}
    for report in reports:
        for name in report["dealt"]:
            dealt.setdefault(name, []).append(report["part"])
        faults += [f"part {report['part']}: {problem}" for problem in report["problems"]]
    faults += [f"{name} was in no part" for name in catalog if name not in dealt]
    faults += [f"{name} was in parts {where}" for name, where in dealt.items() if len(where) > 1]
    faults += [f"{name} is not in the suite" for name in dealt if name not in catalog]
    results = {}
    for report in reports:
        for row in report["results"]:
            if row["case"] in results:
                faults.append(f"{row['case']} was reported twice")
            results[row["case"]] = row
    for name in catalog:
        fault = row_fault(results[name], system, skips, absent) if name in results else f"{name} has no result"
        if fault:
            faults.append(fault)
    faults += [f"the skip list names {name}, which the build does not have"
               for name in skips if name not in catalog]
    return faults


def summary_text(reports, system, faults, suite="window"):
    rows = [row for report in reports for row in report["results"]]
    counts = {v: sum(row["verdict"] == v for row in rows) for v in ("PASS", "FAIL", "SKIP")}
    lines = [f"### {suite.capitalize()} suite, {system}",
             f"{counts['PASS']} passed, {counts['FAIL']} failed, {counts['SKIP']} skipped, "
             f"in {len(reports)} part(s)", "", "| Part | Cases | Seconds |", "|---|---|---|"]
    for report in sorted(reports, key=lambda r: r["part"]):
        lines.append(f"| {report['part']} | {len(report['dealt'])} | {report['seconds']} |")
    unsteady = [row for report in reports for row in report["unsteady"]]
    if unsteady:
        lines += ["", "**Unsteady: did not pass, then passed on its own**", ""]
        lines += [f"- `{row['case']}`: {row['first']}" for row in unsteady]
    restarted = [f"- part {report['part']}, {start}" for report in reports for start in report["restarted"]]
    if restarted:
        lines += ["", "**The app ended before its first case and was started again**", "", *restarted]
    if faults:
        lines += ["", "**What is wrong**", ""] + [f"- {fault}" for fault in faults]
    return "\n".join(lines) + "\n"


def load_reports(paths):
    files = []
    for path in map(pathlib.Path, paths):
        files += sorted(path.rglob("result.json")) if path.is_dir() else [path]
    return [json.loads(file.read_text(encoding="utf-8")) for file in files]


def next_part(names, system, parts, attempt):
    """The first part that no machine took in this attempt of a GitHub run and that
    has not passed in an earlier one, or None. names are the run's artifacts."""
    for part in range(1, parts + 1):
        if names.isdisjoint((f"window-suite-{system}-{part}", f"window-claim-{system}-{attempt}-{part}")):
            return part
    return None


def run_command(args):
    part = Part(args)

    def end(number, _frame):
        part.stop()
        raise SystemExit(128 + number)

    signal.signal(signal.SIGTERM, end)
    signal.signal(signal.SIGINT, end)
    return part.run()


def check_command(args):
    reports = load_reports(args.results)
    if args.failed:
        passed = {report["part"] for report in reports}
        reports += [report for report in load_reports([args.failed]) if report["part"] not in passed]
    window = args.suite == "window"
    skips = read_skips(args.system if window else f"{args.system}-engine")
    faults = check(reports, args.system, skips, catalog_count() if window else None)
    text = summary_text(reports, args.system, faults, args.suite)
    print(text)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as out:
            out.write(text)
        for report in reports:
            for row in report["unsteady"]:
                print(f"::warning::unsteady on {args.system}: {row['case']}: {row['first']}")
            for start in report["restarted"]:
                print(f"::warning::started twice on {args.system}: part {report['part']}, {start}")
        for fault in faults:
            print(f"::error::{fault}")
    return 1 if faults else 0


def judge_command(args):
    skips, absent = read_skips(args.system), absent_reason(args.system)
    reports = load_reports(args.results)
    faults = [] if reports else ["the part left no result"]
    for report in reports:
        faults += report["problems"]
        faults += filter(None, (row_fault(row, args.system, skips, absent) for row in report["results"]))
    print("\n".join(faults) or "every case of the part counts")
    return 1 if faults else 0


def next_command(args):
    part = next_part(set(sys.stdin.read().split()), args.system, args.parts, args.attempt)
    if part:
        print(part)
    return 0


def times_command(args):
    worst = {}
    for report in load_reports(args.results):
        for row in report["results"]:
            worst[row["case"]] = max(row["ms"], worst.get(row["case"], 0))
    for name, ms in sorted(worst.items()):
        print(f"{name}\t{ms}")
    return 0


def part_number(text):
    match = re.fullmatch(r"(\d+)/(\d+)", text)
    if not match or not 1 <= int(match[1]) <= int(match[2]):
        raise argparse.ArgumentTypeError(f"'{text}' is not a part such as 2/4")
    return int(match[1]), int(match[2])


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("run")
    run.add_argument("--suite", choices=tuple(CASE_ROW), default="window")
    run.add_argument("--list", required=True, help="what the app prints for DUSKSTUDIO_RUN_SCENARIOS=list")
    run.add_argument("--times", action="append", default=[], help="case times; the first file that has a case counts")
    run.add_argument("--part", type=part_number, default=(1, 1))
    run.add_argument("--instances", type=int, default=1, help="app instances at once on this machine")
    run.add_argument("--budget", type=int, required=True, help="seconds one instance may take")
    run.add_argument("--rerun-failed", action="store_true",
                     help="run a case that did not pass once more on its own, and go on after a crash")
    run.add_argument("--skips", metavar="SYSTEM", help="the skip list that says which skips count as passed "
                     "for --rerun-failed, such as linux or mac-engine")
    run.add_argument("--record", help="case times of this run are kept here")
    run.add_argument("--out", required=True)
    run.add_argument("launcher", nargs="+")
    run.set_defaults(action=run_command)
    checker = commands.add_parser("check")
    checker.add_argument("--system", required=True, choices=("linux", "mac", "windows"))
    checker.add_argument("--suite", choices=tuple(CASE_ROW), default="window")
    checker.add_argument("results", nargs="+", help="result.json files or folders that hold them")
    checker.add_argument("--failed", metavar="FOLDER",
                         help="results of tries that failed; one counts where no try of its part passed")
    checker.set_defaults(action=check_command)
    following = commands.add_parser("next")
    following.add_argument("--system", required=True, choices=("mac",))
    following.add_argument("--parts", type=int, required=True)
    following.add_argument("--attempt", type=int, required=True, help="the attempt of the run")
    following.set_defaults(action=next_command)
    judge = commands.add_parser("judge")
    judge.add_argument("--system", required=True, choices=("linux", "mac", "windows"))
    judge.add_argument("results", nargs="+", help="as for check")
    judge.set_defaults(action=judge_command)
    timer = commands.add_parser("times")
    timer.add_argument("results", nargs="+")
    timer.set_defaults(action=times_command)
    args = parser.parse_args(argv)
    return args.action(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
