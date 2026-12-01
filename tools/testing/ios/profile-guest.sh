#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
export LC_ALL=C

if [[ $# != 5 ]]; then
    echo "Usage: $0 BOOTED_SIMULATOR_UDID BASELINE_APP CANDIDATE_APP GAME_IMAGE NEW_EVIDENCE_DIR" >&2
    exit 2
fi

simulator="$1"
baseline="$2"
candidate="$3"
game="$4"
evidence="$5"
[[ -f "$game" ]] || { echo "Supply a game image or a GDI beside its tracks." >&2; exit 2; }
script_dir="$(cd "$(dirname "$0")" && pwd)"
[[ -t 0 ]] || { echo "Open Simulator and run this script from an interactive terminal." >&2; exit 2; }
[[ ! -e "$evidence" ]] || { echo "Use a new evidence directory." >&2; exit 2; }

plist_value() {
    /usr/libexec/PlistBuddy -c "Print $2" "$1/Info.plist"
}

app_binary() {
    printf '%s/%s\n' "$1" "$(plist_value "$1" CFBundleExecutable)"
}

for app in "$baseline" "$candidate"; do
    [[ -f "$app/Info.plist" && -f "$(app_binary "$app")" ]] || {
        echo "Expected a built .app at $app." >&2
        exit 2
    }
done

bundle="$(plist_value "$baseline" CFBundleIdentifier)"
[[ "$bundle" =~ ^[A-Za-z0-9.-]+$ ]] || { echo "Invalid application bundle identifier." >&2; exit 2; }
[[ "$bundle" == "$(plist_value "$candidate" CFBundleIdentifier)" ]] || {
    echo "Use builds of the same application." >&2
    exit 2
}

mkdir "$evidence"
evidence="$(cd "$evidence" && pwd)"

describe_build() {
    local app="$1" label="$2" binary
    binary="$(app_binary "$app")"
    shasum -a 256 "$binary" > "$evidence/$label.sha256"
    xcrun dwarfdump --uuid "$binary" > "$evidence/$label.uuid"
    xcrun vtool -show-build "$binary" > "$evidence/$label-platform.txt"
    if ! awk '$1 == "platform" { seen = 1; if ($2 != "IOSSIMULATOR") bad = 1 }
        END { exit !seen || bad }' "$evidence/$label-platform.txt"; then
        echo "$label must be an iOS Simulator build in every slice." >&2
        exit 2
    fi
}
describe_build "$baseline" baseline
describe_build "$candidate" candidate

devices="$(xcrun simctl list devices booted)" || { echo "Select full Xcode and boot the dedicated Simulator." >&2; exit 2; }
if ! grep -Fq "($simulator) (Booted)" <<< "$devices"; then
    echo "Boot a dedicated simulator before profiling." >&2
    exit 2
fi

require_uninstalled() {
    local listing inventory valid installed_bundle
    local listing_start='^[[:space:]]*(\{|<)'
    local shape='boolean(/plist[count(*) = 1]/dict[
        not(*[not(self::key or self::dict)]) and count(key) = count(dict)
        and not(key[not(following-sibling::*[1][self::dict])])])'
    if ! listing="$(xcrun simctl listapps "$simulator")" ||
       [[ ! "$listing" =~ $listing_start ]] ||
       ! inventory="$(/usr/bin/plutil -convert xml1 -o - -- - <<< "$listing")" ||
       ! valid="$(/usr/bin/xmllint --nonet --xpath "$shape" - <<< "$inventory")" ||
       [[ "$valid" != true ]] ||
       ! installed_bundle="$(/usr/bin/xmllint --nonet --xpath \
           "boolean(/plist/dict/key[. = '$bundle'])" - <<< "$inventory")"; then
        echo "Could not verify the app inventory of $simulator. Test installation was skipped." >&2
        return 2
    fi
    case "$installed_bundle" in
        false) return 0 ;;
        true) echo "Use a dedicated simulator without $bundle already installed." >&2 ;;
        *) echo "Could not determine whether $bundle is installed on $simulator." >&2 ;;
    esac
    return 2
}
require_uninstalled

{
    sw_vers
    uname -m
    sysctl hw.model hw.logicalcpu hw.memsize
    xcodebuild -version
    printf '%s\n' "$devices"
} > "$evidence/host.txt"

installed=0
cleanup() {
    if (( installed )); then
        xcrun simctl uninstall "$simulator" "$bundle" || {
            echo "Could not remove this run's test install from $simulator." >&2
            return 1
        }
        installed=0
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

statistics() {
    local pid="$1" expected_start="$2" actual_start
    actual_start="$(/bin/ps -p "$pid" -o lstart=)"
    if [[ "$actual_start" != "$expected_start" ]]; then
        echo "The original app process (PID $pid) is no longer running." >&2
        return 1
    fi
    /bin/ps -p "$pid" -o rss= -o %cpu=
}

profile() {
    local pair="$1" label="$2" app="$3" output installed_app executable container
    local launch pid process_start start_wall start_seconds point delay stats rss cpu audio
    local measure_start measure_end
    output="$evidence/pair-$pair-$label"
    mkdir "$output"
    require_uninstalled
    xcrun simctl install "$simulator" "$app"
    installed=1
    installed_app="$(xcrun simctl get_app_container "$simulator" "$bundle" app)"
    executable="$(app_binary "$installed_app")"
    cmp "$(app_binary "$app")" "$executable"
    container="$(xcrun simctl get_app_container "$simulator" "$bundle" data)"
    mkdir -p "$container/Documents"
    python3 "$script_dir/stage-profile-game.py" "$game" "$container/Documents/Profile Game" > "$output/game.sha256"
    if [[ -e "$evidence/game.sha256" ]]; then
        cmp "$evidence/game.sha256" "$output/game.sha256"
    else
        cp "$output/game.sha256" "$evidence/game.sha256"
    fi
    start_wall="$(date '+%Y-%m-%d %H:%M:%S%z')"
    printf '%s\n' "$start_wall" > "$output/launch-start.txt"
    launch="$(SIMCTL_CHILD_HOLLYCAST_IOS_TIMING_EVIDENCE=1 xcrun simctl launch "$simulator" "$bundle")"
    printf '%s\n' "$launch" > "$output/launch.txt"
    pid="${launch##*: }"
    [[ "$pid" =~ ^[1-9][0-9]*$ ]] || { echo "Missing simulator app PID." >&2; exit 1; }

    process_start="$(/bin/ps -p "$pid" -o lstart=)"
    printf '%s\n' "$process_start" > "$output/process-start.txt"

    printf '\nPair %s, %s. Apply the recorded settings, enter the agreed scene and press Return.\n' "$pair" "$label"
    read -r
    echo "Warming up for 30 seconds. Leave the scene running."
    sleep 30
    measure_start="$(date '+%Y-%m-%d %H:%M:%S%z')"
    start_seconds="$SECONDS"
    echo 'utc,elapsed_seconds,pid,rss_kib,cpu_percent' > "$output/process.csv"
    for (( point=0; point<=30; point+=5 )); do
        delay=$((start_seconds + point - SECONDS))
        if (( delay > 0 )); then sleep "$delay"; fi
        stats="$(statistics "$pid" "$process_start")"
        read -r rss cpu <<< "$stats"
        if [[ ! "$rss" =~ ^[1-9][0-9]*$ || ! "$cpu" =~ ^[0-9]+([.][0-9]+)?$ ]]; then
            echo "Could not read RSS and CPU for PID $pid." >&2
            exit 1
        fi
        printf '%s,%d,%d,%s,%s\n' "$(date -u '+%FT%TZ')" "$((SECONDS - start_seconds))" \
            "$pid" "$rss" "$cpu" >> "$output/process.csv"
        xcrun simctl io "$simulator" screenshot "$output/overlay-$point.png"
    done
    measure_end="$(date '+%Y-%m-%d %H:%M:%S%z')"
    xcrun simctl spawn "$simulator" log show --start "$measure_start" --end "$measure_end" \
        --process "$pid" --style compact --predicate 'eventMessage BEGINSWITH "JITless timing"' \
        > "$output/gameplay-timing.log"
    if [[ "$label" == baseline && "${HOLLYCAST_LEGACY_BASELINE:-0}" == 1 ]]; then
        if grep -q 'JITless timing event=' "$output/gameplay-timing.log"; then
            python3 "$script_dir/measure-execution.py" "$output/gameplay-timing.log" --minimum-seconds 28 \
                --legacy-scheduler-only > "$output/execution.json"
        else
            echo 'Baseline predates guest cycle telemetry.' > "$output/execution-unavailable.txt"
        fi
    else
        python3 "$script_dir/measure-execution.py" "$output/gameplay-timing.log" --minimum-seconds 28 > "$output/execution.json"
    fi

    echo "Collecting process stacks for 15 seconds."
    statistics "$pid" "$process_start" >/dev/null
    if ! /usr/bin/sample "$pid" 15 -fullPaths -file "$output/sample.txt" > "$output/sample.log" 2>&1; then
        cat "$output/sample.log" >&2
        exit 1
    fi
    statistics "$pid" "$process_start" >/dev/null
    xcrun simctl spawn "$simulator" log show --start "$start_wall" --process "$pid" \
        --info --style compact > "$output/app-system.log"
    printf 'Record audible gaps/crackle, whether audio played, or unknown for this run.\n'
    read -r audio
    printf '%s\n' "${audio:-unknown}" > "$output/audio-observation.txt"
    if [[ -f "$container/Documents/emu.cfg" ]]; then
        cp "$container/Documents/emu.cfg" "$output/emu.cfg"
    fi
    cleanup
}

for pair in 1 2 3; do
    if (( pair % 2 )); then
        profile "$pair" baseline "$baseline"
        profile "$pair" candidate "$candidate"
    else
        profile "$pair" candidate "$candidate"
        profile "$pair" baseline "$baseline"
    fi
done
printf 'Evidence saved to %s\n' "$evidence"
