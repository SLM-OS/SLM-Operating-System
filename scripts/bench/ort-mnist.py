#!/usr/bin/env python3
"""ONNX Runtime counterpart of SLM-OS `model bench mnist 200` (D1 item M3).

usage: ort-mnist.py <mnist.onnx> [iters=200] [runs=6]

Runs the same file SLM-OS embeds (models/test/mnist.onnx) on the CPU execution
provider, single-threaded (intra_op 1, inter_op 1) and with ORT's default thread
pool, `runs` times each; every run times `iters` inferences of an all-zero
1x1x28x28 input after 10 untimed warm-up inferences, and prints its average
latency in us. The analysis drops run 1 per mode. Prints onnxruntime version,
model sha256 and the CPU count.
"""
import hashlib
import os
import sys
import time

import numpy as np
import onnxruntime as ort

path = sys.argv[1]
iters = int(sys.argv[2]) if len(sys.argv) > 2 else 200
runs = int(sys.argv[3]) if len(sys.argv) > 3 else 6
print(f'onnxruntime {ort.__version__}; model sha256 '
      f'{hashlib.sha256(open(path, "rb").read()).hexdigest()}; cpus {os.cpu_count()}')
for mode in ('threads=1', 'threads=default'):
    so = ort.SessionOptions()
    if mode == 'threads=1':
        so.intra_op_num_threads = 1
        so.inter_op_num_threads = 1
    s = ort.InferenceSession(path, so, providers=['CPUExecutionProvider'])
    inp = s.get_inputs()[0]
    x = np.zeros([d if isinstance(d, int) else 1 for d in inp.shape], dtype=np.float32)
    for _ in range(10):
        s.run(None, {inp.name: x})
    for r in range(1, runs + 1):
        t0 = time.perf_counter()
        for _ in range(iters):
            s.run(None, {inp.name: x})
        us = (time.perf_counter() - t0) / iters * 1e6
        print(f'ort mnist {mode} run {r}: avg {us:.1f} us over {iters}')
