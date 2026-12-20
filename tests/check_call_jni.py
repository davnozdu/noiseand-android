"""Compare the installed call JNI path with noise-bench on identical PCM16."""
import subprocess
from pathlib import Path
import numpy as np

root = Path("build/call")
def process(pcm):
    remote = "cd /data/adb/noise-call && CLASSPATH=/data/adb/noise-call/classes.dex timeout 15 app_process /system/bin CallProbe fixture"
    data = subprocess.check_output(["adb", "shell", "-T", "su -c '"+remote+"'"], input=pcm.tobytes(), timeout=25)
    header, marker, raw = data.partition(b"PCM16_BEGIN\n")
    if not marker or len(raw) != pcm.nbytes:
        raise RuntimeError(f"Unexpected JNI output: {header[:250]!r}, {len(raw)} bytes")
    return np.frombuffer(raw, "<i2")

if __name__ == "__main__":
    pcm = np.clip(np.rint(np.fromfile(root/"noisy", "<f4")*32768), -32768, 32767).astype("<i2")
    assert pcm.size == 128000
    out = process(pcm)
    expected = np.clip(np.rint(np.fromfile(root/"int8", "<f4")*32768), -32768, 32767)
    assert np.max(np.abs(out.astype(float))) > 100
    np.testing.assert_allclose(out, expected, rtol=0, atol=1)
    print(f"JNI OK: {len(out)} samples, max error {np.max(np.abs(out-expected))} PCM units")
