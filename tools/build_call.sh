#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
model=models/speaker.onnx
hash=0be5daa2973ccf935ff75016ac908e78a2b8bba6b0d92a4d51474a6f4e767704
if [ ! -f "$model" ]; then
    mkdir -p models
    curl -fsSL "https://github.com/k2-fsa/sherpa-onnx/releases/download/speaker-recongition-models/wespeaker_en_voxceleb_CAM++_LM.onnx" -o "$model.tmp"
    echo "$hash  $model.tmp" | shasum -a 256 -c -
    mv "$model.tmp" "$model"
fi
echo "$hash  $model" | shasum -a 256 -c -
out=build/call
mkdir -p "$out"
jar="$ANDROID_SDK_ROOT/platforms/android-34/android.jar"
"$JAVA_HOME/bin/javac" --release 11 -classpath "$jar" -d "$out" call/CallProbe.java call/Voice.java call/Sample.java call/TxGuard.java call/CallWatcher.java
"$ANDROID_SDK_ROOT/build-tools/34.0.0/d8" --min-api 34 --lib "$jar" --output "$out" "$out/CallProbe.class" "$out/Voice.class" "$out/Sample.class" "$out/TxGuard.class" "$out/CallWatcher.class"
cmake --build build/android --target noise-call pal-music
