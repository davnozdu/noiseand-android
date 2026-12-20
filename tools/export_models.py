"""Adapt the current Ceva baseline's packed grouped linears to the fast exporter.

No weights are changed. Tensor aliases are resolved by semantic node paths.
Run the numerical parity check after exporting.
"""
import sys
from pathlib import Path
import onnx
from onnx import numpy_helper
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'upstream/src'))
from fast_dpdfnet.batched_export import export_batched_baseline

root = Path(__file__).resolve().parents[1]
m = onnx.load(root / 'models/dpdfnet_baseline.onnx')
paths = [
    ('/model/enc/erb_conv0/erb_conv0.1/Conv',1436),
    ('/model/enc/erb_conv1/erb_conv1.1/Conv',1439),
    ('/model/enc/erb_conv2/erb_conv2.1/Conv',1442),
    ('/model/enc/erb_conv3/erb_conv3.1/Conv',1445),
    ('/model/enc/df_conv0/df_conv0.2/Conv',1448),
    ('/model/enc/df_conv1/df_conv1.1/Conv',1451),
    ('/model/erb_dec/conv3p/conv3p.0/Conv',1454),
    ('/model/erb_dec/convt3/convt3.1/Conv',1457),
    ('/model/erb_dec/conv2p/conv2p.0/Conv',1460),
    ('/model/erb_dec/convt2/convt2.1/Conv',1463),
    ('/model/erb_dec/conv1p/conv1p.0/Conv',1466),
    ('/model/erb_dec/convt1/convt1.1/Conv',1469),
    ('/model/erb_dec/conv0p/conv0p.0/Conv',1472),
    ('/model/erb_dec/conv0_out/conv0_out.0/Conv',1475),
    ('/model/df_dec/df_convp/df_convp.2/Conv',1478),
]
init = {v.name: numpy_helper.to_array(v) for v in m.graph.initializer}
for path, number in paths:
    node = next(n for n in m.graph.node if n.name == path)
    for i, old in enumerate(node.input[1:]):
        name = f'onnx::Conv_{number+i}'
        if name not in init:
            m.graph.initializer.append(numpy_helper.from_array(init[old], name))
for name, w in list(init.items()):
    if w.ndim == 3 and name.endswith('.weight'):
        prefix = name[:-7]
        bias = init.get(prefix + '.bias')
        if bias is None:
            continue
        for g in range(w.shape[0]):
            m.graph.initializer.append(numpy_helper.from_array(w[g].T.copy(), f'{prefix}.layers.{g}.weight'))
            b = bias.reshape(w.shape[0], -1)[g].copy()
            m.graph.initializer.append(numpy_helper.from_array(b, f'{prefix}.layers.{g}.bias'))
adapted = root / 'models/export_adapter.onnx'
onnx.save(m, adapted)
export_batched_baseline(adapted, root/'models/fast_fp32.onnx', pad8_simd=False)
export_batched_baseline(adapted, root/'models/fast_int8.onnx', pad8_simd=False, fixed_t_qint8=4)
