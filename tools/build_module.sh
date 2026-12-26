#!/bin/sh
# Builds the Zygisk module zip: libnoise-core + zygisk.cpp (arm64) + ONNX Runtime +
# the active model. Paths inside the module match native/zygisk.cpp:
#   zygisk/arm64-v8a.so      (Zygisk loads this)
#   lib/libonnxruntime.so    (dlopen'ed from the module dir)
#   models/active.onnx       (mmap'ed from the module dir)
set -eu
cd "$(dirname "$0")/.."
ROOT=$(pwd)
NDK="${ANDROID_NDK_HOME:-/opt/homebrew/share/android-ndk}"
BUILD=build/android
ACTIVE_MODEL="${ACTIVE_MODEL:-models/fast_fp32.onnx}"

if [ ! -f "$BUILD/arm64-v8a.so" ]; then
    cmake -S . -B "$BUILD" \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static \
        -DCMAKE_BUILD_TYPE=Release
fi
cmake --build "$BUILD" --target noise-zygisk

sh tools/build_call.sh
STRIP="$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-strip"
STAGE=build/module-stage
rm -rf "$STAGE"
mkdir -p "$STAGE/zygisk" "$STAGE/lib" "$STAGE/models" artifacts
cp module/module.prop module/customize.sh module/post-fs-data.sh "$STAGE/"
cp module/service.sh module/skip_mount module/uninstall.sh "$STAGE/"
cp -R module/webroot "$STAGE/"
cp LICENSE "$STAGE/"
cp -R licenses "$STAGE/"
mkdir -p "$STAGE/call"
cp build/call/classes.dex "$BUILD/libnoise-call.so" models/fast_int8.onnx models/speaker.onnx call/run.sh "$STAGE/call/"
cp "$BUILD/pal-music" "$STAGE/call/pal_music"
"$STRIP" --strip-debug "$STAGE/call/libnoise-call.so" "$STAGE/call/pal_music"

cp "$BUILD/arm64-v8a.so" "$STAGE/zygisk/arm64-v8a.so"
"$STRIP" --strip-debug "$STAGE/zygisk/arm64-v8a.so"
cp module/lib/libonnxruntime.so "$STAGE/lib/libonnxruntime.so"
cp "$ACTIVE_MODEL" "$STAGE/models/active.onnx"
chmod 0644 "$STAGE/lib/"* "$STAGE/models/"* "$STAGE/zygisk/"*

VERSION=$(sed -n 's/^version=//p' module/module.prop)
ZIP="artifacts/NoiseAnd-${VERSION}.zip"
rm -f "$ZIP"
(cd "$STAGE" && zip -q -r "$ROOT/$ZIP" .)
ls -l "$ZIP"
unzip -l "$ZIP"
