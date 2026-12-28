#!/usr/bin/env bash
# Stands in for the app binary of real_input_host.py: runs the Mac's own build in
# the Mac's desktop session, streams its output here and leaves nothing there.
# With DUSK_REAL_INPUT_PLAIN_START=1 the app starts without a scenario, for the
# microphone prompt, and the first line here is "pid <number>".
set -uo pipefail
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=30 "$DUSK_REAL_INPUT_HOST")
RUN=".cache/dusk-real-input-$$"
pid=""
summary=""
finish() {
    [[ -z "$summary" ]] || rm -f "$summary"
    "${SSH[@]}" "bash -s" <<REMOTE >/dev/null 2>&1
pid="\$(cat "\$HOME/$RUN/pid" 2>/dev/null)"
[[ -n "\$pid" ]] && [[ "\$(ps -p "\$pid" -o command= 2>/dev/null)" == *DuskStudio* ]] && kill -9 "\$pid"
rm -rf "\$HOME/$RUN"
REMOTE
}
trap finish EXIT
trap 'exit 143' TERM INT
extra=(DUSKSTUDIO_SKIP_STARTUP_DIALOG=1)
[[ -n "${DUSK_REAL_INPUT_PLAIN_START:-}" ]] || extra=("DUSKSTUDIO_REAL_INPUT_DRIVER=$DUSKSTUDIO_REAL_INPUT_DRIVER"
    "DUSKSTUDIO_RUN_SCENARIOS=$DUSKSTUDIO_RUN_SCENARIOS")
given="$(printf '%q ' "$DUSK_REAL_INPUT_APP" "$DUSK_REAL_INPUT_FIXTURES" "${extra[@]}")"
pid="$(timeout -k 5 90 "${SSH[@]}" "bash -s -- $given" <<REMOTE
D="\$HOME/$RUN"
under_home() { [[ "\$1" == /* ]] && echo "\$1" || echo "\$HOME/\$1"; }
APP="\$(under_home "\$1")"; BIN="\$APP/Contents/MacOS/DuskStudio"
IFS=: read -ra given_roots <<<"\$2"; shift 2
fixtures=""
for root in "\${given_roots[@]}"; do fixtures="\$fixtures\${fixtures:+:}\$(under_home "\$root")"; done
extra=(); for pair in "\$@"; do extra+=(--env "\$pair"); done
umask 077
mkdir -p "\$D/home/.config/Dusk Studio" "\$D/config" "\$D/runtime" "\$D/music" "\$D/tmp" || exit 1
echo 'scan_plugins_on_startup=0' >"\$D/home/.config/Dusk Studio/app-config.properties"
before="\$(pgrep -f "\$BIN" | sort)"
open -n --env HOME="\$D/home" --env TMPDIR="\$D/tmp" --env XDG_CONFIG_HOME="\$D/config" \
    --env XDG_DATA_HOME="\$D/home/.local/share" --env XDG_CACHE_HOME="\$D/home/.cache" \
    --env XDG_STATE_HOME="\$D/home/.local/state" --env XDG_RUNTIME_DIR="\$D/runtime" \
    --env DUSKSTUDIO_CONFIG_DIR="\$D/home/.config/Dusk Studio" --env DUSKSTUDIO_MUSIC_DIR="\$D/music" \
    --env DUSKSTUDIO_FIXTURE_DIR="\$fixtures" "\${extra[@]}" \
    --stdout "\$D/stdout.log" --stderr "\$D/stderr.log" "\$APP" || exit 1
for ((i = 0; i < 120; i++)); do
    pid="\$(pgrep -f "\$BIN" | sort | comm -13 <(printf '%s\n' "\$before") - | head -1)"
    [[ -n "\$pid" ]] && break
    sleep 0.25
done
echo "\$pid" | tee "\$D/pid"
REMOTE
)"
[[ "$pid" =~ ^[0-9]+$ ]] || { echo "the app did not start on the Mac: '$pid'" >&2; exit 90; }
[[ -z "${DUSK_REAL_INPUT_PLAIN_START:-}" ]] || echo "pid $pid"
stream() {
    "${SSH[@]}" "tail -n +1 -f \"\$HOME/$RUN/$1\" & t=\$!; while kill -0 $pid 2>/dev/null; do sleep 0.2; done; sleep 0.5; kill \$t"
}
summary="$(mktemp)"
stream stdout.log | tee "$summary" &
one=$!
stream stderr.log >&2 &
two=$!
wait "$one" "$two"
# "open" keeps the app's exit status to itself.
grep -q '=== scenarios: [0-9]* pass, 0 fail' "$summary"
