#!/bin/bash
set -euo pipefail

if [[ $# != 3 ]]; then
    echo "usage: $0 BUILD_DIR DROPBEAR_TAR_BZ2 DASH_TAR_GZ" >&2
    exit 2
fi

device=$(cd "$(dirname "$0")/.." && pwd)
dropbear_archive=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
dash_archive=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
verify_archive() {
    local archive=$1 expected=$2 actual
    actual=$(shasum -a 256 "$archive")
    if [[ ${actual%% *} != "$expected" ]]; then
        echo "SHA-256 mismatch for $archive" >&2
        exit 1
    fi
}
verify_archive "$dropbear_archive" 0d1f7ca711cfc336dc8a85e672cab9cfd8223a02fe2da0a4a7aeb58c9e113634
verify_archive "$dash_archive" 6a474ac46e8b0b32916c4c60df694c82058d3297d8b385b74508030ca4a8f28a

mkdir "$1"
build=$(cd "$1" && pwd)
tar -xjf "$dropbear_archive" -C "$build"
tar -xzf "$dash_archive" -C "$build"
export CC="xcrun --sdk iphoneos clang -target arm64e-apple-ios18.0"
jobs=$(sysctl -n hw.ncpu)

(
    cd "$build/dropbear-2025.89"
    patch -p1 < "$device/patches/dropbear-2025.89-marble-usb.patch"
    AR="xcrun ar" RANLIB="xcrun ranlib" ./configure \
        --host=aarch64-apple-darwin --build=arm64-apple-darwin \
        --disable-zlib --enable-bundled-libtom --disable-shadow --disable-lastlog \
        --disable-utmp --disable-utmpx --disable-wtmp --disable-wtmpx
    make -j "$jobs" PROGRAMS=dropbear
) > "$build/dropbear.log" 2>&1

(
    cd "$build/dash-0.5.12"
    # The current SDK declares strchrnul, which is absent from iOS 18 libc.
    ac_cv_func_strchrnul=no CC_FOR_BUILD="xcrun clang" ./configure \
        --host=aarch64-apple-darwin --build=arm64-apple-darwin
    make -j "$jobs"
) > "$build/dash.log" 2>&1

printf '%s\n' "$build/dropbear-2025.89/dropbear" "$build/dash-0.5.12/src/dash"
