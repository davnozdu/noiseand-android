"""Compare aligned 16 kHz float32 phone outputs to a clean synthetic reference."""
from pathlib import Path
import numpy as np

root = Path("build/call")
x = np.fromfile(root / "ref", "<f4").astype(float)
for name in ("noisy", "fp32", "int8"):
    y = np.fromfile(root / name, "<f4").astype(float)
    assert len(x) == len(y) and np.isfinite(y).all()
    n = 2 * len(x)
    corr = np.fft.irfft(np.fft.rfft(y, n) * np.fft.rfft(x, n).conj(), n)
    lag = int(np.argmax(corr[:3200]))
    ref, out = x[:len(x)-lag], y[lag:]
    target = ref * (ref @ out) / (ref @ ref)
    score = 10*np.log10(np.sum(target**2) / np.sum((target-out)**2))
    print(f"{name}: delay {lag/16:g} ms, SI-SDR {score:.2f} dB")
