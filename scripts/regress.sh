#!/usr/bin/env bash
# Cross-platform regression runner. GitHub compiles every push and runs what it
# can on Linux and Windows; the M3 Air does the same for macOS, started from here.
# This script also runs what needs this box, the Air's own mouse and keyboard or the
# libvirt win11 guest, and whole platforms by hand when that is wanted.
#
#   scripts/regress.sh prepush               before a push: seconds to minutes, this box only
#   scripts/regress.sh mac --report          after a push: the macOS check, on the Air
#   scripts/regress.sh hands-on mac          what GitHub cannot do, one system at a time
#   scripts/regress.sh hands-on windows
#   scripts/regress.sh hands-on linux
#   scripts/regress.sh release               GitHub green, then the three hands-on runs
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
#   scripts/regress.sh clean all             remove what runs left on the mac and windows hosts
#
# Per-platform prerequisites and what each leg proves: docs/MAINTAINER-GUIDE.md,
# "Part 9b - Regression run across platforms".

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REGRESS_DIR="${REPO_ROOT}/scripts/regress"

usage() {
    cat <<'EOF'
usage: scripts/regress.sh prepush [--ctest regex] [--engine terms] [--gui terms]
       scripts/regress.sh hands-on linux|mac|windows [options]
       scripts/regress.sh release
       scripts/regress.sh [linux|mac|windows|windows-source|all] [options]
       scripts/regress.sh quick|standard [--engine terms] [--gui terms]
       scripts/regress.sh clean [mac|windows|all] [--host <user@host>]

  prepush  before a push: the lines this branch adds checked for what MSVC
           rejects, then quick. GitHub does the rest on Linux and Windows,
           and mac --report on macOS.
  hands-on what the checks of a push cannot do, one system at a time:
             linux    the speed checks (perf suite, console budget, idle
                      wake-ups) and the cases that need the ALSA sequencer
                      or realtime priority, on this box
                        --release-checks  also release metadata, the main
                                          ruleset and Patreon freshness
             mac      builds HEAD's app on the Air and runs the real-input
                      cases there, with its own mouse and keyboard
                        --host <user@host>  default marc@macbook-air.local
             windows  the same cases in the win11 guest, on the app GitHub
                      built from HEAD; the guest compiles nothing
                        --run <id>  the windows-tests.yml run to take it from
  release  before a tag: every check of HEAD on GitHub has to be green, then
           hands-on mac, windows and linux in that order, and one table. The
           linux part waits for a test in a win11 guest on this box. Does not
           tag, package or publish.

  quick    Linux development checks. With no selectors, use changed paths
           to select CTest cases plus smoke tests. Explicit selectors run
           only the requested checks. Use comma-separated scenario names
           or tag:area for --engine and --gui.
  standard Linux development build, all CTest cases and the headless suite.
           --engine narrows the headless selection and --gui adds window cases.

  linux    (default) build, tests, ctest, JUCE gate, self-test, IPC,
           scenario and manual figure legs. Where the win11 guest runs on
           this box, it is refused while the guest compiles or runs a test,
           like prepush, quick, standard and hands-on linux.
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
           self-test and the scenarios without a window
             --report            the macOS check of a pushed commit: also the
                                 window suite and the IPC self-test, on the
                                 Air's desktop, and the result on GitHub as the
                                 check a merge needs. A commit with the files of
                                 one that passed gets it without a run.
             --gui-scenarios     the same run without telling GitHub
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

  clean    remove what runs leave on the hosts, and nothing else (default all):
             mac      run folders under ~/.cache/dusk-regress whose process
                      group is gone, the regress-* branches the runner pushed
                      that no worktree has checked out, and the package run
                      folders under ~/dusk-regress-pkg; the build trees stay
             windows  the source tree, only with its .dusk-regress-tree
                      marker, and package run folders, only with their
                      .dusk-regress-run marker
           Refused for a host a run on this box is still using.

  --clean  on mac, windows, windows-source and all: once the run has ended,
           pass or fail (not after Ctrl-C), run clean for every host it used.
           For the last run of a branch.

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
    prepush)
        # Two things MSVC rejects and GCC and Clang accept: caught here in
        # seconds, where GitHub's Windows build takes minutes to say the same.
        # The orchestration contract runs a copy of this script with stub
        # runners and no checker beside it.
        if [[ -f "${REPO_ROOT}/tools/msvc-hazards.py" ]]; then
            (cd "$REPO_ROOT" && python3 tools/msvc-hazards.py) || {
                echo "regress prepush: FAILED (fix the msvc-hazards lines above first)"
                exit 1
            }
        fi
        exec bash "${REGRESS_DIR}/linux.sh" quick "$@"
        ;;
    hands-on)
        system="${1:-}"
        [[ $# -eq 0 ]] || shift
        case "$system" in
            linux) exec bash "${REGRESS_DIR}/linux.sh" hands-on "$@" ;;
            mac) exec bash "${REGRESS_DIR}/mac.sh" --hands-on "$@" ;;
            windows) exec bash "${REGRESS_DIR}/windows-hands-on.sh" "$@" ;;
            *) echo "error: hands-on takes one system: linux, mac or windows" >&2; exit 2 ;;
        esac
        ;;
    release) [[ $# == 0 ]] || { echo "error: release takes no options" >&2; exit 2; } ;;
    linux | mac | windows | windows-source | all) ;;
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
    linux | release) CLEAN_HOST="" ;;
    mac) CLEAN_HOST=mac ;;
    windows | windows-source) CLEAN_HOST=windows ;;
    all) CLEAN_HOST=all ;;
esac
if ((CLEAN)) && [[ -z "$CLEAN_HOST" ]]; then
    echo "error: --clean removes what runs leave on the mac and windows hosts; a linux run uses neither" >&2
    exit 2
fi

# The runner gets a process group of its own, so Ctrl-C or a TERM reaches it
# once, from here, and it stops its host's work the way it does when run alone.
RUNNER=""
STOPPED=0
forward_signal() {
    trap '' INT TERM
    STOPPED=$2
    kill -s "$1" -- "-${RUNNER}" 2>/dev/null || true
    wait "$RUNNER" 2>/dev/null || true
}
run_forwarding() {
    local status=0
    set -m
    bash "$@" </dev/null &
    RUNNER=$!
    set +m
    trap 'forward_signal INT 130' INT
    trap 'forward_signal TERM 143' TERM
    wait "$RUNNER" || status=$?
    trap - INT TERM
    ((STOPPED == 0)) || status=$STOPPED
    return "$status"
}

if [[ "$TARGET" != all && "$TARGET" != release ]]; then
    ((CLEAN)) || exec bash "${REGRESS_DIR}/${TARGET}.sh" "$@"
    status=0
    run_forwarding "${REGRESS_DIR}/${TARGET}.sh" "$@" || status=$?
    # An interrupted or terminated run gets no clean.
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
    [--report]=mac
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

if [[ "${DUSK_REGRESS_DRY_RUN:-0}" == 1 ]]; then
    if [[ "$TARGET" == release ]]; then
        echo "release: GitHub's checks, then hands-on mac, windows, linux"
        exit 0
    fi
    printf 'linux:   %s\n' "${LINUX_ARGS[*]-}"
    printf 'mac:     %s\n' "${MAC_ARGS[*]-}"
    printf 'windows: %s\n' "${WINDOWS_ARGS[*]-}"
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
    run_forwarding "${REGRESS_DIR}/${runner}.sh" "$@" || status=$?
    RUN_STATUS=$status
    if ((status != 0)); then
        rc=1
        if ! grep -q "^${platform}"$'\tFAIL\t' "$RECORD_FILE"; then
            printf '%s\tFAIL\trunner\t0\texit %s with no failed leg\n' "$platform" "$status" >>"$RECORD_FILE"
        fi
    fi
    return 0
}
if [[ "$TARGET" == release ]]; then
    for platform in github mac windows linux; do
        if ((rc != 0)); then
            printf '%s\tSKIP\thands-on\t0\tsomething before it failed\n' "$platform" >>"$RECORD_FILE"
            continue
        fi
        case "$platform" in
            github) run_platform github github-checks ;;
            mac) run_platform mac mac --hands-on ;;
            windows) run_platform windows windows-hands-on ;;
            linux) run_platform linux linux hands-on --release-checks --wait-for-guest ;;
        esac
        if ((RUN_STATUS == 130 || RUN_STATUS == 143)); then exit "$RUN_STATUS"; fi
    done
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

if ((CLEAN)); then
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
    exit 1
fi
printf '\nregress %s: OK\n' "$TARGET"
exit 0
