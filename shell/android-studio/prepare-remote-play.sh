#!/usr/bin/env bash
# Portions Copyright 2026 The Hollycast Authors
set -euo pipefail

output=$(mkdir -p "$1" && cd "$1" && pwd)
ndk=${2:?Android NDK directory required}
toolchain="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin"
cloudflared=2026.2.0
openssl=3.5.9

cd "$output"
curl --fail --silent --show-error --location --retry 3 \
    "https://codeload.github.com/cloudflare/cloudflared/tar.gz/refs/tags/$cloudflared" -o cloudflared.tar.gz
curl --fail --silent --show-error --location --retry 3 \
    "https://github.com/openssl/openssl/releases/download/openssl-$openssl/openssl-$openssl.tar.gz" -o openssl.tar.gz
sha256sum --check <<'CHECKSUMS'
31f57e9528413e3ca33c3b99343e4304ab3b5eec4becc3fc436e4d58062899d9  cloudflared.tar.gz
603f5602e2eef00d77fbd429d34dcd5822bb301757a1bc9cdb24c670f1eb859a  openssl.tar.gz
CHECKSUMS
tar -xf cloudflared.tar.gz
tar -xf openssl.tar.gz

mkdir -p notices/licenses
cp "cloudflared-$cloudflared/LICENSE" notices/licenses/cloudflared.txt
cp "openssl-$openssl/LICENSE.txt" notices/licenses/openssl.txt

while read -r abi ssl_arch go_arch clang_target; do
    mkdir -p "jni/$abi" "build-$abi"
    (
        cd "build-$abi"
        export ANDROID_NDK_ROOT="$ndk"
        export PATH="$toolchain:$PATH"
        perl "../openssl-$openssl/Configure" "android-$ssl_arch" \
            -D__ANDROID_API__=21 no-shared no-tests --prefix="$output/openssl/$abi" --libdir=lib
        make -j "$(nproc)"
        make install_dev
    )
    (
        cd "cloudflared-$cloudflared"
        export GOOS=android GOARCH="$go_arch" CGO_ENABLED=1
        export CC="$toolchain/${clang_target}21-clang"
        export GOARM=7
        go build -mod=vendor -trimpath -tags netcgo -buildmode=pie \
            -ldflags '-s -w -extldflags=-Wl,-z,max-page-size=16384' \
            -o "$output/jni/$abi/libhollycast_cloudflared.so" ./cmd/cloudflared
    )
done <<'ABIS'
arm64-v8a arm64 arm64 aarch64-linux-android
armeabi-v7a arm arm armv7a-linux-androideabi
x86 x86 386 i686-linux-android
x86_64 x86_64 amd64 x86_64-linux-android
ABIS
