#!/bin/bash
set -euo pipefail
[[ $# == 4 ]] || { echo "Usage: $0 DISPOSABLE_CHECKOUT NEW_BUILD_ROOT NEW_OVERLAY_RECEIPT CHECKED_OUT_REVISION" >&2; exit 2; }
pack=$(cd "$(dirname "$0")" && pwd)
checkout=$(cd "$1" && pwd); build="$2"; manifest="$3"; revision="$4"
mkdir "$build"
build=$(cd "$build" && pwd)
python3 "$pack/stage.py" "$checkout" "$manifest" --apply-disposable-checkout --revision "$revision" --vision-source "$build/inspect-flight.swift"
xcrun swiftc "$build/inspect-flight.swift" -o "$build/inspect-flight" > "$build/vision-build.log" 2>&1
(
    cd "$checkout"
    cmake --preset ios-simulator -DCMAKE_OSX_ARCHITECTURES=arm64 > "$build/ios-configure.log" 2>&1
    cmake --build --preset ios-simulator --parallel "${BUILD_JOBS:-4}" > "$build/ios-build.log" 2>&1
)
ios="$checkout/build-ios-simulator/Release-iphonesimulator/Hollycast.app"
"$checkout/tools/testing/ios/check-link-map.sh" "$checkout/build-ios-simulator/build/Hollycast.build/Release-iphonesimulator/Hollycast-LinkMap-normal-arm64.txt" > "$build/ios-link-map-check.txt"
/usr/bin/nm -u "$ios/Hollycast" > "$build/ios-imports.txt"
if grep -E '(pthread_jit_write_protect_np|sys_icache_invalidate|ptrace|csops)' "$build/ios-imports.txt"; then exit 1; fi
cmake -S "$checkout" -B "$build/mac" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DHOLLYCAST_JITLESS=OFF -DBUILD_TESTING=OFF \
    -DENABLE_CTEST=OFF -DTEST_AUTOMATION=OFF -DUSE_METAL=ON -DUSE_OPENGL=OFF -DUSE_VULKAN=OFF \
    -DUSE_HOST_SDL=OFF -DUSE_HOST_GLSLANG=OFF -DUSE_HOST_LIBCHDR=OFF -DENABLE_OPT=OFF \
    -DUSE_HIKARU=OFF -DUSE_LUA=OFF -DUSE_DISCORD=OFF -DUSE_BREAKPAD=OFF \
    -DUSE_DREAMLINK_DEVICES=OFF -DHOLLYCAST_REQUIRE_SCREENSCRAPER=OFF > "$build/mac-configure.log" 2>&1
cmake --build "$build/mac" --target Hollycast --parallel "${BUILD_JOBS:-4}" > "$build/mac-build.log" 2>&1
xcodebuild build-for-testing -project "$checkout/tools/testing/ios/NativeChecks.xcodeproj" \
    -scheme NativeChecks -destination 'generic/platform=iOS Simulator' -parallel-testing-enabled NO \
    -derivedDataPath "$build/native-checks" > "$build/test-build.log" 2>&1
/usr/bin/ditto "$ios" "$build/ios.app"
ios_binary="$build/ios.app/Hollycast"
mac_binary="$build/mac/Hollycast.app/Contents/MacOS/Hollycast"
for target in ios mac; do
    case "$target" in
        ios) binary=$ios_binary; expected=IOSSIMULATOR ;;
        mac) binary=$mac_binary; expected=MACOS ;;
    esac
    [[ $(xcrun lipo -archs "$binary") == arm64 ]]
    xcrun vtool -show-build "$binary" > "$build/$target-platform.txt"
    awk -v expected="$expected" '$1 == "platform" { found=1; invalid=($2!=expected) } END {exit !found||invalid}' "$build/$target-platform.txt"
done
shasum -a 256 "$ios_binary" "$mac_binary" > "$build/products.sha256"
