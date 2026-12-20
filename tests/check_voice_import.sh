#!/bin/sh
# No microphone, profile replacement or call required. Run tools/bench_call.sh first.
set -eu
cd "$(dirname "$0")/.."
for ext in wav m4a; do
    name="noise-test-$$.$ext"
    target="/sdcard/Download/$name"
    adb shell "test ! -e $target"
    ffmpeg -y -loglevel error -stream_loop 2 -i build/call/speech.aiff -ar 44100 -ac 2 -t 16 "build/call/$name"
    trap 'adb shell rm -f "$target"' EXIT
    adb push "build/call/$name" "$target"
    key=$(printf %s "$name" | base64 | tr -d '=')
    adb shell "su -c 'sh /data/adb/noise-call/run.sh files'" | grep -Fx "FILE $key"
    adb shell "su -c 'sh /data/adb/noise-call/run.sh checkfile $key'"
    adb shell rm -f "$target"
    trap - EXIT
done
