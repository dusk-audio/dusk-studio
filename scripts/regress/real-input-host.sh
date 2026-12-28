# shellcheck shell=bash
# The real-input leg of the Mac and Windows runners: real_input_host.py with its
# result in the runner's table. Sourced after common.sh.

# real_input_host <python> <system> <user@host> <app there> <fixture folders there> [options]
real_input_host() {
    local python="$1" system="$2" host="$3" app="$4" fixtures="$5"
    "$python" -B -W ignore "${REPO_ROOT}/scripts/regress/real_input_host.py" "$system" "$REAL_INPUT_WORK" \
        --host "$host" --app "$app" --fixtures "$fixtures" "${@:6}"
}

# real_input_leg <command>: the command calls real_input_host. Its folder, with
# the logs and pictures of every app start, stays when a case failed.
real_input_leg() {
    printf '\n--- real-input ---\n'
    local start=$SECONDS log rc=0 note
    REAL_INPUT_WORK="$(mktemp -d "${TMPDIR:-/tmp}/dusk-real-input.XXXXXX")"
    log="${REAL_INPUT_WORK}/run.log"
    "$@" 2>&1 | tee "$log" || rc=$?
    note="$(sed -n 's/^real input, [a-z]*: //p' "$log" | tail -1)"
    if ((rc == 0)); then
        rm -rf "$REAL_INPUT_WORK"
        regress_record real-input PASS "$((SECONDS - start))" "$note"
    else
        regress_record real-input FAIL "$((SECONDS - start))" "${note:-no result}; kept in ${REAL_INPUT_WORK}"
    fi
}
