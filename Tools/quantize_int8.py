"""Offline NNCF PTQ for fixed-shape FP32 NCHW OpenVINO/ONNX models.
The user supplies representative ROI images. Never substitutes random data.
"""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import tempfile


def pixels(path, side):
    import numpy as np
    from PIL import Image
    with Image.open(path) as im:
        rgb = np.asarray(im.convert('RGB'), dtype=np.uint8)
    h, w = rgb.shape[:2]
    if not h or not w:
        raise ValueError(f'Empty image: {path}')
    # Exact floor-coordinate nearest-neighbor, as in the C++ preprocessor.
    x = np.arange(side, dtype=np.int64) * w // side
    y = np.arange(side, dtype=np.int64) * h // side
    return np.ascontiguousarray(rgb[y[:, None], x[None, :]].transpose(2, 0, 1)[None], dtype=np.float32) / np.float32(255)


def shape_check(model):
    import openvino as ov
    if len(model.inputs) != 1 or len(model.outputs) != 1:
        raise ValueError('Expected one input and output')
    inp, out = model.input(0), model.output(0)
    s, o = list(inp.shape), list(out.shape)
    if len(s) != 4 or s[:2] != [1, 3] or s[2] != s[3] or s[2] not in (256, 320, 416, 512, 640) or inp.element_type != ov.Type.f32:
        raise ValueError('Input must be FP32 [1,3,S,S], S=256/320/416/512/640')
    if len(o) != 3 or o[0] != 1 or o[1] <= 0 or o[2] != 6 or out.element_type != ov.Type.f32:
        raise ValueError('Output must be FP32 [1,N,6]')
    return s[2]


def quantize(source, folder, output, count):
    import nncf
    import openvino as ov
    import numpy as np
    if output.suffix.lower() != '.xml':
        raise ValueError('Output must end with .xml')
    if output.exists() or output.with_suffix('.bin').exists() or output.with_suffix('.json').exists():
        raise ValueError('Output already exists; choose another filename')
    if not folder.is_dir():
        raise ValueError('Calibration directory not found')
    core = ov.Core()
    model = core.read_model(str(source))
    side = shape_check(model)
    if any(op.get_type_name() == 'FakeQuantize' for op in model.get_ops()):
        raise ValueError('Model already contains FakeQuantize; use the original model')
    candidates = sorted(p for p in folder.rglob('*') if p.is_file() and p.suffix.lower() in ('.png','.jpg','.jpeg','.bmp','.webp'))
    unique, seen = [], set()
    for path in candidates:
        key = hashlib.sha256(path.read_bytes()).digest()
        if key not in seen:
            seen.add(key); unique.append(path)
    if len(unique) < 32:
        raise ValueError('At least 32 distinct representative ROI images required; 100–300 recommended')
    # Spread across filename order; keep a separate small holdout subset.
    holdout = unique[::max(5, len(unique)//12)][:12]
    excluded = set(holdout)
    candidates = [p for p in unique if p not in excluded]
    count = min(count, len(candidates))
    chosen = [candidates[i*len(candidates)//count] for i in range(count)]
    for p in chosen + holdout:
        pixels(p, side)  # Fail before writing outputs if an image cannot be decoded.
    dataset = nncf.Dataset(chosen, lambda p: pixels(p, side))
    print(f'PTQ calibration: {count} images, holdout: {len(holdout)}, input={side}', flush=True)
    q = nncf.quantize(model, dataset, preset=nncf.QuantizationPreset.MIXED, subset_size=count)
    shape_check(q)
    fq = [op for op in q.get_ops() if op.get_type_name() == 'FakeQuantize' and int(op.get_attributes().get('levels', 0)) in (255,256)]
    if not fq:
        raise RuntimeError('Quantization did not produce 8-bit FakeQuantize operations; no output published')
    baseline = core.compile_model(core.read_model(str(source)), 'CPU')
    quantized = core.compile_model(q, 'CPU')
    differences = []
    for path in holdout:
        data = pixels(path, side)
        a = np.asarray(baseline([data])[baseline.output(0)])
        b = np.asarray(quantized([data])[quantized.output(0)])
        if a.shape != b.shape or not np.isfinite(b).all():
            raise RuntimeError('Quantized output invalid on holdout images')
        differences.append(float(np.mean(np.abs(a-b))))
    report = {'source':str(source), 'input_size':side, 'calibration_count':count,
              'holdout_count':len(holdout), 'fake_quantize_8bit_ops':len(fq),
              'holdout_raw_output_mae':sum(differences)/len(differences),
              'warning':'Raw output MAE is not mAP or detection accuracy. Validate with labeled held-out data before replacing baseline.'}
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        xml = Path(temp) / output.name
        ov.save_model(q, str(xml), compress_to_fp16=False)
        shape_check(core.read_model(str(xml)))
        # Move BIN first; publish XML last so incomplete model cannot be selected.
        xml.with_suffix('.bin').rename(output.with_suffix('.bin'))
        try:
            output.with_suffix('.json').write_text(json.dumps(report, ensure_ascii=False, indent=2),encoding='utf-8')
            xml.rename(output)
        except Exception:
            output.with_suffix('.bin').unlink(missing_ok=True)
            output.with_suffix('.json').unlink(missing_ok=True)
            raise
    print(json.dumps(report, ensure_ascii=False, indent=2))
    print('Saved:', output)


def self_test():
    import numpy as np
    from PIL import Image
    with tempfile.TemporaryDirectory() as t:
        p=Path(t)/'color.png'
        a=np.arange(17*19*3,dtype=np.uint16).reshape(19,17,3).astype(np.uint8)
        Image.fromarray(a).save(p)
        for side in (256,320,416,512,640):
            x=pixels(p,side)
            assert x.shape==(1,3,side,side) and x.dtype==np.float32 and x.flags.c_contiguous
            for y,z in ((0,0),(side-1,side-1),(side//2,side//3)):
                np.testing.assert_allclose(x[0,:,y,z],a[y*19//side,z*17//side,:]/255,atol=1e-7)
    print('Calibration preprocessing self-test passed')


def ptq_self_test():
    # Synthetic fixture only: exercises the tool, not a usable production model.
    import numpy as np
    import openvino as ov
    from openvino import opset13 as ops
    from PIL import Image
    with tempfile.TemporaryDirectory() as t:
        root=Path(t); data=root/'fixture';data.mkdir()
        rng=np.random.default_rng(17)
        p=ops.parameter([1,3,256,256],ov.Type.f32,name='image')
        w=ops.constant(rng.normal(0,0.1,(6,3,1,1)).astype(np.float32))
        c=ops.convolution(p,w,[1,1],[0,0],[0,0],[1,1])
        out=ops.reshape(ops.reduce_mean(ops.relu(c),ops.constant(np.array([2,3],np.int64)),False),ops.constant(np.array([1,1,6],np.int64)),False)
        model=ov.Model([out],[p],'ptq_fixture')
        assert shape_check(model)==256
        for side in (512,640):
            probe=ops.parameter([1,3,side,side],ov.Type.f32)
            probe_out=ops.reshape(ops.reduce_mean(probe,ops.constant(np.array([2,3],np.int64)),False),ops.constant(np.array([1,1,3],np.int64)),False)
            probe_out=ops.concat([probe_out,probe_out],2)
            assert shape_check(ov.Model([probe_out],[probe]))==side
        src=root/'fixture.xml';ov.save_model(model,str(src),compress_to_fp16=False)
        for i in range(36):Image.fromarray(rng.integers(0,256,(16,16,3),dtype=np.uint8)).save(data/f'{i:02}.png')
        dst=root/'fixture_int8.xml';quantize(src,data,dst,24)
        assert dst.exists() and dst.with_suffix('.bin').exists()
        assert json.loads(dst.with_suffix('.json').read_text(encoding='utf-8'))['fake_quantize_8bit_ops']>0
    print('NNCF PTQ synthetic end-to-end test passed')


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--model',type=Path);p.add_argument('--calibration',type=Path);p.add_argument('--output',type=Path)
    p.add_argument('--count',type=int,default=256);p.add_argument('--self-test',action='store_true');p.add_argument('--self-test-ptq',action='store_true')
    a=p.parse_args()
    if a.self_test: self_test();return
    if a.self_test_ptq: self_test();ptq_self_test();return
    def ask(v,label):return v or Path(input(label).strip().strip('"'))
    if a.count<24:raise ValueError('count must be >=24')
    quantize(ask(a.model,'Original ONNX / XML path: '),ask(a.calibration,'Representative ROI image directory: '),ask(a.output,'Output XML path: '),a.count)

if __name__=='__main__':
    try:main()
    except Exception as e:print('ERROR:',e,file=sys.stderr);sys.exit(1)
