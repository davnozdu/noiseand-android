#!/bin/sh
# macOS host. Only synthetic speech and model files are sent to the phone.
set -eu
cd "$(dirname "$0")/.."
mkdir -p build/call
cmake --build build/android --target noise-bench
say -o build/call/speech.aiff "This is a test of the microphone. The quick brown fox jumps over the lazy dog. Can you hear my voice clearly?"
ffmpeg -loglevel error -y -i build/call/speech.aiff -ar 16000 -ac 1 -f s16le build/call/speech.raw
python3 - <<'PY'
import numpy as np
x=np.fromfile('build/call/speech.raw','<i2')[:112000]/32768.
x=np.pad(x,(16000,112000-len(x)))
x.astype('f').tofile('build/call/ref')
y=x+np.random.default_rng(42).normal(0,np.std(x)*.7,len(x))
(np.clip(np.rint(y*32768),-32768,32767)/32768).astype('f').tofile('build/call/noisy')
PY
d=$(adb shell mktemp -d /data/local/tmp/noisebench.XXXXXX)
case "$d" in /data/local/tmp/noisebench.??????) ;; *) exit 1 ;; esac
trap 'adb shell rm -rf "$d"' EXIT
adb push build/android/noise-bench models/fast_*.onnx build/call/noisy module/lib/libonnxruntime.so "$d/"
for m in fp32 int8; do
    adb shell "cd $d && chmod 700 noise-bench && ./noise-bench $d/libonnxruntime.so fast_$m.onnx noisy $m -2"
    adb pull "$d/$m" build/call/
done
python3 tools/check_call_signal.py
