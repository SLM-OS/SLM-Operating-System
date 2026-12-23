#!/usr/bin/env python3
"""Write the ONNX loader's test files with the `onnx` package (#1726).

    python3 scripts/tools/make-onnx-fixtures.py models/test

raw_data.onnx keeps every initializer in `raw_data`; external_data.onnx is the
same model with its data in another file, which is not kept. The tests are in
runtime/src/inference/engine.rs (`onnx_files`). The output for the input
0, 1, ... 15, computed by the package's reference evaluator, is printed.
"""

import os
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper
from onnx.reference import ReferenceEvaluator


def model():
    def weight(name, values, shape, dtype):
        return numpy_helper.from_array(np.array(values, dtype).reshape(shape), name)

    # 23 FP32 values lie before the int64 target, which puts it on a 4-byte
    # boundary in the weight block. The target splits the batch, so the
    # engine's fallback, [1, 8], does not fit the MatMul.
    inits = [
        weight("conv_w", range(-9, 9), [2, 1, 3, 3], np.float32),
        weight("conv_b", [0.5, -0.5], [2], np.float32),
        weight("add_b", [1, 2, 3], [3], np.float32),
        weight("shape", [2, -1], [2], np.int64),
        weight("w", [i / 4 for i in range(12)], [4, 3], np.float16),
    ]
    nodes = [
        helper.make_node("Conv", ["x", "conv_w", "conv_b"], ["c"]),
        helper.make_node("Reshape", ["c", "shape"], ["r"]),
        helper.make_node("MatMul", ["r", "w"], ["m"]),
        helper.make_node("Add", ["m", "add_b"], ["y"]),
    ]
    graph = helper.make_graph(
        nodes, "raw_data",
        [helper.make_tensor_value_info("x", TensorProto.FLOAT, [1, 1, 4, 4])],
        [helper.make_tensor_value_info("y", TensorProto.FLOAT, [2, 3])],
        inits)
    return helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)],
                             ir_version=8)


def reference(m):
    # MatMul wants one type; SLM-OS widens FP16 weights at load.
    wide = onnx.ModelProto()
    wide.CopyFrom(m)
    for t in wide.graph.initializer:
        if t.data_type == TensorProto.FLOAT16:
            t.CopyFrom(numpy_helper.from_array(
                numpy_helper.to_array(t).astype(np.float32), t.name))
    onnx.checker.check_model(wide)
    x = np.arange(16, dtype=np.float32).reshape(1, 1, 4, 4)
    return ReferenceEvaluator(wide).run(None, {"x": x})[0]


def main():
    out = sys.argv[1]
    m = model()
    assert all(t.HasField("raw_data") for t in m.graph.initializer)
    onnx.save(m, os.path.join(out, "raw_data.onnx"))
    print(reference(m).flatten().tolist())

    data = "external_data.bin"
    onnx.save(m, os.path.join(out, "external_data.onnx"), save_as_external_data=True,
              location=data, size_threshold=0)
    os.remove(os.path.join(out, data))


if __name__ == "__main__":
    main()
