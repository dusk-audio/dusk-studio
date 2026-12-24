#!/usr/bin/env bash
# Stands in for the app binary of real_input_host.py: runs the Windows guest's own
# copy of the app in the guest's desktop session, streams its output here and
# leaves nothing there. ssh is not in that session, so a scheduled task starts it.
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HOST="$DUSK_REAL_INPUT_HOST"
SSH=(-i "$DUSK_REAL_INPUT_KEY" -o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=30)
D="$DUSK_REAL_INPUT_GUEST_DIR"
TASK=dusk-real-input
work="$(mktemp -d)"
# Names this run in the guest's folder, so that it stops and removes only its own.
owner="$$-$RANDOM$RANDOM"
MINE="if ((Get-Content '$D\\owner.txt' -ErrorAction SilentlyContinue) -ne '$owner') { exit 3 };"
guest() { ssh "${SSH[@]}" "$HOST" "$1" </dev/null; }
finish() {
    local rc=$? found=0
    guest "$MINE if (Test-Path '$D\\pid.txt') { Get-Process -Id (Get-Content '$D\\pid.txt') -ErrorAction SilentlyContinue | Where-Object { \$_.ProcessName -eq 'DuskStudio' } | Stop-Process -Force; Start-Sleep -Milliseconds 300 }; schtasks /end /tn $TASK 2>\$null | Out-Null; schtasks /delete /tn $TASK /f 2>\$null | Out-Null; exit 0" >&2 || found=$?
    if ((found == 3)); then rm -rf "$work"; exit "$rc"; fi
    found=0
    [[ ! -d "${logs:-}" ]] || timeout 10 scp -q "${SSH[@]}" "$HOST:${D//\\//}/windows.log" "$logs/windows.log" 2>/dev/null
    guest "$MINE for (\$i = 0; \$i -lt 10 -and (Test-Path '$D'); \$i++) { Remove-Item -Recurse -Force '$D' -ErrorAction SilentlyContinue; if (Test-Path '$D') { Start-Sleep -Milliseconds 300 } }; if (Test-Path '$D') { exit 1 }; exit 0" >&2 || found=$?
    if ((found != 0 && found != 3)); then
        echo "left in the guest: $D" >&2
        ((rc != 0)) || rc=95
    fi
    rm -rf "$work"
    exit "$rc"
}
trap finish EXIT
trap 'exit 143' TERM INT
# The folder of this run's logs here, for the guest's window order and focus.
logs="$(dirname "$DUSKSTUDIO_CONFIG_DIR")"
cat >"$work/env.txt" <<ENV
USERPROFILE=$D\\home
HOME=$D\\home
HOMEDRIVE=C:
HOMEPATH=${D#C:}\\home
APPDATA=$D\\home\\AppData\\Roaming
LOCALAPPDATA=$D\\home\\AppData\\Local
TEMP=$D\\temp
TMP=$D\\temp
DUSKSTUDIO_CONFIG_DIR=$D\\config
DUSKSTUDIO_MUSIC_DIR=$D\\music
DUSKSTUDIO_FIXTURE_DIR=$DUSK_REAL_INPUT_FIXTURES
DUSKSTUDIO_REAL_INPUT_DRIVER=$DUSKSTUDIO_REAL_INPUT_DRIVER
DUSKSTUDIO_RUN_SCENARIOS=$DUSKSTUDIO_RUN_SCENARIOS
DUSK_REAL_INPUT_EXE=$DUSK_REAL_INPUT_APP
ENV
guest "if (Test-Path '$D') { 'another run is using $D'; exit 1 }; New-Item -ItemType Directory '$D' | Out-Null; Set-Content '$D\\owner.txt' '$owner'; New-Item -ItemType Directory -Force '$D\\config','$D\\music','$D\\temp','$D\\home\\AppData\\Roaming','$D\\home\\AppData\\Local','$D\\home\\Documents','$D\\home\\Music','$D\\home\\Desktop' | Out-Null; Set-Content '$D\\config\\app-config.properties' 'scan_plugins_on_startup=0'" >&2 || exit 91
scp -q "${SSH[@]}" "$work/env.txt" "$HERE/real-input-run.ps1" "$HERE/real-input-tail.ps1" "$HOST:${D//\\//}/" || exit 92
guest "schtasks /create /tn $TASK /tr 'powershell -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File $D\\real-input-run.ps1' /sc once /st 23:59 /it /f | Out-Null; schtasks /run /tn $TASK | Out-Null; exit \$LASTEXITCODE" >&2 || exit 93
stream() { guest "powershell -NoProfile -ExecutionPolicy Bypass -File $D\\real-input-tail.ps1 $1"; }
stream stdout.log &
one=$!
stream stderr.log >&2 &
two=$!
wait "$one" "$two"
code="$(guest "Get-Content '$D\\exit.txt'" | tr -d '\r')"
# A crash has a code far outside what an exit status here can hold.
[[ "$code" =~ ^[0-9]+$ ]] && ((code < 90)) && exit "$code"
echo "the app ended with '$code' in the guest" >&2
exit 94
