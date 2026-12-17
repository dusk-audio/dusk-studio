#!/usr/bin/env bash
# Cross-platform regression runner. Re-verifies Dusk Studio on Linux (this box),
# macOS (the M3 Air build node over ssh) and Windows (the libvirt win11 guest).
#
#   scripts/regress.sh                       linux legs only (default)
#   scripts/regress.sh linux --perf
#   scripts/regress.sh mac
#   scripts/regress.sh mac --dmg <dusk-studio-X.Y.Z-macOS-arm64.dmg>
#   scripts/regress.sh mac --release-run <id>
#   scripts/regress.sh mac --window-activation-only
#   scripts/regress.sh linux --tarball <dusk-studio-X.Y.Z-Linux-x86_64.tar.xz>
#   scripts/regress.sh windows --msi <path>
#   scripts/regress.sh windows --release-run <id> --fixtures-run <id>
#   scripts/regress.sh windows --installed X.Y.Z
#   scripts/regress.sh all --msi <path>
#   scripts/regress.sh all --release-run <id>
#   scripts/regress.sh windows-source        build + ctest HEAD in the win11 guest
#   scripts/regress.sh prepush               linux, mac and windows source legs
#   scripts/regress.sh prepush --clean       the same, then what it leaves on the hosts goes
#   scripts/regress.sh clean all             remove what runs left on the mac and windows hosts
#
# Per-platform prerequisites and what each leg proves: docs/MAINTAINER-GUIDE.md,
# "Part 9b - Regression run across platforms".

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REGRESS_DIR="${REPO_ROOT}/scripts/regress"

usage() {
    cat <<'EOF'
usage: scripts/regress.sh [linux|mac|windows|windows-source|all|prepush] [options]
       scripts/regress.sh quick [--ctest regex] [--engine terms] [--gui terms]
       scripts/regress.sh standard [--engine terms] [--gui terms]
       scripts/regress.sh release
       scripts/regress.sh clean [mac|windows|all] [--host <user@host>]

  quick    Linux development checks. With no selectors, use changed paths
           to select CTest cases plus smoke tests. Explicit selectors run
           only the requested checks. Use comma-separated scenario names
           or tag:area for --engine and --gui.
  standard Linux development build, all CTest cases and the headless suite.
           --engine narrows the headless selection and --gui adds window cases.
           Neither development mode counts as prepush.
  release  Clean source builds and prepush with performance, realtime and
           release readiness checks. Does not tag, package or publish.

  linux    (default) build, tests, ctest, JUCE gate, self-test, IPC,
           scenario and manual figure legs
             --perf              also run the engine perf suite against
                                 tools/perf-ratchet.tsv (this box only)
             --rtsan             also build the app with Clang's
                                 RealtimeSanitizer in build-rtsan/ and run
                                 the self-test and the headless scenario
                                 suite on it (bash scripts/regress/rtsan.sh
                                 runs those legs alone)
             --vst3 <path>       plugin for the out-of-process host test
                                 (default: the first ~/.vst3/*.vst3)
             --scenarios         run the scenario legs (the default)
             --no-scenarios      leave the scenario legs out
             --gui-scenarios     also run the GUI scenario suite
             --scenarios-only    scenario legs only, against the binary
                                 already in build/
             --release-checks    also the pre-tag legs: release metadata,
                                 the main ruleset, Patreon freshness
             --no-capture        leave out capture-screenshots, which runs
                                 docs/capture-screenshots.sh against build/
                                 into a scratch folder and fails naming any
                                 figure the run did not write
             --tarball <path>    package mode: extract, smoke-test and
                                 install this release tarball in a scratch
                                 HOME, then run the self-test, IPC and
                                 scenario legs (GUI included) against the
                                 installed launcher instead of build/
             --release-run <id>  package mode with the release-linux-<arch>
                                 tarball of that release.yml run
  mac      drive the M3 Air over ssh: push HEAD, configure, build, ctest,
           headless self-test
             --host <user@host>  default marc@macbook-air.local
             --dmg <path>        package mode: install this disk image into
                                 /Applications on the Air, build the fixture
                                 plug-ins there from this checkout's HEAD, run
                                 the engine suite over ssh, then the GUI suite
                                 and the window-activation cases in the desktop
                                 session, answering the macOS privacy prompts
                                 over Screen Sharing
             --release-run <id>  package mode with the release-macos disk
                                 image of that release.yml run, and fixtures
                                 from the commit the run built
             --window-activation-only
                                 only the window-activation cases of package
                                 mode, against the app already installed
  windows  drive the libvirt win11 guest from this box: install the MSI into
           Program Files (the runner accepts the test guest's UAC prompt),
           then the self-test, handoff, session-close, window-activation,
           scenario and isolation legs against the installed app
             --msi <path>          installer to test
             --release-run <id>    download the release-windows artifact instead
             --fixtures <dir>      Windows builds of the fixture plug-ins, laid
                                   out as build-tests/ lays them out
             --fixtures-run <id>   the duskstudio-windows-fixtures artifact of
                                   that windows-tests.yml run instead
             --reinstall           uninstall this package, and any per-user
                                   install, first
             --extract-only        unpack with msiexec /a instead of installing:
                                   no UAC, for runner development only
             --no-scenarios        leave the scenario legs out
             --installed X.Y.Z     only the window-activation phase and the
                                   isolation audit, against the package the
                                   guest already has installed, which must be
                                   X.Y.Z; installs nothing
  windows-source
           drive the libvirt win11 guest over ssh: bring its CI-equivalent
           tree to HEAD, build CI's targets, run the Mesa check and ctest.
           No options; DUSK_REGRESS_WIN_HOST, DUSK_REGRESS_WIN_KEY and
           DUSK_REGRESS_WIN_ROOT override the guest, key and tree
  all      linux, then mac, then windows (windows needs --msi/--release-run),
           then one table of every platform's legs. Options are routed to the
           platform that owns them, so `all --perf --msi <path>` is one run
           with both. --release-run goes to all three, so `all --release-run
           <id>` tests that release run's tarball, disk image and installer,
           and refuses a run that has not completed successfully; a
           platform given a local package (--tarball, --dmg, --msi) tests
           that one instead. DUSK_REGRESS_DRY_RUN=1 prints the routing and
           stops.

  prepush  before asking for a push: the linux, mac and windows-source legs
           and one result table. The Windows VM waits for Linux to pass.
           mac runs concurrently on the separate build node.
           GUI scenarios are enabled by default on Linux.
           The linux options above go to linux and --host to mac; package
           options, the windows package options among them, are refused,
           since a push is about this checkout. Each platform's full output
           goes to a log in $TMPDIR/dusk-prepush.*, removed when the run ends
           OK and named under the table when it does not. A run removes the
           folders of earlier runs, and the scratch folders failed capture
           and GNOME session legs kept, once they are over a week old.

  clean    remove what runs leave on the hosts, and nothing else (default all):
             mac      run folders under ~/.cache/dusk-regress whose process
                      group is gone, the regress-* branches the runner pushed
                      that no worktree has checked out, and the package run
                      folders under ~/dusk-regress-pkg; the build trees stay
             windows  the source tree, only with its .dusk-regress-tree
                      marker, and package run folders, only with their
                      .dusk-regress-run marker
           Refused for a host a run on this box is still using.

  --clean  on mac, windows, windows-source, all and prepush: once the run has
           ended, pass or fail (not after Ctrl-C), run clean for every host it
           used. For the last run of a branch.

  -h, --help   this text
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    usage
    exit 0
fi

TARGET="linux"
if [[ $# -gt 0 && "$1" != -* ]]; then
    TARGET="$1"
    shift
fi

case "$TARGET" in
    quick | standard) exec bash "${REGRESS_DIR}/linux.sh" "$TARGET" "$@" ;;
    release)
        [[ $# == 0 ]] || { echo "error: release takes no options" >&2; exit 2; }
        export DUSK_REGRESS_REBUILD=1 DUSK_REGRESS_SERIAL_LOCAL=1
        TARGET=prepush
        set -- --perf --rtsan --release-checks --clean
        ;;
    linux | mac | windows | windows-source | all | prepush) ;;
    clean) exec bash "${REGRESS_DIR}/clean.sh" "$@" ;;
    *)
        usage >&2
        echo >&2
        echo "error: unknown target '$TARGET'" >&2
        exit 2
        ;;
esac

# --clean belongs to no platform runner: it is taken out here, and clean.sh runs
# once the runs are over, for the hosts they used, with the same --host.
CLEAN=0
CLEAN_ARGS=()
kept_args=()
previous=""
for arg in "$@"; do
    if [[ "$arg" == --clean ]]; then
        CLEAN=1
    else
        kept_args+=("$arg")
        [[ "$previous" != --host ]] || CLEAN_ARGS=(--host "$arg")
    fi
    previous="$arg"
done
set -- ${kept_args[@]+"${kept_args[@]}"}
case "$TARGET" in
    linux) CLEAN_HOST="" ;;
    mac) CLEAN_HOST=mac ;;
    windows | windows-source) CLEAN_HOST=windows ;;
    all | prepush) CLEAN_HOST=all ;;
esac
if ((CLEAN)) && [[ -z "$CLEAN_HOST" ]]; then
    echo "error: --clean removes what runs leave on the mac and windows hosts; a linux run uses neither" >&2
    exit 2
fi

if [[ "$TARGET" != all && "$TARGET" != prepush ]]; then
    ((CLEAN)) || exec bash "${REGRESS_DIR}/${TARGET}.sh" "$@"
    # The runner gets a process group of its own, so Ctrl-C or a TERM reaches it
    # once, from here, and it stops its host's work the way it does when run
    # alone. An interrupted or terminated run gets no clean.
    set -m
    bash "${REGRESS_DIR}/${TARGET}.sh" "$@" </dev/null &
    runner=$!
    set +m
    forward_signal() {
        trap '' INT TERM
        kill -s "$1" -- "-${runner}" 2>/dev/null || true
        wait "$runner" 2>/dev/null || true
        exit "$2"
    }
    trap 'forward_signal INT 130' INT
    trap 'forward_signal TERM 143' TERM
    status=0
    wait "$runner" || status=$?
    trap - INT TERM
    if ((status == 130 || status == 143)); then exit "$status"; fi
    clean_status=0
    bash "${REGRESS_DIR}/clean.sh" "$CLEAN_HOST" ${CLEAN_ARGS[@]+"${CLEAN_ARGS[@]}"} || clean_status=$?
    if ((status != 0)); then exit "$status"; fi
    exit "$clean_status"
fi

# `all` runs three scripts that each reject options they do not know, so the
# shared command line has to be split by owner first. An option nobody claims is
# a typo: routing it nowhere would run the whole matrix and silently ignore it.
# An option with several owners goes to each of them: one release run feeds
# every platform that tests its packages.
declare -A OPTION_OWNER=(
    [--perf]=linux
    [--rtsan]=linux
    [--vst3]=linux
    [--scenarios]=linux
    [--no-scenarios]="linux windows"
    [--gui-scenarios]=linux
    [--scenarios-only]=linux
    [--release-checks]=linux
    [--no-capture]=linux
    [--tarball]=linux
    [--host]=mac
    [--dmg]=mac
    [--msi]=windows
    [--fixtures]=windows
    [--fixtures-run]=windows
    [--reinstall]=windows
    [--extract-only]=windows
    [--release-run]="linux mac windows"
)
declare -A OPTION_TAKES_VALUE=(
    [--vst3]=1
    [--tarball]=1
    [--host]=1
    [--dmg]=1
    [--msi]=1
    [--fixtures]=1
    [--fixtures-run]=1
    [--release-run]=1
)

LINUX_ARGS=()
MAC_ARGS=()
WINDOWS_ARGS=()

route_option() {
    local platform="$1" option="$2" value="${3-}"
    case "$platform" in
        linux) LINUX_ARGS+=("$option") ;;
        mac) MAC_ARGS+=("$option") ;;
        windows) WINDOWS_ARGS+=("$option") ;;
    esac
    if [[ $# -lt 3 ]]; then return 0; fi
    case "$platform" in
        linux) LINUX_ARGS+=("$value") ;;
        mac) MAC_ARGS+=("$value") ;;
        windows) WINDOWS_ARGS+=("$value") ;;
    esac
    return 0
}

# A local package already names that platform's package, so a release run
# alongside it is for the platforms that have none.
declare -A LOCAL_PACKAGE=()
for arg in "$@"; do
    case "$arg" in
        --tarball) LOCAL_PACKAGE[linux]=1 ;;
        --dmg) LOCAL_PACKAGE[mac]=1 ;;
        --msi) LOCAL_PACKAGE[windows]=1 ;;
    esac
done

while [[ $# -gt 0 ]]; do
    owner="${OPTION_OWNER[$1]:-}"
    if [[ "$1" == --release-run ]]; then
        owner=""
        for platform in linux mac windows; do
            [[ -n "${LOCAL_PACKAGE[$platform]:-}" ]] || owner="${owner:+${owner} }${platform}"
        done
        if [[ -z "$owner" ]]; then
            echo "error: every platform has a local package; --release-run would test nothing" >&2
            exit 2
        fi
    fi
    if [[ "$TARGET" == prepush && -n "$owner" ]]; then
        kept=""
        for platform in $owner; do
            [[ "$platform" == windows ]] || kept="${kept:+${kept} }${platform}"
        done
        owner="$kept"
        if [[ -z "$owner" ]]; then
            echo "error: $1 is for the Windows package run; prepush runs the Windows source leg" >&2
            exit 2
        fi
    fi
    if [[ -z "$owner" ]]; then
        usage >&2
        echo >&2
        echo "error: no platform takes the option '$1'" >&2
        exit 2
    fi
    if [[ -n "${OPTION_TAKES_VALUE[$1]:-}" ]]; then
        [[ $# -ge 2 ]] || { echo "error: $1 needs a value" >&2; exit 2; }
        for platform in $owner; do route_option "$platform" "$1" "$2"; done
        shift 2
    else
        for platform in $owner; do route_option "$platform" "$1"; done
        shift
    fi
done

if [[ "$TARGET" == prepush ]]; then
    prepush_has_gui=0
    for arg in ${LINUX_ARGS[@]+"${LINUX_ARGS[@]}"} ${MAC_ARGS[@]+"${MAC_ARGS[@]}"}; do
        case "$arg" in
            --gui-scenarios) prepush_has_gui=1 ;;
            --tarball | --dmg | --release-run | --scenarios-only)
                echo "error: prepush builds and tests this checkout; $arg does not belong in it" >&2
                exit 2
                ;;
        esac
    done
    ((prepush_has_gui)) || LINUX_ARGS+=(--gui-scenarios)
fi

if [[ "${DUSK_REGRESS_DRY_RUN:-0}" == 1 ]]; then
    [[ -z ${DUSK_REGRESS_REBUILD:-} ]] || echo "build:   --clean-first on all hosts"
    printf 'linux:   %s\n' "${LINUX_ARGS[*]-}"
    printf 'mac:     %s\n' "${MAC_ARGS[*]-}"
    if [[ "$TARGET" == prepush ]]; then
        printf 'windows: source leg (windows-source.sh)\n'
    else
        printf 'windows: %s\n' "${WINDOWS_ARGS[*]-}"
    fi
    ((!CLEAN)) || printf 'clean:   all %s\n' "${CLEAN_ARGS[*]-}" | sed 's/ *$//'
    exit 0
fi

RECORD_FILE="$(mktemp "${TMPDIR:-/tmp}/dusk-regress-all.XXXXXX")"
trap 'rm -f "$RECORD_FILE"' EXIT
export DUSK_REGRESS_RECORD_FILE="$RECORD_FILE"

# A runner that dies before its first leg (a usage error, a missing tool)
# records nothing, so its exit status gets a row of its own.
rc=0
RUN_STATUS=0
# run_platform <platform> <runner> [options]: the platform labels the rows,
# the runner is the script under scripts/regress/ that records them.
run_platform() {
    local platform="$1" runner="$2" status=0
    shift 2
    # Keep the wrapper alive until its runner finishes signal cleanup.
    if [[ "$TARGET" == prepush ]]; then
        trap ':' INT TERM
        printf '%s %s started\n' "$(date '+%F %T')" "$runner"
    fi
    bash "${REGRESS_DIR}/${runner}.sh" "$@" || status=$?
    RUN_STATUS=$status
    if [[ "$TARGET" == prepush ]]; then
        printf '%s %s finished, exit %s\n' "$(date '+%F %T')" "$runner" "$status"
        # This runs in the background, so the parent learns of a runner that
        # was stopped from the log folder.
        if ((status == 130 || status == 143)); then : >"${LOG_DIR}/${platform}.stopped"; fi
    fi
    if ((status != 0)); then
        rc=1
        if ! grep -q "^${platform}"$'\tFAIL\t' "$RECORD_FILE"; then
            printf '%s\tFAIL\trunner\t0\texit %s with no failed leg\n' "$platform" "$status" >>"$RECORD_FILE"
        fi
    fi
    return 0
}
if [[ "$TARGET" == prepush ]]; then
    # Two things MSVC rejects and GCC and Clang accept, in the lines this
    # branch adds: caught here in seconds, where the Windows leg's build takes
    # ten minutes to say the same. The orchestration contract runs a copy of
    # this script with stub runners and no checker beside it.
    if [[ -f "${REPO_ROOT}/tools/msvc-hazards.py" ]] \
        && ! (cd "${REPO_ROOT}" && python3 tools/msvc-hazards.py); then
        echo "regress prepush: FAILED (fix the msvc-hazards lines above first)"
        exit 1
    fi
    # A run holds the lock in its log folder until its last runner exits, so a
    # folder whose lock is free belongs to no live run. The capture leg and the
    # legs on a private GNOME session keep their scratch folders when they fail.
    find "${TMPDIR:-/tmp}" -mindepth 1 -maxdepth 1 -type d \
        \( -name 'dusk-prepush.*' -o -name 'dusk-capture.*' -o -name 'duskstudio-gnome-activation.*' \
        -o -name 'duskstudio-gnome-drop.*' -o -name 'duskstudio-native-activation.*' \
        -o -name 'duskstudio-native-gui.*' -o -name 'duskstudio-gnome-native-embed.*' \
        -o -name 'duskstudio-native-mastering-lists.*' -o -name 'duskstudio-native-context-menu.*' -o -name 'duskstudio-native-alerts.*' \
        -o -name 'duskstudio-native-console-editors.*' -o -name 'duskstudio-native-console-input.*' \
        -o -name 'duskstudio-native-dialogs.*' \
        -o -name 'duskstudio-a11y-probe.*' \) \
        -user "$(id -u)" -mmin +$((7 * 24 * 60)) -print0 \
        | while IFS= read -r -d '' stale; do
            flock -n "${stale}/.lock" rm -rf -- "$stale" || true
        done || true
    # The outputs would interleave, so each goes to a log that
    # outlives the run unless it ends OK; run_platform's rc is lost in the
    # background, but a failing runner always leaves a FAIL row, which the check
    # below reads.
    LOG_DIR="$(mktemp -d "${TMPDIR:-/tmp}/dusk-prepush.XXXXXX")"
    exec {LOG_LOCK_FD}>"${LOG_DIR}/.lock"
    flock "$LOG_LOCK_FD"
    stop_runners() {
        trap '' INT TERM
        local -a runner_pids=($(jobs -pr)) targets=()
        local caller_group
        caller_group=$(ps -o pgid= -p "$$")
        # timeout creates separate groups. Snapshot the whole tree before
        # signalling, while the parent links still identify its descendants.
        targets=($(ps -eo pid=,ppid=,pgid= | awk -v roots="${runner_pids[*]}" -v caller="$caller_group" '
            BEGIN { n = split(roots, ids, " "); for (i = 1; i <= n; ++i) root[ids[i]] = 1 }
            { parent[$1] = $2; group[$1] = $3 }
            END {
                for (pid in parent) {
                    ancestor = pid
                    while (ancestor in parent && !root[ancestor]) ancestor = parent[ancestor]
                    if (root[ancestor]) {
                        target[pid] = 1
                        if (group[pid] != caller + 0) groups[group[pid]] = 1
                    }
                }
                for (pgid in groups) print "-" pgid
                for (pid in target) print pid
            }'))
        kill -TERM -- "${targets[@]}" 2>/dev/null || true
        wait
        exit 130
    }
    trap stop_runners INT TERM
    set -m
    run_platform linux linux ${LINUX_ARGS[@]+"${LINUX_ARGS[@]}"} >"${LOG_DIR}/linux.log" 2>&1 &
    linux_pid=$!
    run_platform mac mac ${MAC_ARGS[@]+"${MAC_ARGS[@]}"} >"${LOG_DIR}/mac.log" 2>&1 &
    if [[ "${DUSK_REGRESS_SERIAL_LOCAL:-1}" != 0 ]]; then
        echo "prepush: linux then windows, mac in parallel; logs in ${LOG_DIR}"
        if ! wait "$linux_pid" || grep -q $'^linux\tFAIL\t' "$RECORD_FILE"; then
            rc=1
            CLEAN_HOST=mac
            printf 'windows\tSKIP\tsource\t0\tLinux failed\n' >>"$RECORD_FILE"
            echo "prepush: Linux failed, skipping Windows"
        fi
    else
        echo "prepush: linux, mac and windows running; logs in ${LOG_DIR}"
    fi
    if ((rc == 0)); then
        run_platform windows windows-source >"${LOG_DIR}/windows.log" 2>&1 &
    fi
    wait
    set +m
    trap - INT TERM
else
    # A runner that stopped on Ctrl-C or a TERM ends `all` there: the rest of
    # the platforms do not start, and nothing is cleaned.
    for platform in linux mac windows; do
        case "$platform" in
            linux) run_platform linux linux ${LINUX_ARGS[@]+"${LINUX_ARGS[@]}"} ;;
            mac) run_platform mac mac ${MAC_ARGS[@]+"${MAC_ARGS[@]}"} ;;
            windows) run_platform windows windows ${WINDOWS_ARGS[@]+"${WINDOWS_ARGS[@]}"} ;;
        esac
        if ((RUN_STATUS == 130 || RUN_STATUS == 143)); then
            printf '\nregress all: stopped in %s (exit %s); the platforms after it did not run\n' "$platform" "$RUN_STATUS"
            exit "$RUN_STATUS"
        fi
    done
fi

STOPPED=""
if [[ "$TARGET" == prepush ]]; then
    for platform in linux mac windows; do
        [[ ! -e "${LOG_DIR}/${platform}.stopped" ]] || STOPPED="${STOPPED}${STOPPED:+, }${platform}"
    done
fi
if ((CLEAN)) && [[ -n "$STOPPED" ]]; then
    printf '\nregress %s: no clean, a runner was stopped (%s)\n' "$TARGET" "$STOPPED"
elif ((CLEAN)); then
    clean_status=0
    bash "${REGRESS_DIR}/clean.sh" "$CLEAN_HOST" ${CLEAN_ARGS[@]+"${CLEAN_ARGS[@]}"} || clean_status=$?
    if ((clean_status != 0)); then
        rc=1
        grep -q $'\tFAIL\tclean\t' "$RECORD_FILE" \
            || printf 'clean\tFAIL\trunner\t0\texit %s with no failed leg\n' "$clean_status" >>"$RECORD_FILE"
    fi
fi

printf '\n===== regress %s =====\n' "$TARGET"
printf '%-6s %-40s %8s  %s\n' "RESULT" "LEG" "SECONDS" "NOTE"
while IFS=$'\t' read -r platform status name secs note; do
    printf '%-6s %-40s %8s  %s\n' "$status" "${platform}/${name}" "$secs" "$note"
done <"$RECORD_FILE"
if ((rc != 0)) || grep -q $'^[a-z]*\tFAIL\t' "$RECORD_FILE"; then
    printf '\nregress %s: FAILED\n' "$TARGET"
    [[ -z "${LOG_DIR:-}" ]] || printf 'logs kept: %s/{linux,mac,windows}.log\n' "$LOG_DIR"
    exit 1
fi
printf '\nregress %s: OK\n' "$TARGET"
[[ -z "${LOG_DIR:-}" ]] || rm -rf -- "$LOG_DIR"
exit 0
