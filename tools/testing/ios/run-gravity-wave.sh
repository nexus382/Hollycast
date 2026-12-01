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
staging="$(mktemp -d "${RUNNER_TEMP:-/tmp}/hollycast-gravity-wave.XXXXXX")"
bundle_id="$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$app/Info.plist")"
executable="$(/usr/libexec/PlistBuddy -c 'Print CFBundleExecutable' "$app/Info.plist")"
asset="$staging/Gravity Wave.cdi"
title=
color_dir=
added_title=0
moved_color=0
started="$(date '+%Y-%m-%d %H:%M:%S%z')"

cleanup() {
    local status=$?
    if [[ $status != 0 ]]; then
        xcrun simctl io "$simulator" screenshot "$evidence/failure.png" || true
    fi
    xcrun simctl spawn "$simulator" log show --start "$started" --info --style compact \
        --predicate "process == '$executable' OR process == 'SpringBoard'" \
        >"$evidence/system.log" 2>&1 || true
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

xcodebuild test -project "$script_dir/NativeChecks.xcodeproj" \
    -scheme NativeChecks -destination "platform=iOS Simulator,id=$simulator" \
    -parallel-testing-enabled NO -derivedDataPath "$staging/xctest" \
    -only-testing:NativeChecks/NativeChecks/testGravityWaveFlight \
    -resultBundlePath "$evidence/gravity-wave.xcresult" \
    2>&1 | tee "$evidence/xctest.log"
