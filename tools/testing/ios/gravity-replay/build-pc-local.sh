#!/bin/bash
set -euo pipefail
[[ $# == 4 ]]
checkout="$1"; build="$2"; overlay="$3"; revision="$4"
pack="$checkout/tools/testing/ios/gravity-replay"
bash "$pack/build.sh" "$checkout" "$build" "$overlay" "$revision"
cd "$checkout"
shasum -a 256 -c "$build/products.sha256"
mapped=core/hw/sh4/interpr/sh4_mapped.h
unity=core/hw/sh4/interpr/sh4_mapped_unity.cpp
printf '%s  %s\n' 6e30d7ed50b1780fa8d5f8bdb0ce888d7275b5aaf16b64881a46c3790c7189b5 "$mapped" | shasum -a 256 -c -
ios="$checkout/build-ios-simulator/Release-iphonesimulator/Hollycast.app"
map="$checkout/build-ios-simulator/build/Hollycast.build/Release-iphonesimulator/Hollycast-LinkMap-normal-arm64.txt"
cp "$map" "$build/ios-canonical-link-map.txt"
python3 "$pack/pc-provenance.py" --freeze "$build"
git apply --check "$pack/pc-local.patch"
git apply "$pack/pc-local.patch"
printf '%s  %s\n' 5c51796ce1e5e3b94e3e8da182cb0de5a0ae524fadb485770aca487a70b16c9b "$mapped" | shasum -a 256 -c -
cmake --build --preset ios-simulator --parallel "${BUILD_JOBS:-4}" > "$build/ios-candidate-build.log" 2>&1
grep -q 'CompileC.*sh4_mapped_unity\.o' "$build/ios-candidate-build.log"
for input in "$build/ios-canonical-link-map.txt" "$map"; do
  grep -Eq '/sh4_mapped_unity\.o$' "$input"
  "$checkout/tools/testing/ios/check-link-map.sh" "$input"
done > "$build/ios-comparison-link-map-check.txt"
/usr/bin/ditto "$ios" "$build/ios-candidate.app"
candidate="$build/ios-candidate.app/Hollycast"
[[ $(xcrun lipo -archs "$candidate") == arm64 ]]
xcrun vtool -show-build "$candidate" > "$build/ios-candidate-platform.txt"
awk '$1=="platform" { found=1; invalid=($2!="IOSSIMULATOR") } END {exit !found||invalid}' "$build/ios-candidate-platform.txt"
/usr/bin/nm -u "$candidate" > "$build/ios-candidate-imports.txt"
if grep -E '(pthread_jit_write_protect_np|sys_icache_invalidate|ptrace|csops)' "$build/ios-candidate-imports.txt"; then exit 1; fi
shasum -a 256 -c "$build/products.sha256"
! cmp -s "$candidate" "$build/ios.app/Hollycast"
shasum -a 256 "$candidate" >> "$build/products.sha256"
# Compile the seed-only input/state observer after all three timed products
# have frozen. Isolate the resulting macOS bundle from the JIT replay app.
python3 "$pack/stage-native-seed.py" "$checkout" "$overlay" "$build"
/usr/bin/ditto "$build/mac/Hollycast.app" "$build/mac-replay-preserved.app"
cmake --build "$build/mac" --target Hollycast --parallel "${BUILD_JOBS:-4}" > "$build/native-seed-build.log" 2>&1
mv "$build/mac/Hollycast.app" "$build/native-seed.app"
mv "$build/mac-replay-preserved.app" "$build/mac/Hollycast.app"
seed="$build/native-seed.app/Contents/MacOS/Hollycast"
[[ $(xcrun lipo -archs "$seed") == arm64 ]]
xcrun vtool -show-build "$seed" > "$build/native-seed-platform.txt"
awk '$1=="platform" { found=1; invalid=($2!="MACOS") } END {exit !found||invalid}' "$build/native-seed-platform.txt"
! cmp -s "$seed" "$build/mac/Hollycast.app/Contents/MacOS/Hollycast"
shasum -a 256 "$seed" > "$build/native-seed.sha256"
for rel in core/emulator.cpp core/nullDC.cpp core/ui/mainui.cpp core/rend/metal/metal_context.mm; do
  cp "$build/seed-originals/$rel" "$checkout/$rel"
done
rm "$checkout/core/fps-parity-native-seed.h"
shasum -a 256 -c "$build/products.sha256"
python3 "$pack/pc-provenance.py" "$checkout" "$overlay" "$build" "$mapped" "$unity"
