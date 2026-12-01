#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if [[ $# != 1 ]]; then
    echo "Usage: $0 EVIDENCE_DIR_FROM_SIMULATOR_SMOKE" >&2
    exit 2
fi

evidence="$(cd "$1" && pwd)"
simulator="$(cat "$evidence/simulator-udid.txt")"
pid="$(cat "$evidence/launch-pid.txt")"
started="$(cat "$evidence/launch-start.txt")"
marker='Guest backends: SH4=interpreter ARM7=interpreter DSP=interpreter'

if [[ ! "$pid" =~ ^[1-9][0-9]*$ ]]; then
    echo "Missing or invalid simulator launch PID." >&2
    exit 1
fi

xcrun simctl spawn "$simulator" log show --start "$started" --process "$pid" --info \
    --style compact >"$evidence/guest-system.log" 2>&1
if ! grep -F "$marker" "$evidence/guest-system.log" >"$evidence/guest-backends.txt"; then
    echo "The launch process did not log the expected three interpreter selections." >&2
    exit 1
fi
if ! kill -0 "$pid" 2>/dev/null; then
    echo "Could not confirm the launch process is still alive." >&2
    exit 1
fi
xcrun simctl io "$simulator" screenshot "$evidence/guest-checkpoint.png"
echo "The launch process reported three interpreter backends. Check guest-checkpoint.png for the selected workload."
