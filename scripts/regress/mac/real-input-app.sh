#!/usr/bin/env bash
# The driver reads the app's stdout and stderr directly over one SSH session.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
printf -v command 'python3 -c %q' "$(<"$here/microphone.py")"
request() {
    python3 - "$here" <<'PY'
import json, os, sys
from pathlib import Path
here = Path(sys.argv[1])
print(json.dumps({"app": os.environ["DUSK_REAL_INPUT_APP"], "launcher": (here / "own-app.c").read_text(),
                  "prompts": (here / "allow-prompts.js").read_text(),
                  "fixtures": os.environ["DUSK_REAL_INPUT_FIXTURES"], "cases": os.environ["DUSKSTUDIO_RUN_SCENARIOS"]}))
PY
    # The supervisor stops both children if the connection stalls or closes.
    while sleep 1; do echo; done
}
exec timeout -k 5 3600 ssh -o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=10 \
    "$DUSK_REAL_INPUT_HOST" "$command" < <(request)
