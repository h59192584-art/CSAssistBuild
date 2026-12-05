"""Offline ONNX -> IR regression using tiny synthetic graphs, not application capture."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import numpy as np
import onnx
from onnx import helper, TensorProto, numpy_helper
import openvino as ov


def make_model(path, output_type):
    x = helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, 256, 256])
    y = helper.make_tensor_value_info("output", output_type, [1, 2, 6])
    bias = numpy_helper.from_array(np.arange(12, dtype=np.float32).reshape(1, 2, 6) / 16, "bias")
    nodes = [
        helper.make_node("ReduceMean", ["input"], ["mean"], keepdims=0),
        helper.make_node("Add", ["mean", "bias"], ["sum"]),
        helper.make_node("Cast", ["sum"], ["output"], to=output_type),
    ]
    graph = helper.make_graph(nodes, "ir_conversion_test", [x], [y], [bias])
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 9
    onnx.checker.check_model(model)
    onnx.save(model, str(path))


def run_cases(converter, root):
    core = ov.Core()
    assert "CPU" in core.available_devices, "CPU plugin needed for offline numerical test"
    for original in ("fp32", "fp16"):
        source = root / f"模型_{original}.onnx"
        make_model(source, TensorProto.FLOAT if original == "fp32" else TensorProto.FLOAT16)
        ref = core.compile_model(core.read_model(source), "CPU")
        for weights, mode in (("fp32", "preserve"), ("fp16", "preserve"),
                              ("fp32", "fp16"), ("fp16", "fp32")):
            dest = root / f"{original}_{weights}_{mode}"
            command = [str(converter), str(source), str(dest), weights, mode]
            subprocess.run(command, check=True, timeout=90)
            xml = dest / (source.stem + ".xml")
            assert xml.is_file() and xml.with_suffix(".bin").stat().st_size > 0
            saved = core.read_model(xml)
            expected = original if mode == "preserve" else mode
            assert saved.output(0).element_type == (ov.Type.f16 if expected == "fp16" else ov.Type.f32)
            assert list(saved.input(0).shape) == [1, 3, 256, 256]
            assert list(saved.output(0).shape) == [1, 2, 6]
            ir = core.compile_model(saved, "CPU")
            for value in (0.25, 0.75):
                data = np.full((1, 3, 256, 256), value, np.float32)
                np.testing.assert_allclose(ir([data])[0], ref([data])[0], rtol=0.002, atol=0.002)
            before = xml.read_bytes()
            repeat = subprocess.run(command, timeout=90, capture_output=True)
            assert repeat.returncode != 0 and before == xml.read_bytes(), "overwrite protection failed"
    bad = root / "invalid.onnx"
    bad.write_bytes(b"not an ONNX model")
    dest = root / "invalid_ir"
    failed = subprocess.run([str(converter), str(bad), str(dest), "fp16", "preserve"], timeout=90)
    assert failed.returncode != 0 and not dest.exists()

def run():
    p = argparse.ArgumentParser()
    p.add_argument("--converter", type=Path, required=True)
    p.add_argument("--workdir", type=Path, help=argparse.SUPPRESS)
    args = p.parse_args()
    converter = args.converter.resolve(strict=True)
    if args.workdir is not None:
        run_cases(converter, args.workdir)
        return
    # OpenVINO can retain memory-mapped BIN weights until process exit.
    # Keep the temporary directory owned by the parent, and let the worker
    # exit before cleanup so Windows has released all model file handles.
    with tempfile.TemporaryDirectory(prefix="IR测试_") as td:
        subprocess.run([sys.executable, str(Path(__file__).resolve()),
                        "--converter", str(converter), "--workdir", td],
                       check=True, timeout=600)
    print("ONNX/IR FP32/FP16 conversion and CPU numerical regressions passed.")


if __name__ == "__main__":
    run()
