#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if [[ $# != 3 ]]; then
    echo "Usage: $0 BOOTED_SIMULATOR_UDID HOLLYCAST_APP EVIDENCE_DIR" >&2
    exit 2
fi
simulator="$1"
app="$2"
evidence="$3"
script_dir="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$evidence"
evidence="$(cd "$evidence" && pwd)"
helper_dir="$(mktemp -d "${RUNNER_TEMP:-/tmp}/hollycast-frame-inspector.XXXXXX")"
inspector="$helper_dir/inspect-simulator-frame"
xcrun swiftc -module-cache-path "$helper_dir/modules" \
    "$script_dir/inspect-simulator-frame.swift" -o "$inspector"

bundle_id="$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$app/Info.plist")"
executable="$(/usr/libexec/PlistBuddy -c 'Print CFBundleExecutable' "$app/Info.plist")"
guest="$evidence/guest"
mkdir "$guest"

capture_failures() {
    local result=$?
    if [[ $result != 0 ]]; then
        xcrun simctl io "$simulator" screenshot "$evidence/failure.png" || true
        xcrun simctl spawn "$simulator" log show --last 5m --info --style compact \
            --predicate "process == '$executable' OR process == 'SpringBoard'" \
            >"$evidence/failure-system.log" 2>&1 || true
    fi
    rm -r "$helper_dir"
    exit "$result"
}
trap capture_failures EXIT

# Start normally and clear the actual first-run checklist when it is shown.
"$script_dir/simulator-smoke.sh" "$simulator" "$app" "$evidence/startup"
library_visible=0
startup_frame="$evidence/startup/launch-6s.png"
if "$inspector" library "$startup_frame" >"$evidence/library-text.txt" 2>&1; then
    library_visible=1
else
    sleep 3
    startup_frame="$evidence/startup/launch-9s.png"
    xcrun simctl io "$simulator" screenshot "$startup_frame"
    if "$inspector" library "$startup_frame" >>"$evidence/library-text.txt" 2>&1; then
        library_visible=1
    fi
fi
startup_test=
if [[ "$library_visible" == 0 ]]; then
    if "$inspector" onboarding "$startup_frame" >"$evidence/onboarding-text.txt" 2>&1; then
        startup_test=testDismissFirstRunChecklist
    elif "$inspector" portrait "$startup_frame"; then
        startup_test=testRotateLibraryToLandscape
    fi
fi
if [[ -n "$startup_test" ]]; then
    startup_pid="$(cat "$evidence/startup/launch-pid.txt")"
    startup_process="$(/bin/ps -p "$startup_pid" -o lstart=)"
    if xcodebuild test -project "$script_dir/NativeChecks.xcodeproj" \
            -scheme NativeChecks -destination "platform=iOS Simulator,id=$simulator" \
            -parallel-testing-enabled NO -derivedDataPath "$helper_dir/startup-interaction" \
            -only-testing:"NativeChecks/NativeChecks/$startup_test" \
            -resultBundlePath "$evidence/startup-interaction.xcresult" \
            2>&1 | tee "$evidence/startup-interaction.log"; then
        if [[ -n "$startup_process" &&
                "$(/bin/ps -p "$startup_pid" -o lstart=)" == "$startup_process" ]]; then
            xcrun simctl io "$simulator" screenshot "$evidence/startup/library-after-interaction.png"
            if "$inspector" library "$evidence/startup/library-after-interaction.png" \
                    >>"$evidence/library-text.txt" 2>&1; then
                library_visible=1
            fi
        else
            echo "Startup interaction did not preserve the original cold-launch process." >&2
        fi
    fi
fi

# Launch the same installed binary through the Simulator-only fixture hook.
# simulator-smoke staged the fixture before the normal launch.
cp "$evidence/startup/simulator-udid.txt" "$guest/"
date '+%Y-%m-%d %H:%M:%S%z' >"$guest/launch-start.txt"
launch="$(SIMCTL_CHILD_HOLLYCAST_IOS_SMOKE=1 xcrun simctl launch --terminate-running-process "$simulator" "$bundle_id")"
printf '%s\n' "$launch" | tee "$guest/launch.txt"
pid="${launch##*: }"
if [[ ! "$pid" =~ ^[1-9][0-9]*$ ]]; then
    echo "simctl did not return a process ID for the guest launch." >&2
    exit 1
fi
printf '%s\n' "$pid" >"$guest/launch-pid.txt"
guest_process="$(/bin/ps -p "$pid" -o lstart=)"
if [[ -z "$guest_process" ]]; then
    echo "Could not identify the original cold-launched guest process." >&2
    exit 1
fi

# The real virtual controller can present a modal on its first display.
# Clear it through native input, keeping the simctl-launched process alive.
xcodebuild test -project "$script_dir/NativeChecks.xcodeproj" \
    -scheme NativeChecks -destination "platform=iOS Simulator,id=$simulator" \
    -parallel-testing-enabled NO -derivedDataPath "$helper_dir/startup-interaction" \
    -only-testing:NativeChecks/NativeChecks/testDismissPauseTipInRunningFixture \
    -resultBundlePath "$evidence/guest-interaction.xcresult" \
    2>&1 | tee "$evidence/guest-interaction.log"
if [[ "$(/bin/ps -p "$pid" -o lstart=)" != "$guest_process" ]]; then
    echo "Pause-tip interaction did not preserve the original guest process." >&2
    exit 1
fi

for (( attempt=0; attempt<35; attempt++ )); do
    sleep 0.3
    xcrun simctl io "$simulator" screenshot "$guest/guest-latest.png"
    if phase="$("$inspector" color-test "$guest/guest-latest.png")"; then
        cp "$guest/guest-latest.png" "$guest/$phase.png"
    fi
    if [[ -s "$guest/blue-dark.png" && -s "$guest/blue-light.png" ]]; then
        break
    fi
done
"$script_dir/verify-guest.sh" "$guest"
if [[ ! -s "$guest/blue-dark.png" || ! -s "$guest/blue-light.png" ]]; then
    echo "The fixture did not show both expected framebuffer phases." >&2
    exit 1
fi
echo "The original guest rendered both distinct blue framebuffer phases."
if [[ "$library_visible" != 1 ]]; then
    echo "Could not verify the visible library during the default cold launch." >&2
    exit 1
fi
