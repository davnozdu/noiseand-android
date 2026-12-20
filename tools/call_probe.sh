#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
case "${1:-}" in ""|silent|uplink|selftest|offline) ;; *) exit 2;; esac
sh tools/build_call.sh
out=build/call
dir=/data/adb/noise-call
adb shell "su -c 'mkdir -p $dir && chmod 700 $dir && test ! -d $dir/running'"
for file in "$out/classes.dex" build/android/libnoise-call.so models/fast_int8.onnx models/speaker.onnx call/run.sh; do
    target="$dir/${file##*/}"
    adb exec-in "su -c 'cat > $target.new && mv -f $target.new $target'" < "$file"
    adb shell "su -c 'chmod 400 $target'"
    expected=$(shasum -a 256 "$file" | cut -d' ' -f1)
    actual=$(adb shell "su -c 'sha256sum $target'" | cut -d' ' -f1)
    [ "$expected" = "$actual" ] || { echo "Checksum mismatch: $target" >&2; exit 1; }
done
adb shell "su -c 'sh $dir/run.sh ${1:-}'"
