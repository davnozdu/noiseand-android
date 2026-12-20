#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
out=build/call
mkdir -p "$out"
jar="$ANDROID_SDK_ROOT/platforms/android-34/android.jar"
"$JAVA_HOME/bin/javac" --release 11 -classpath "$jar" -d "$out" call/CallProbe.java
"$ANDROID_SDK_ROOT/build-tools/34.0.0/d8" --min-api 34 --lib "$jar" --output "$out" "$out/CallProbe.class"
case "${1:-}" in ""|silent|uplink|selftest|offline) ;; *) exit 2;; esac
cmake --build build/android --target noise-call
dir=/data/adb/noise-call
adb shell "su -c 'mkdir -p $dir && chmod 700 $dir && test ! -d $dir/running'"
for file in "$out/classes.dex" build/android/libnoise-call.so models/fast_int8.onnx call/run.sh; do
    target="$dir/${file##*/}"
    adb exec-in "su -c 'rm -f $target && cat > $target'" < "$file"
    adb shell "su -c 'chmod 400 $target'"
    expected=$(shasum -a 256 "$file" | cut -d' ' -f1)
    actual=$(adb shell "su -c 'sha256sum $target'" | cut -d' ' -f1)
    [ "$expected" = "$actual" ] || { echo "Checksum mismatch: $target" >&2; exit 1; }
done
adb shell "su -c 'sh $dir/run.sh ${1:-}'"
