#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-"$ROOT/build/ios"}"
OUTPUT="${OUTPUT:-"$ROOT/ios/Artifacts/QJSI.xcframework"}"
DEPLOYMENT_TARGET="${IOS_DEPLOYMENT_TARGET:-13.0}"

build_slice() {
  local name="$1"
  local sdk="$2"
  local architectures="$3"
  local directory="$BUILD_DIR/$name"

  cmake -S "$ROOT" -B "$directory" -G Xcode \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$sdk" \
    -DCMAKE_OSX_ARCHITECTURES="$architectures" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" \
    -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_RELEASE="$directory/lib" \
    -DQJSI_BUILD_TESTS=OFF \
    -DQJSI_BUILD_CLI=OFF \
    -DQJS_ENABLE_INSTALL=OFF
  cmake --build "$directory" --config Release --target qjsi qjs
  xcrun libtool -static \
    -o "$directory/lib/libQJSI.a" \
    "$directory/lib/libqjsi.a" \
    "$directory/lib/libqjs.a"
}

rm -rf "$BUILD_DIR" "$OUTPUT"
mkdir -p "$BUILD_DIR/headers" "$(dirname "$OUTPUT")"
cp "$ROOT/core/include/qjsi/qjsi.h" "$BUILD_DIR/headers/qjsi.h"
cp "$ROOT/ios/CQJSI.modulemap" "$BUILD_DIR/headers/module.modulemap"

build_slice "device" "iphoneos" "arm64"
build_slice "simulator" "iphonesimulator" "arm64;x86_64"

xcodebuild -create-xcframework \
  -library "$BUILD_DIR/device/lib/libQJSI.a" \
  -headers "$BUILD_DIR/headers" \
  -library "$BUILD_DIR/simulator/lib/libQJSI.a" \
  -headers "$BUILD_DIR/headers" \
  -output "$OUTPUT"

echo "Created $OUTPUT"
