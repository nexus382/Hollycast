#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if [[ $# != 3 ]]; then
    echo "Usage: $0 BOOTED_SIMULATOR_UDID INSTALLED_HOLLYCAST_APP NEW_EVIDENCE_DIR" >&2
    exit 2
fi
simulator="$1"
app="$2"
evidence="$3"
script_dir="$(cd "$(dirname "$0")" && pwd)"
mkdir "$evidence"
evidence="$(cd "$evidence" && pwd)"
helper="$(mktemp -d "${RUNNER_TEMP:-/tmp}/hollycast-sustained.XXXXXX")"
inspector="$helper/inspect-simulator-frame"
bundle_id="$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$app/Info.plist")"
executable="$(/usr/libexec/PlistBuddy -c 'Print CFBundleExecutable' "$app/Info.plist")"
pid=
started=

finish() {
    local result=$?
    if [[ -n "$pid" ]]; then
        xcrun simctl spawn "$simulator" log show --start "$started" --process "$pid" \
            --info --style compact >"$evidence/final-system.log" 2>&1 || true
    fi
    if [[ "$result" != 0 ]]; then
        xcrun simctl io "$simulator" screenshot "$evidence/failure.png" || true
    fi
    rm -r "$helper"
    exit "$result"
}
trap finish EXIT

installed_app="$(xcrun simctl get_app_container "$simulator" "$bundle_id" app)"
cmp "$app/$executable" "$installed_app/$executable"
shasum -a 256 "$installed_app/$executable" >"$evidence/binary.sha256"
xcrun swiftc -module-cache-path "$helper/modules" \
    "$script_dir/inspect-simulator-frame.swift" -o "$inspector"
started="$(date '+%Y-%m-%d %H:%M:%S%z')"
printf '%s\n' "$started" >"$evidence/launch-start.txt"
printf '%s\n' "$simulator" >"$evidence/simulator-udid.txt"
launch="$(SIMCTL_CHILD_HOLLYCAST_IOS_SMOKE=1 xcrun simctl launch --terminate-running-process "$simulator" "$bundle_id")"
printf '%s\n' "$launch" | tee "$evidence/launch.txt"
if [[ "${launch##*: }" =~ ^[1-9][0-9]*$ ]]; then
    pid="${launch##*: }"
else
    echo "simctl did not return a process ID for the sustained run." >&2
    exit 1
fi
printf '%s\n' "$pid" >"$evidence/launch-pid.txt"
/bin/ps -p "$pid" -o lstart= >"$evidence/process-start.txt"
if [[ ! -s "$evidence/process-start.txt" ]]; then
    echo "Could not identify the startup time of the launched app." >&2
    exit 1
fi

capture_phases() {
    local prefix="$1" seconds="$2" phase
    local end=$((SECONDS + seconds))
    while (( SECONDS < end )); do
        xcrun simctl io "$simulator" screenshot "$evidence/latest.png"
        if phase="$("$inspector" color-test "$evidence/latest.png")" &&
                [[ ! -e "$evidence/$prefix-$phase.png" ]]; then
            cp "$evidence/latest.png" "$evidence/$prefix-$phase.png"
            printf '%s,%s,%s\n' "$(date -u '+%FT%TZ')" "$prefix" "$phase" >>"$evidence/phases.csv"
        fi
        if [[ -s "$evidence/$prefix-blue-dark.png" && -s "$evidence/$prefix-blue-light.png" ]]; then
            return 0
        fi
        sleep 0.31
    done
    echo "Could not observe both genuine guest framebuffer phases at $prefix." >&2
    return 1
}

printf '%s\n' 'utc,checkpoint,phase' >"$evidence/phases.csv"
capture_phases boot 35
"$script_dir/verify-guest.sh" "$evidence"
printf '%s\n' 'utc,elapsed_seconds,pid,rss_kib,cpu_percent' >"$evidence/samples.csv"
run_start="$SECONDS"
for (( sample=0; sample<=1500; sample+=60 )); do
    remaining=$((run_start + sample - SECONDS))
    if (( remaining > 0 )); then
        sleep "$remaining"
    fi
    if ! /bin/ps -p "$pid" -o lstart= | cmp -s "$evidence/process-start.txt" -; then
        echo "The original app process did not survive to the ${sample}s checkpoint." >&2
        exit 1
    fi
    process_stats="$(/bin/ps -p "$pid" -o rss= -o %cpu=)"
    read -r rss cpu <<< "$process_stats"
    if [[ ! "$rss" =~ ^[1-9][0-9]*$ || -z "$cpu" ]]; then
        echo "The original guest process has no RSS sample at ${sample}s." >&2
        exit 1
    fi
    printf '%s,%d,%d,%d,%s\n' "$(date -u '+%FT%TZ')" "$((SECONDS - run_start))" \
        "$pid" "$rss" "$cpu" | tee -a "$evidence/samples.csv"
    capture_phases "sample-$sample" 12
done
/bin/ps -p "$pid" -o lstart= | cmp "$evidence/process-start.txt" -
echo "The same app process produced changing guest frames from startup through the 25-minute checkpoint."
