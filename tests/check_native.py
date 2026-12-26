"""Numerical parity against the upstream runtime and streaming boundary regression.

Usage: python tests/check_native.py build/host/noise-bench /path/to/libonnxruntime.dylib
"""
import sys, subprocess, wave, json
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'upstream/src'))
from fast_dpdfnet import FastDPDFNet
from fast_dpdfnet.cli import _run_reference_t1_16k

root=Path(__file__).resolve().parents[1]
exe=str(Path(sys.argv[1]).resolve());lib=str(Path(sys.argv[2]).resolve())
art=root/'artifacts';art.mkdir(exist_ok=True)
with wave.open(str(root/'upstream/docs/audio/scenario1_voices_1_noisy.wav')) as w:
    assert w.getframerate()==16000 and w.getnchannels()==1
    audio=np.frombuffer(w.readframes(w.getnframes()),dtype='<i2').astype(np.float32)/32768
audio=audio[:len(audio)//640*640];audio.tofile(art/'input.f32')
_,baseline=_run_reference_t1_16k(root/'models/dpdfnet_baseline.onnx',audio[:32000])
report={}
def snr(x,y):
    return float(10*np.log10(np.sum(x.astype(float)**2)/(np.sum((x.astype(float)-y)**2)+1e-30)))
for name in ['fast_fp32','fast_int8']:
    model=root/'models'/f'{name}.onnx'
    eng=FastDPDFNet(model);state=eng.create_stream()
    reference=np.concatenate([eng.process_chunk(audio[i:i+640],state) for i in range(0,len(audio),640)])
    reference.tofile(art/f'{name}_python.f32')
    output=art/f'{name}_native.f32'
    subprocess.run([exe,lib,str(model),str(art/'input.f32'),str(output),'1'],check=True)
    got=np.fromfile(output,np.float32)
    assert np.isfinite(got).all() and got.size==audio.size
    native_snr=snr(reference,got)
    export_snr=snr(baseline,reference[:baseline.size])
    assert native_snr>(100 if name=='fast_fp32' else 40),(name,native_snr)
    assert export_snr>(100 if name=='fast_fp32' else 30),(name,export_snr)
    report[name]={'native_python_snr_db':native_snr,'export_baseline_snr_db':export_snr,'max_native_error':float(abs(reference-got).max())}

def layout(rate,channels):
    # Reads of 40 or 80 ms carry no queue delay; any other size only shifts the same sound, by 40 ms at most.
    n=int(audio.size*rate/16000)
    signal=np.interp(np.arange(n)*16000/rate,np.arange(audio.size),audio).astype(np.float32)
    path=art/f'test-{rate}-{channels}.f32';np.repeat(signal,channels).tofile(path)
    def run(size):
        out=art/f'test-{rate}-{channels}-{size}.f32'
        subprocess.run([exe,lib,str(root/'models/fast_int8.onnx'),str(path),str(out),'1',str(rate),str(channels),str(size)],check=True)
        got=np.fromfile(out,np.float32);assert got.size==n*channels and np.isfinite(got).all()
        if channels==2:np.testing.assert_array_equal(got[::2],got[1::2])
        return got[::channels]
    block=rate*40//1000
    base=run(block);np.testing.assert_array_equal(base,run(block*2))
    if rate==16000:np.testing.assert_array_equal(base,np.fromfile(art/'fast_int8_native.f32',np.float32))
    m=n//2
    # Negative size: raw sample count per call, splitting interleaved frames for stereo.
    for size in (rate//10,137,-411,0):
        got=run(size)
        assert any(np.array_equal(got[m:],base[m-d:n-d]) for d in range(block+2)),(rate,channels,size)
with ThreadPoolExecutor(4) as pool:
    list(pool.map(lambda x:layout(*x),[(r,c) for r in (8000,16000,44100,48000,96000) for c in (1,2)]))
report['streaming']='10 rate/channel configurations; no queue delay at 40/80 ms reads, at most 40 ms otherwise, same sound'
drift=root/'build/host/noise-resampler-test'
if drift.exists():
    subprocess.run([str(drift),'6'],check=True)
    report['long_capture']='queue balanced for 6 h at 8-96 kHz'
(art/'native-checks.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report,indent=2))
