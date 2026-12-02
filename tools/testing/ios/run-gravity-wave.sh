#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if [[ $# != 3 && ( $# != 4 || $4 != --sustained ) ]]; then
    echo "Usage: $0 BOOTED_SIMULATOR_UDID HOLLYCAST_APP EVIDENCE_DIR [--sustained]" >&2
    exit 2
fi

simulator="$1"
app="$2"
evidence="$3"
mode="${4:-}"
script_dir="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$evidence"
evidence="$(cd "$evidence" && pwd)"
staging="$(mktemp -d "${RUNNER_TEMP:-/tmp}/hollycast-gravity-wave.XXXXXX")"
bundle_id="$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$app/Info.plist")"
executable="$(/usr/libexec/PlistBuddy -c 'Print CFBundleExecutable' "$app/Info.plist")"
asset="$staging/Gravity Wave.cdi"
title=
color_dir=
added_title=0
moved_color=0
pid=
monitor=
started="$(date '+%Y-%m-%d %H:%M:%S%z')"

cleanup() {
    local status=$?
    if [[ -n "$monitor" ]]; then
        kill "$monitor" 2>/dev/null || true
        wait "$monitor" 2>/dev/null || true
    fi
    if [[ $status != 0 ]]; then
        xcrun simctl io "$simulator" screenshot "$evidence/failure.png" || true
    fi
    xcrun simctl spawn "$simulator" log show --start "$started" --info --style compact \
        --predicate "process == '$executable' OR process == 'SpringBoard'" \
        >"$evidence/system.log" 2>&1 || true
    if [[ -n "$pid" ]]; then
        xcrun simctl spawn "$simulator" log show --start "$started" --process "$pid" \
            --info --style compact >"$evidence/app-process.log" 2>&1 || true
    fi
    if [[ "$mode" == --sustained && -n "$pid" ]]; then
        # Preserve only one process's timing; the parser also checks the PID and shared window.
        xcrun simctl spawn "$simulator" log show --start "$started" --process "$pid" --style compact \
            --predicate 'eventMessage CONTAINS "JITless timing event="' \
            >"$evidence/stock-timing.log" 2>"$evidence/stock-timing.stderr" || true
    fi
    xcrun simctl terminate "$simulator" "$bundle_id" >/dev/null 2>&1 || true
    if [[ $added_title == 1 ]]; then
        rm -f "$title" || status=1
    fi
    if [[ $moved_color == 1 ]] && ! mv "$staging/Hollycast Color Test" "$color_dir"; then
        echo "The Color Test fixture remains in $staging." >&2
        exit 1
    fi
    rm -rf "$staging"
    exit "$status"
}
trap cleanup EXIT
shasum -a 256 "$app/$executable" >"$evidence/app.sha256"

# The release asset comes from Rich Stokes's MIT-licensed Dreamcast homebrew.
# The upstream release name is mutable, so require the original asset bytes.
url='https://github.com/richstokes/dreamcast-homebrew/releases/download/continuous/gravity-wave.cdi'
expected=e07ad57e6e1740c1b86c3cc0d93c779412e4e564b37e13a0d25c1e64f0a82d01
{
    printf 'source_commit=%s\n' '54657e143d8f6c18779d649387caa5743c3f6a6d'
    printf 'release=%s\nexpected_sha256=%s\n' "$url" "$expected"
} >"$evidence/fixture-source.txt"
if [[ -n ${HOLLYCAST_GRAVITY_WAVE_CDI:-} ]]; then
    cp "$HOLLYCAST_GRAVITY_WAVE_CDI" "$asset"
else
    curl --fail --location --silent --show-error --retry 2 --connect-timeout 15 \
        --max-time 90 "$url" --output "$asset"
fi
shasum -a 256 "$asset" | tee "$evidence/fixture.sha256"
if ! grep -q "^$expected " "$evidence/fixture.sha256"; then
    echo "Gravity Wave CDI does not match the verified release." >&2
    exit 1
fi

xcrun simctl terminate "$simulator" "$bundle_id" >/dev/null 2>&1 || true
container="$(xcrun simctl get_app_container "$simulator" "$bundle_id" data)"
title="$container/Documents/Gravity Wave.cdi"
color_dir="$container/Documents/Hollycast Color Test"
if [[ -e "$title" ]]; then
    cmp "$asset" "$title"
else
    added_title=1
    cp "$asset" "$title"
fi
if [[ -d "$color_dir" ]]; then
    mv "$color_dir" "$staging/"
    moved_color=1
fi
shasum -a 256 "$title" >"$evidence/staged-fixture.sha256"

test_options=(
    -project "$script_dir/NativeChecks.xcodeproj" -scheme NativeChecks
    -destination "platform=iOS Simulator,id=$simulator" -parallel-testing-enabled NO
    -derivedDataPath "$staging/xctest"
)
result_options=(-resultBundlePath "$evidence/gravity-wave.xcresult")

if [[ "$mode" != --sustained ]]; then
    xcodebuild test "${test_options[@]}" "${result_options[@]}" \
        -only-testing:NativeChecks/NativeChecks/testGravityWaveFlight \
        2>&1 | tee "$evidence/xctest.log"
    exit 0
fi

same_process() {
    /bin/ps -p "$pid" -o lstart= | cmp -s "$evidence/process-start.txt" -
}

record_process() {
    local rss cpu stats
    if ! same_process; then
        echo "The original Hollycast process exited during sustained play." >"$evidence/process-failure.txt"
        return 1
    fi
    if ! stats="$(/bin/ps -p "$pid" -o rss= -o %cpu=)" ||
            ! read -r rss cpu <<< "$stats" || [[ ! "$rss" =~ ^[1-9][0-9]*$ || -z "$cpu" ]]; then
        echo "Could not sample CPU and RSS for the original Hollycast process." >"$evidence/process-failure.txt"
        return 1
    fi
    printf '%s,%s,%s,%s\n' "$(date -u '+%FT%TZ')" "$pid" "$rss" "$cpu" >>"$evidence/process.csv"
}

installed_app="$(xcrun simctl get_app_container "$simulator" "$bundle_id" app)"
cmp "$app/$executable" "$installed_app/$executable"
xcodebuild build-for-testing "${test_options[@]}" 2>&1 | tee "$evidence/build-for-testing.log"
started="$(date '+%Y-%m-%d %H:%M:%S%z')"
launch="$(SIMCTL_CHILD_HOLLYCAST_IOS_AUDIO_EVIDENCE=1 SIMCTL_CHILD_HOLLYCAST_IOS_TIMING_EVIDENCE=1 \
    xcrun simctl launch "$simulator" "$bundle_id")"
printf '%s\n' "$launch" | tee "$evidence/launch.txt"
if [[ ! "${launch##*: }" =~ ^[1-9][0-9]*$ ]]; then
    echo "simctl did not return a process ID for the sustained run." >&2
    exit 1
fi
pid="${launch##*: }"
printf '%s\n' "$pid" >"$evidence/launch-pid.txt"
/bin/ps -p "$pid" -o lstart= >"$evidence/process-start.txt"
test -s "$evidence/process-start.txt"
printf '%s\n' 'utc,pid,rss_kib,cpu_percent' >"$evidence/process.csv"
record_process
(
    while sleep 30; do
        record_process || exit 1
    done
) &
monitor=$!

xcodebuild test-without-building "${test_options[@]}" "${result_options[@]}" \
    -test-timeouts-enabled YES -default-test-execution-time-allowance 1740 \
    -maximum-test-execution-time-allowance 1740 \
    -only-testing:NativeChecks/NativeChecks/testGravityWaveSustainedFlight \
    2>&1 | tee "$evidence/xctest.log"
record_process
if ! kill -0 "$monitor" 2>/dev/null; then
    if [[ ! -e "$evidence/process-failure.txt" ]]; then
        echo "The sustained process monitor stopped unexpectedly." >"$evidence/process-failure.txt"
    fi
fi
test ! -e "$evidence/process-failure.txt"
echo "The original Hollycast process survived the 25-minute Gravity Wave play check."
