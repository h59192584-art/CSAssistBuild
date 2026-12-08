"""Rewrite int64 Mod nodes so DirectML can own the whole graph.

DirectML has no int64 Mod kernel, so a single `TopK` -> `Mod 8` in the e2e head
keeps one node on the CPU EP. ONNX Runtime refuses `ep.dml.enable_graph_capture`
unless every node sits on the DML EP, so that one node is enough to make graph
capture impossible.

`Mod(x, m)` with fmod=0 on non-negative int64 is the truncated remainder, which is
exactly `x - (x / m) * m`, so this rewrite is value-identical and lets the graph
partition 100% onto DirectML.

Usage:
    python patch_mod_for_dml.py MODEL.onnx [OUT.onnx]

The default output is MODEL with a "-dml" suffix. Point the desktop model picker
at the rewritten file; the original is not modified.
"""
import os
import sys

try:
    import numpy as np
    import onnx
    from onnx import helper, numpy_helper
except ImportError as exc:  # pragma: no cover - setup guidance only
    raise SystemExit("missing dependency (%s); run Patch-ModForDML.bat instead" % exc)


def rewrite(model):
    graph = model.graph
    initializers = {t.name: t for t in graph.initializer}
    rewritten, skipped = [], []
    for node in list(graph.node):
        if node.op_type != "Mod":
            continue
        dividend, divisor = list(node.input)[:2]
        out = node.output[0]
        const = initializers.get(divisor)
        if const is None:
            skipped.append((node.name, "divisor is a runtime value"))
            continue
        value = numpy_helper.to_array(const)
        if value.dtype != np.int64 or value.size != 1 or int(value.ravel()[0]) <= 0:
            skipped.append((node.name, "divisor %r is not a positive int64 scalar"
                            % (value,)))
            continue
        tag = node.name or "mod"
        quotient, product = tag + "_dml_div", tag + "_dml_mul"
        index = list(graph.node).index(node)
        graph.node.remove(node)
        # Insert in place: appending would break the topological order the checker
        # requires, because the consumers follow the original Mod node.
        for offset, new_node in enumerate([
            helper.make_node("Div", [dividend, divisor], [quotient], name=quotient),
            helper.make_node("Mul", [quotient, divisor], [product], name=product),
            helper.make_node("Sub", [dividend, product], [out], name=tag + "_dml_sub"),
        ]):
            graph.node.insert(index + offset, new_node)
        rewritten.append((node.name, dividend, int(value.ravel()[0])))
    return rewritten, skipped


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    src = argv[1]
    dst = argv[2] if len(argv) > 2 else os.path.splitext(src)[0] + "-dml.onnx"
    model = onnx.load(src, load_external_data=False)
    rewritten, skipped = rewrite(model)
    for name, dividend, divisor in rewritten:
        print("rewrote %s: Mod(%s, %d) -> Div/Mul/Sub" % (name, dividend, divisor))
    for name, why in skipped:
        print("kept %s: %s" % (name, why))
    if not rewritten:
        print("no rewritable int64 Mod node found; the model is unchanged")
    try:
        onnx.checker.check_model(model)
        print("onnx.checker: ok")
    except Exception as exc:  # advisory only; some exports ship pre-existing issues
        print("onnx.checker warning: %s" % exc)
    onnx.save(model, dst)
    print("saved %s (rewritten=%d, kept=%d)" % (dst, len(rewritten), len(skipped)))
    if rewritten:
        print("Load this file in the desktop GUI, enable DirectML graph capture and restart inference.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
