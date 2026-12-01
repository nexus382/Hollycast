#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if [[ $# != 3 && $# != 4 ]]; then
    echo "Usage: $0 BOOTED_SIMULATOR_UDID HOLLYCAST_APP NEW_EVIDENCE_DIR [GRAVITY_WAVE_CDI]" >&2
    exit 2
fi

simulator="$1"
app="$2"
evidence="$3"
gravity_wave="${4:-}"
script_dir="$(cd "$(dirname "$0")" && pwd)"
plist="$app/Info.plist"

if [[ ! -f "$plist" ]]; then
    echo "Missing application Info.plist at $plist" >&2
    exit 2
fi

mkdir "$evidence"
evidence="$(cd "$evidence" && pwd)"
exec 3>&1 >"$evidence/run.log" 2>&1
started=

finish() {
    local status=$?
    if [[ -n "$started" ]]; then
        xcrun simctl spawn "$simulator" log show --start "$started" --style compact \
            --predicate "process == '$executable'" >"$evidence/launch-system.log" 2>&1 || true
    fi
    cat "$evidence/run.log" >&3
    exit "$status"
}
trap finish EXIT

bundle_id="$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$plist")"
executable="$(/usr/libexec/PlistBuddy -c 'Print CFBundleExecutable' "$plist")"
xcodebuild -version
xcrun simctl list devices booted | tee "$evidence/booted-devices.txt"
if ! grep -Fq "($simulator) (Booted)" "$evidence/booted-devices.txt"; then
    echo "The selected simulator must be booted before running this script." >&2
    exit 1
fi

echo "Application $bundle_id from $app"
cp "$plist" "$evidence/Info.plist"
shasum -a 256 "$app/$executable" | tee "$evidence/binary.sha256"
xcrun vtool -show-build "$app/$executable" | tee "$evidence/binary-platform.txt"
if ! awk '$1 == "platform" { if ($2 != "IOSSIMULATOR") invalid = 1; platform = 1 }
    END { exit !platform || invalid }' "$evidence/binary-platform.txt"; then
    echo "Expected a Mach-O binary with iOS Simulator platform metadata in every slice." >&2
    exit 1
fi
if [[ -n "$gravity_wave" ]]; then
    expected=e07ad57e6e1740c1b86c3cc0d93c779412e4e564b37e13a0d25c1e64f0a82d01
    shasum -a 256 "$gravity_wave" | tee "$evidence/gravity-wave.sha256"
    if ! grep -q "^$expected " "$evidence/gravity-wave.sha256"; then
        echo "Gravity Wave CDI does not match the pinned release." >&2
        exit 1
    fi
fi

xcrun simctl install "$simulator" "$app"
container="$(xcrun simctl get_app_container "$simulator" "$bundle_id" data)"
fixture_name="Hollycast Color Test"
node "$script_dir/make-color-test.mjs" "$evidence/$fixture_name"
mkdir -p "$container/Documents/$fixture_name"
stage_file() {
    local file="$1" target="$2"
    if [[ -e "$target" ]]; then
        if ! cmp -s "$file" "$target"; then
            echo "Existing fixture file differs at $target" >&2
            exit 1
        fi
    else
        cp "$file" "$target"
    fi
}
for file in "$evidence/$fixture_name/"*; do
    stage_file "$file" "$container/Documents/$fixture_name/${file##*/}"
done
if [[ -n "$gravity_wave" ]]; then
    stage_file "$gravity_wave" "$container/Documents/Gravity Wave.cdi"
fi

started="$(date '+%Y-%m-%d %H:%M:%S%z')"
printf '%s\n' "$started" >"$evidence/launch-start.txt"
printf '%s\n' "$simulator" >"$evidence/simulator-udid.txt"

launch="$(xcrun simctl launch --terminate-running-process "$simulator" "$bundle_id")"
printf '%s\n' "$launch" | tee "$evidence/launch.txt"
pid="${launch##*: }"
if [[ ! "$pid" =~ ^[0-9]+$ ]]; then
    echo "simctl did not return a process ID." >&2
    exit 1
fi
printf '%s\n' "$pid" >"$evidence/launch-pid.txt"

sleep 2
xcrun simctl io "$simulator" screenshot "$evidence/launch-2s.png"
sleep 4
xcrun simctl io "$simulator" screenshot "$evidence/launch-6s.png"
if ! kill -0 "$pid" 2>"$evidence/process-6s.txt"; then
    echo "Could not confirm the app process was alive after the startup capture." >&2
    exit 1
fi
printf 'Process %s was present after the startup capture.\n' "$pid" >"$evidence/process-6s.txt"

echo "Startup evidence saved to $evidence."
echo "Inspect the screenshots for the library or onboarding and open Hollycast Color Test for the guest checkpoints."
