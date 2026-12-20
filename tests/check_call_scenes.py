"""Synthetic stress cases for the installed phone filter. Run bench_call.sh first."""
import subprocess
import numpy as np
from check_call_jni import process, root

x = np.fromfile(root/"ref", "<f4").astype(float)
t = np.arange(len(x))/16000
rng = np.random.default_rng(42)
white = rng.normal(size=len(x))
def band(lo, hi):
    f = np.fft.rfftfreq(len(x), 1/16000)
    return np.fft.irfft(np.fft.rfft(white)*((f>=lo)&(f<=hi)))
def score(y, ref):
    target = ref * (ref @ y) / (ref @ ref)
    return 10*np.log10(np.sum(target**2)/np.sum((target-y)**2))
phase = 2*np.pi*93*t+2*np.sin(t*5)
motor = sum(np.sin(k*phase)/k for k in range(1,12))+band(150,3000)
traffic = (band(40,1400)+.07*white)*(0.1+np.exp(-((t-3)/1.2)**2))
wind = band(20,180)*(.1+np.sin(t*5)**8)
speech = subprocess.check_output(["say","-v","Daniel","-o",str(root/"other.aiff"),
    "Wait for me! Can you hear what I am saying? Listen to my voice."])
other = subprocess.check_output(["ffmpeg","-loglevel","error","-i",str(root/"other.aiff"),
    "-ar","16000","-ac","1","-f","s16le","-"])
voice = np.zeros_like(x)
samples = np.frombuffer(other,"<i2")[:len(x)]
voice[:len(samples)] = samples
for name, noise in [('motor',motor),('traffic',traffic),('wind',wind),('other voice',voice)]:
    mix=x+noise*(.7*x.std()/noise.std())
    pcm=np.clip(np.rint(mix*32768),-32768,32767).astype('<i2')
    out=process(pcm).astype(float)/32768
    before=score(pcm[:-800].astype(float)/32768,x[:-800])
    after=score(out[800:],x[:-800])
    print(f'{name}: SI-SDR {before:.2f} -> {after:.2f} dB')
