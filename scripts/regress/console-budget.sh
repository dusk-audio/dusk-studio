# shellcheck shell=bash
# console-budget: the native console's rendering cost held to
# tools/console-budget.tsv. Sourced by linux.sh for `scripts/regress.sh linux
# --perf`, and runnable on its own:
#
#   bash scripts/regress/console-budget.sh [--app <binary>] [--runs <n>] [--budget <file>]
#
# Each run is one launch of gui.native_console_bench with
# DUSKSTUDIO_NATIVE_CONSOLE=1, on a private Xvfb display wide enough for the
# full console and the private null PipeWire graph, in a sandboxed profile. The
# case plays a tone with a moving level on every track and prints one
# CONSOLE-BENCH line for each state: every strip at 5120 x 1200 ("full"), one
# bank of eight at 1920 x 1200 ("bank"), and the full console while a fader is
# dragged ("interact"). A line gives the frames a second the console drew, the
# message thread's CPU time in each frame and in the view's draw alone, and the
# CPU each thread spent, in percent of one core, read from /proc.
#
# A state is judged in percent of one core at the rate tools/console-budget.tsv
# names for it: the message thread's time outside the console's frames, plus
# the view's draw at that rate. The renderer is left out of the judged figure,
# since the budget is a GPU's and llvmpipe on Xvfb cannot draw a 5120-wide
# console at 30 frames a second; the table shows its cost beside it. The runs
# repeat DUSK_CONSOLE_BUDGET_RUNS times (default 2, --runs overrides), and a
# state's value is the lowest over the runs: load on the machine only ever adds
# time. A state over its ceiling fails, as does one the budget does not list or
# a run that left one out. Like the perf suite, the leg wants a quiet machine;
# CI does not run it.

CONSOLE_BUDGET_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="${REPO_ROOT:-$(cd "${CONSOLE_BUDGET_DIR}/../.." && pwd)}"
CONSOLE_BUDGET="${DUSK_CONSOLE_BUDGET:-${REPO_ROOT}/tools/console-budget.tsv}"
CONSOLE_BUDGET_RUNS="${DUSK_CONSOLE_BUDGET_RUNS:-2}"

# console_budget_run <dir> <run>: one launch, its CONSOLE-BENCH lines kept in
# run<run>.txt and the whole log in run<run>.log.
console_budget_run() {
    local dir="$1" run="$2" rc=0
    (
        export XVFB_SCREEN=5200x1400x24 DUSKSTUDIO_NATIVE_CONSOLE=1
        sandboxed_app_run 240 gui:gui.native_console_bench
    ) >"${dir}/run${run}.log" 2>&1 || rc=$?
    grep '^CONSOLE-BENCH ' "${dir}/run${run}.log" >"${dir}/run${run}.txt" || true
    if ((rc != 0)) || ! grep -q '^\[PASS\] gui.native_console_bench ' "${dir}/run${run}.log"; then
        echo "error: run ${run} of the console bench did not pass (exit ${rc}):"
        grep -E '^\[(FAIL|SKIP)\]|^  ' "${dir}/run${run}.log" | head -20 | sed 's/^/    /'
        return 1
    fi
    sed 's/^/    /' "${dir}/run${run}.txt"
}

# console_budget_judge <budget> <dir> <runs>: 0 within budget, 1 over it, 2 for a
# budget or a run that does not parse.
console_budget_judge() {
    python3 -I - "$@" <<'PY'
import re
import sys
from pathlib import Path

budget_path, run_dir, runs = sys.argv[1], Path(sys.argv[2]), int(sys.argv[3])
number_text = r"(?:0|[1-9][0-9]*)(?:\.[0-9]+)?"
record = re.compile(rf"^([a-z]+)\t({number_text})\t({number_text})$")
budget = {}
for number, line in enumerate(Path(budget_path).read_text(encoding="utf-8").splitlines(), 1):
    if not line.strip() or line.startswith("#"):
        continue
    match = record.match(line)
    if not match or float(match.group(3)) <= 0:
        print(f"error: {budget_path}:{number}: not a state<TAB>ceiling<TAB>rate record: {line!r}")
        sys.exit(2)
    if match.group(1) in budget:
        print(f"error: {budget_path}:{number}: {match.group(1)!r} is listed twice")
        sys.exit(2)
    budget[match.group(1)] = (float(match.group(2)), float(match.group(3)))

measured = {}
for run in range(1, runs + 1):
    for line in (run_dir / f"run{run}.txt").read_text(encoding="utf-8").splitlines():
        fields = dict(field.split("=", 1) for field in line.split()[1:] if "=" in field)
        try:
            sample = {key: float(fields[key]) for key in ("fps", "frame_ms", "view_ms", "frames_cpu", "main",
                                                          "llvmpipe")}
            state = fields["state"]
        except (KeyError, ValueError):
            print(f"error: run {run}: not a CONSOLE-BENCH line: {line!r}")
            sys.exit(2)
        measured.setdefault(state, []).append(sample)


# The message thread with every frame counted at the view's own draw, at the rate
# the budget names: what the console costs whatever renders it.
def console(sample, rate):
    return sample["main"] - sample["frames_cpu"] + sample["view_ms"] * rate / 10.0


failed = False
print(f"{'STATE':<9} {'CONSOLE%':>8} {'CEILING':>7} {'RATE':>5}  {'VIEW_MS':>7} {'FRAME_MS':>8} {'FPS':>6} "
      f"{'MAIN%':>6} {'LLVMPIPE%':>9}  RESULT")
for state in sorted(set(budget) | set(measured)):
    if state not in measured:
        failed = True
        print(f"{state:<9} {'-':>8} {budget[state][0]:>7g} {budget[state][1]:>5g}  {'':>7} {'':>8} {'':>6} "
              f"{'':>6} {'':>9}  MISSING")
        continue
    if state not in budget:
        failed = True
        print(f"{state:<9} {'-':>8} {'-':>7} {'-':>5}  {'':>7} {'':>8} {'':>6} {'':>6} {'':>9}  UNLISTED")
        continue
    ceiling, rate = budget[state]
    best = min(measured[state], key=lambda sample: console(sample, rate))
    value = console(best, rate)
    verdict = "ok"
    if value > ceiling:
        failed, verdict = True, "OVER"
    print(f"{state:<9} {value:>8.2f} {ceiling:>7g} {rate:>5g}  {best['view_ms']:>7.2f} {best['frame_ms']:>8.2f} "
          f"{best['fps']:>6.1f} {best['main']:>6.2f} {best['llvmpipe']:>9.2f}  {verdict}")
sys.exit(1 if failed else 0)
PY
}

leg_console_budget() {
    if [[ "$(uname -s)" != Linux ]]; then
        REGRESS_SKIP_REASON="reads /proc, so Linux only"
        return "$REGRESS_SKIP_RC"
    fi
    [[ -f "$CONSOLE_BUDGET" ]] || { echo "error: no budget at ${CONSOLE_BUDGET}"; return 2; }
    [[ "$CONSOLE_BUDGET_RUNS" =~ ^[1-9][0-9]*$ ]] \
        || { echo "error: runs must be a positive count, not '${CONSOLE_BUDGET_RUNS}'"; return 2; }
    local listed
    listed="$(scenarios_list)"
    if ! grep -q '^gui\.native_console_bench ' <<<"$listed"; then
        REGRESS_SKIP_REASON="this build has no gui.native_console_bench"
        return "$REGRESS_SKIP_RC"
    fi

    local dir run own_audio=0 rc=0
    dir="$(mktemp -d "${TMPDIR:-/tmp}/dusk-console-budget.XXXXXX")" || return 1
    regress_at_exit "rm -rf $(printf '%q' "$dir")"
    if [[ -z "$NULL_AUDIO_DIR" ]]; then
        if ! null_audio_start >"${dir}/null-audio.txt" 2>&1; then
            rm -rf "$dir"
            REGRESS_SKIP_REASON="needs the private null PipeWire graph (pipewire, DUSK_REGRESS_REAL_AUDIO unset)"
            return "$REGRESS_SKIP_RC"
        fi
        own_audio=1
        regress_at_exit null_audio_stop
    fi
    echo "    load average before the runs: $(cut -d' ' -f1-3 /proc/loadavg)"
    for ((run = 1; run <= CONSOLE_BUDGET_RUNS; ++run)); do
        console_budget_run "$dir" "$run" || { rc=1; break; }
    done
    if ((own_audio)); then null_audio_stop; fi
    if ((rc == 0)); then
        console_budget_judge "$CONSOLE_BUDGET" "$dir" "$CONSOLE_BUDGET_RUNS" || rc=$?
    fi
    rm -rf "$dir"
    return "$rc"
}

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
    set -euo pipefail

    # shellcheck source=scripts/regress/common.sh
    source "${CONSOLE_BUDGET_DIR}/common.sh"
    # shellcheck source=scripts/regress/xvfb.sh
    source "${CONSOLE_BUDGET_DIR}/xvfb.sh"
    # shellcheck source=scripts/regress/scenarios.sh
    source "${CONSOLE_BUDGET_DIR}/scenarios.sh"

    regress_require Xvfb timeout python3
    console_budget_app=""
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --app)
                [[ $# -ge 2 ]] || regress_die "--app needs a path"
                console_budget_app="$2"
                shift 2
                ;;
            --runs)
                [[ $# -ge 2 ]] || regress_die "--runs needs a count"
                CONSOLE_BUDGET_RUNS="$2"
                shift 2
                ;;
            --budget)
                [[ $# -ge 2 ]] || regress_die "--budget needs a path"
                CONSOLE_BUDGET="$2"
                shift 2
                ;;
            *) regress_die "unknown option '$1'" ;;
        esac
    done
    if [[ -z "$console_budget_app" ]]; then
        [[ -f "${REPO_ROOT}/build/CMakeCache.txt" ]] \
            || regress_die "build/ is not configured; pass --app <binary>"
        console_budget_type="$(sed -n 's/^CMAKE_BUILD_TYPE:[^=]*=//p' \
            "${REPO_ROOT}/build/CMakeCache.txt" | head -1)"
        console_budget_app="${REPO_ROOT}/build/DuskStudio_artefacts/${console_budget_type:-Release}/DuskStudio"
    fi
    [[ -x "$console_budget_app" ]] || regress_die "app binary missing: ${console_budget_app}"
    APP_BIN="$console_budget_app"

    trap regress_run_exit_hooks EXIT
    regress_leg "console-budget" leg_console_budget
    regress_summary "regress console-budget"
fi
