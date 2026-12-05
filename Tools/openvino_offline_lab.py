"""V5.0.0 offline OpenVINO model validation laboratory.
No capture, device control, networking, or application hooks.
"""
import argparse
import json
import math
from pathlib import Path
import re
import sys
import time

import numpy as np

VERSION = "5.0.0-dev"
MAX_ELEMENTS = 16_777_216


def percentile(values, q):
    if not values or not 0 <= q <= 100:
        raise ValueError("invalid percentile input")
    s = sorted(values)
    p = (len(s) - 1) * q / 100
    i = int(p)
    return s[i] + (s[min(i + 1, len(s) - 1)] - s[i]) * (p - i)


def summary(values):
    if not values or any(not math.isfinite(v) or v < 0 for v in values):
        raise ValueError("invalid timing samples")
    return {"count": len(values), "mean_ms": sum(values) / len(values),
            "p50_ms": percentile(values, 50), "p95_ms": percentile(values, 95),
            "p99_ms": percentile(values, 99), "max_ms": max(values)}


def compare(reference, candidate, atol, rtol):
    if len(reference) != len(candidate) or not reference:
        return {"passed": False, "reason": "output count mismatch"}
    details = []
    for i, (a, b) in enumerate(zip(reference, candidate)):
        if a.shape != b.shape or a.size == 0:
            return {"passed": False, "reason": f"output {i} shape/size mismatch"}
        if not (np.isfinite(a).all() and np.isfinite(b).all()):
            return {"passed": False, "reason": f"output {i} non-finite"}
        a, b = a.astype(np.float64), b.astype(np.float64)
        delta = np.abs(a - b)
        ok = bool(np.all(delta <= atol + rtol * np.abs(a)))
        details.append({"index": i, "shape": list(a.shape),
                        "max_abs_error": float(delta.max()), "passed": ok})
    return {"passed": all(d["passed"] for d in details), "outputs": details}


def patterns(shape):
    if not shape or any(d <= 0 for d in shape) or math.prod(shape) > MAX_ELEMENTS:
        raise ValueError("expected nonempty fixed shape within element limit")
    rng = np.random.default_rng(500)
    a = rng.random(shape, dtype=np.float32)
    b = 1.0 - a
    return a, b


def run_request(req, arr, outputs):
    req.infer({0: arr})
    return [np.array(req.get_output_tensor(i).data, copy=True) for i in range(outputs)]


def compile_on(core, model, device):
    t0 = time.perf_counter_ns()
    compiled = core.compile_model(model, device, {"PERFORMANCE_HINT": "LATENCY"})
    return compiled, (time.perf_counter_ns() - t0) / 1e6


def analyze(args):
    import openvino as ov
    core = ov.Core()
    if args.device not in core.available_devices:
        raise RuntimeError(f"requested device {args.device} not available; available: {core.available_devices}")
    if "CPU" not in core.available_devices:
        raise RuntimeError("CPU reference device is required; no implicit fallback")
    if args.synthetic:
        from openvino import opset13 as ops
        x = ops.parameter([1, 16], np.float32, name="x")
        y = ops.relu(ops.multiply(x, ops.constant(np.float32(2))))
        model = ov.Model([y], [x], "offline_synthetic")
    else:
        model = core.read_model(str(args.model))
    if len(model.inputs) != 1 or not model.input(0).partial_shape.is_static:
        raise ValueError("only one fixed-shape input is supported")
    if model.input(0).element_type != ov.Type.f32:
        raise ValueError("only FP32 external input is supported")
    shape = tuple(int(v) for v in model.input(0).shape)
    a, b = patterns(shape)
    reference, cpu_compile_ms = compile_on(core, model, "CPU")
    candidate, device_compile_ms = compile_on(core, model, args.device)
    ref_req = reference.create_infer_request()
    req = candidate.create_infer_request()
    ref_a = run_request(ref_req, a, len(reference.outputs))
    ref_b = run_request(ref_req, b, len(reference.outputs))
    checks = []
    # Alternate inputs and compare every copied output with its CPU reference.
    for i in range(8):
        arr, expected = (a, ref_a) if i % 2 == 0 else (b, ref_b)
        actual = run_request(req, arr, len(candidate.outputs))
        checks.append(compare(expected, actual, args.atol, args.rtol))
    passed = all(c["passed"] for c in checks)
    distinguishable = not compare(ref_a, ref_b, args.atol, args.rtol)["passed"]
    report = {"version": VERSION, "runtime": ov.get_version(),
              "device": args.device, "available_devices": core.available_devices,
              "input_shape": list(shape), "input_type": "f32", "synthetic": args.synthetic,
              "atol": args.atol, "rtol": args.rtol, "reference_device": "CPU",
              "cpu_compile_ms": cpu_compile_ms, "device_compile_ms": device_compile_ms,
              "validation_passed": passed, "reference_patterns_distinguishable": distinguishable,
              "checks": checks,
              "timing_scope": "synchronous offline infer call; excludes input generation and output copy; not end-to-end latency"}
    if passed:
        samples = []
        for i in range(args.warmup + args.iterations):
            arr = a if i % 2 == 0 else b
            start = time.perf_counter_ns()
            req.infer({0: arr})
            elapsed = (time.perf_counter_ns() - start) / 1e6
            if i >= args.warmup:
                samples.append(elapsed)
        report["timing"] = summary(samples)
        report["warmup"] = args.warmup
    return report


def parser():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--version", action="version", version=VERSION)
    group = p.add_mutually_exclusive_group(required=True)
    group.add_argument("--synthetic", action="store_true")
    group.add_argument("--model", type=Path, help="local ONNX or OpenVINO IR XML file")
    p.add_argument("--device", default="CPU")
    p.add_argument("--warmup", type=int, default=5)
    p.add_argument("--iterations", type=int, default=30)
    p.add_argument("--atol", type=float, default=1e-3)
    p.add_argument("--rtol", type=float, default=1e-3)
    p.add_argument("--report", type=Path, help="optional new JSON report path")
    return p


def main(argv=None):
    p = parser()
    args = p.parse_args(argv)
    if not re.fullmatch(r"(CPU|GPU|NPU)(\.\d+)?", args.device):
        p.error("explicit CPU/GPU/NPU device only")
    if not 0 <= args.warmup <= 1000 or not 1 <= args.iterations <= 10000:
        p.error("warmup or iterations out of range")
    if not all(math.isfinite(x) and 0 <= x <= 1 for x in (args.atol, args.rtol)):
        p.error("tolerances must be finite and in [0, 1]")
    if args.model and (args.model.suffix.lower() not in (".onnx", ".xml") or not args.model.is_file()):
        p.error("existing local ONNX or XML model required")
    if args.report and args.report.suffix.lower() != ".json":
        p.error("report must have .json extension")
    try:
        report = analyze(args)
        payload = json.dumps(report, indent=2, allow_nan=False)
        if args.report:
            with args.report.open("x", encoding="utf-8") as out:
                out.write(payload + "\n")
        print(payload)
        return 0 if report["validation_passed"] else 2
    except Exception as exc:
        print(f"Offline validation failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
