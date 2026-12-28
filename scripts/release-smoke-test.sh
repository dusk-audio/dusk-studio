#!/usr/bin/env bash
# Prove a published artifact runs on a machine that did not build it.
#
#   scripts/release-smoke-test.sh <linux|macos> <artifact> [expected-version]
#
#     linux   <dusk-studio-X.Y.Z-Linux-<arch>.tar.xz>
#     macos   <dusk-studio-X.Y.Z-macOS-arm64.dmg>
#
# The expected version defaults to the one in the artifact's file name, so a
# mismatch between the name and what the binary reports is itself a failure.
#
# Read-only with respect to the artifact: everything is unpacked or mounted
# into a scratch directory that is removed on exit. Nothing is installed for
# the user, and no system location is touched.
#
# On Linux the app is launched under a private Xvfb display with
# WAYLAND_DISPLAY cleared. Never run this against a live session: the binary
# takes an audio device and a GL context.
#
# Each check prints one PASS or FAIL line. A single FAIL fails the run, and
# every check still runs, so one invocation reports the whole picture.

set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CONTENTS_CHECK="${REPO_ROOT}/scripts/verify-package-contents.sh"

usage() {
    echo "usage: $0 <linux|macos> <artifact> [expected-version]" >&2
    exit 2
}

[[ $# -ge 2 && $# -le 3 ]] || usage
PLATFORM="$1"
ARTIFACT="$2"
case "$PLATFORM" in linux|macos) ;; *) usage ;; esac
[[ -f "$ARTIFACT" ]] || { echo "error: no such artifact: $ARTIFACT" >&2; exit 2; }

# dusk-studio-0.13.3-Linux-x86_64.tar.xz -> 0.13.3
derive_version() {
    local base
    base="$(basename "$1")"
    base="${base#dusk-studio-}"
    printf '%s' "${base%%-*}"
}
EXPECTED_VERSION="${3:-$(derive_version "$ARTIFACT")}"
[[ -n "$EXPECTED_VERSION" ]] || { echo "error: could not derive a version" >&2; exit 2; }

failures=0
pass() { printf 'PASS  %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; failures=$((failures + 1)); }

if [[ "$PLATFORM" == "linux" ]]; then
    source "$REPO_ROOT/scripts/regress/xvfb.sh" || exit 1
fi
WORK="$(mktemp -d)" || exit 1
MOUNT=""
cleanup() {
    [[ -n "$MOUNT" ]] && hdiutil detach "$MOUNT" >/dev/null 2>&1
    [[ "$PLATFORM" == "linux" ]] && xvfb_session_stop
    rm -rf "$WORK"
    return 0
}
trap cleanup EXIT

# --- Unpack -----------------------------------------------------------------
ROOT=""
APP=""
if [[ "$PLATFORM" == "linux" ]]; then
    if tar -xf "$ARTIFACT" -C "$WORK" 2>"$WORK/untar.err"; then
        ROOT="$(find "$WORK" -mindepth 1 -maxdepth 1 -type d -print -quit)"
        APP="$ROOT/DuskStudio/DuskStudio"
        pass "unpack: $(basename "$ARTIFACT")"
    else
        fail "unpack: $(cat "$WORK/untar.err")"
    fi
else
    MOUNT="$WORK/mnt"
    mkdir -p "$MOUNT"
    # The image carries a licence agreement, so hdiutil blocks for an answer and
    # closes stdin once it has one. Read hdiutil's status, not the pipeline's,
    # which would come from the SIGPIPEd yes.
    set +o pipefail
    yes | hdiutil attach -nobrowse -readonly -noverify -noautoopen \
                  -mountpoint "$MOUNT" "$ARTIFACT" >/dev/null 2>&1
    mount_rc=${PIPESTATUS[1]}
    set -o pipefail
    if [[ $mount_rc -eq 0 ]]; then
        ROOT="$MOUNT"
        APP="$MOUNT/DuskStudio.app/Contents/MacOS/DuskStudio"
        pass "mount: $(basename "$ARTIFACT")"
    else
        MOUNT=""
        fail "mount: hdiutil returned $mount_rc"
    fi
fi

# --- Package contents -------------------------------------------------------
if [[ -n "$ROOT" ]]; then
    if [[ -x "$CONTENTS_CHECK" ]]; then
        if out="$("$CONTENTS_CHECK" "$PLATFORM" "$ROOT" 2>&1)"; then
            pass "package contents"
        else
            fail "package contents: $(printf '%s' "$out" | tr '\n' ' ')"
        fi
    else
        fail "package contents: $CONTENTS_CHECK is missing"
    fi
else
    fail "package contents: nothing was unpacked"
fi

# --- Checksum signature -----------------------------------------------------
# Only when the artifact was downloaded beside its checksum file: the smoke test
# takes one artifact, so this is skipped rather than failed when the release's
# SHA256SUMS and signature are not next to it.
ART_DIR="$(cd "$(dirname "$ARTIFACT")" && pwd)"
PUBKEY="${REPO_ROOT}/packaging/release-signing.pub"
if [[ -f "$ART_DIR/SHA256SUMS" && -f "$ART_DIR/SHA256SUMS.asc" ]]; then
    if ! grep -q 'BEGIN PGP PUBLIC KEY BLOCK' "$PUBKEY" 2>/dev/null; then
        echo "SKIP  checksum signature: no release key in packaging/release-signing.pub yet"
    elif ! command -v gpg >/dev/null 2>&1; then
        echo "SKIP  checksum signature: gpg is not installed"
    else
        keyring="$WORK/gnupg"
        mkdir -p "$keyring"
        chmod 700 "$keyring"
        if GNUPGHOME="$keyring" gpg --batch --quiet --import "$PUBKEY" 2>/dev/null \
           && GNUPGHOME="$keyring" gpg --batch --verify \
                "$ART_DIR/SHA256SUMS.asc" "$ART_DIR/SHA256SUMS" >/dev/null 2>&1; then
            pass "checksum signature"
        else
            fail "checksum signature does not verify against packaging/release-signing.pub"
        fi
        # The signature covers the checksum file; this is what ties the artifact
        # in hand to it.
        if expected_hash="$(ARTIFACT_NAME="$(basename "$ARTIFACT")" awk '
            substr($0, 67) == ENVIRON["ARTIFACT_NAME"] {
                ++count
                hash = substr($0, 1, 64)
                marker = substr($0, 65, 2)
                if (length(hash) != 64 || hash ~ /[^0-9a-fA-F]/ ||
                    (marker != "  " && marker != " *")) invalid = 1
                expected = tolower(hash)
            }
            END {
                if (count != 1 || invalid) exit 1
                print expected
            }
        ' "$ART_DIR/SHA256SUMS")"; then
            hash_command=(sha256sum)
            command -v sha256sum >/dev/null 2>&1 || hash_command=(shasum -a 256)
            if actual_hash="$("${hash_command[@]}" < "$ARTIFACT" | awk '{ print $1 }')" \
               && [[ "$actual_hash" == "$expected_hash" ]]; then
                pass "checksum matches the artifact"
            else
                fail "the artifact's checksum is not the one SHA256SUMS records"
            fi
        else
            fail "checksum manifest must contain exactly one valid entry for $(basename "$ARTIFACT")"
        fi
    fi
else
    echo "SKIP  checksum signature: SHA256SUMS and SHA256SUMS.asc are not beside the artifact"
fi

# --- Launch under a private display where one is needed ---------------------
run_app() {
    # Run in a subshell so the watchdog owns the executable's PID.
    if [[ "$PLATFORM" == "linux" ]]; then
        kill -0 "$XVFB_PID" 2>/dev/null || return 1
        exec env -u WAYLAND_DISPLAY DISPLAY="$XVFB_DISPLAY" "$@"
    else
        exec "$@"
    fi
}

if [[ "$PLATFORM" == "linux" && -n "$ROOT" ]]; then
    if ! XVFB_SCREEN=1280x800x24 xvfb_session_start; then
        fail "Xvfb did not start a private display"
        ROOT=""
    fi
fi

# --- Bounded packaged probes ------------------------------------------------
# Bounded with a wait loop rather than `timeout`: macOS has no GNU timeout, and
# a check that cannot run on one of the two platforms is not much of a check.
wait_bounded() {
    local pid="$1" limit="$2" waited=0
    while kill -0 "$pid" 2>/dev/null; do
        if [[ $waited -ge $limit ]]; then
            kill -9 "$pid" 2>/dev/null
            wait "$pid" 2>/dev/null
            return 124
        fi
        sleep 1
        waited=$((waited + 1))
    done
    wait "$pid"
}

if [[ -n "$ROOT" && -x "$APP" ]]; then
    version_log="$WORK/version.log"
    run_app "$APP" --version >"$version_log" &
    wait_bounded "$!" 30
    version_rc=$?
    if [[ $version_rc -eq 124 ]]; then
        fail "--version did not terminate within 30s"
    elif [[ $version_rc -ne 0 ]]; then
        fail "--version exited $version_rc"
    elif grep -Fxq "Dusk Studio $EXPECTED_VERSION" "$version_log"; then
        pass "--version reports $EXPECTED_VERSION"
    else
        fail "--version reported \"$(head -n 1 "$version_log")\", expected $EXPECTED_VERSION"
    fi
elif [[ -n "$ROOT" ]]; then
    fail "--version: no executable at $APP"
fi

if [[ -n "$ROOT" && -x "$APP" ]]; then
    selftest_log="$WORK/selftest.log"
    run_app env DUSKSTUDIO_RUN_SELFTEST=1 "$APP" >"$selftest_log" 2>&1 &
    app_pid=$!
    wait_bounded "$app_pid" 180
    selftest_rc=$?

    if [[ $selftest_rc -eq 124 ]]; then
        fail "self-test did not terminate within 180s"
    elif [[ $selftest_rc -ne 0 ]]; then
        fail "self-test exited $selftest_rc"
        tail -n 10 "$selftest_log" >&2
    elif grep -q '^\[FAIL\]' "$selftest_log"; then
        fail "self-test reported: $(grep -m3 '^\[FAIL\]' "$selftest_log" | tr '\n' ' ')"
    elif ! grep -q '^\[PASS\]' "$selftest_log" || ! grep -Fxq '=== End of Self-Test ===' "$selftest_log"; then
        fail "self-test report missing or incomplete"
    else
        pass "headless self-test"
    fi
fi

# An empty file exercises the helper's scan protocol without loading user plugins.
if [[ -n "$ROOT" ]]; then
    helper="$(dirname "$APP")/dusk-studio-plugin-host"
    probe="$WORK/empty.clap"
    scan_log="$WORK/scan.log"
    expected_scan='==DUSK_SCAN_BEGIN==
{"version":1,"descriptors":[]}
==DUSK_SCAN_END=='
    if [[ ! -x "$helper" ]]; then
        fail "plugin scan: no executable at $helper"
    elif ! : >"$probe"; then
        fail "plugin scan: could not create the probe"
    else
        run_app "$helper" --scan-native clap "$probe" >"$scan_log" 2>"$WORK/scan.err" &
        wait_bounded "$!" 30
        scan_rc=$?
        if [[ $scan_rc -eq 124 ]]; then
            fail "plugin scan did not terminate within 30s"
        elif [[ $scan_rc -ne 0 ]]; then
            fail "plugin scan exited $scan_rc"
            tail -n 10 "$WORK/scan.err" >&2
        elif [[ "$(<"$scan_log")" != "$expected_scan" ]]; then
            fail "plugin scan did not return the expected empty descriptor list"
        else
            pass "plugin scan returned no descriptors for an empty file"
        fi
    fi
fi

echo
if [[ $failures -eq 0 ]]; then
    echo "release smoke test: all checks passed ($PLATFORM, $EXPECTED_VERSION)"
    exit 0
fi
echo "release smoke test: $failures check(s) failed ($PLATFORM, $EXPECTED_VERSION)" >&2
exit 1
