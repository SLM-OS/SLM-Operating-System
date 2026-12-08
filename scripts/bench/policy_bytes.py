#!/usr/bin/env python3
"""Trained-model parameter tables in the source tree (D1 item X3).

usage: policy_bytes.py   (run from the repository root)

Counts the elements and bytes of every array declared in the generated or
exported weight files: C `const float|int8_t name[dims]` and Rust
`const|static NAME: [[T; a]; b]` / `[T; n]`. XGBoost policies compiled to
code (xgb_policy_generated.rs) have no table: their trees are counted as
`if` comparisons in the generated function. The embedded ONNX model is
counted by file size. Which tables a given build links is decided by
CMake (AI_WEIGHTS, EVICTION_MODELS, platform), so the report pairs this
with `nm -S` of the built images.
"""
import os
import re

SIZES = {'float': 4, 'f32': 4, 'int8_t': 1, 'i8': 1, 'uint8_t': 1, 'u8': 1,
         'int16_t': 2, 'i16': 2, 'int32_t': 4, 'i32': 4}
FILES = [
    ('scheduler MLP (real weights, AI_WEIGHTS=real)', 'kernel/sched/ai/ai_weights_mlp_real.c'),
    ('scheduler MLP (default weights)', 'kernel/sched/ai/ai_weights_mlp.c'),
    ('scheduler PPO actor', 'kernel/sched/ai/ai_weights_ppo.c'),
    ('eviction MLP, int8 (CPU path)', 'runtime/src/mm/eviction/generated/mlp_policy_generated.rs'),
    ('eviction MLP, fp32', 'runtime/src/mm/eviction/generated/mlp_policy_f32.rs'),
    ('eviction MLP, fp32 (GA10B GPU pipeline)', 'kernel/gpu/nvidia/ga10b_eviction_weights.c'),
]
C_DECL = re.compile(r'(?:const\s+)?(float|int8_t|uint8_t|int16_t|int32_t)\s+(\w+)\s*((?:\[[^\]]+\])+)\s*=')
R_DECL = re.compile(r'(?:pub\s+)?(?:const|static)\s+(\w+)\s*:\s*(\[[^=]+\])\s*=')


def c_elems(dims):
    n = 1
    for d in re.findall(r'\[([^\]]+)\]', dims):
        n *= eval(d, {'__builtins__': {}})
    return n


def r_type(t):
    t = t.strip()
    m = re.fullmatch(r'\[(.+);\s*(\d+)\]', t)
    if not m:
        return t, 1
    inner, n = r_type(m.group(1))
    return inner, n * int(m.group(2))


total = 0
for label, path in FILES:
    if not os.path.exists(path):
        print(f'{label}: {path} missing')
        continue
    src = open(path).read()
    elems = nbytes = 0
    for ty, name, dims in C_DECL.findall(src):
        n = c_elems(dims)
        elems += n
        nbytes += n * SIZES[ty]
    for name, t in R_DECL.findall(src):
        ty, n = r_type(t)
        if ty in SIZES:
            elems += n
            nbytes += n * SIZES[ty]
    total += nbytes
    print(f'{label}: {path}: {elems} parameters, {nbytes} bytes')
x = 'runtime/src/mm/eviction/generated/xgb_policy_generated.rs'
src = open(x).read()
print(f'eviction XGBoost (compiled to code): {x}: {len(re.findall(r"// Tree [0-9]+", src))} trees, '
      f'{len(re.findall(r"if features\[", src))} split comparisons')
m = 'models/test/mnist.onnx'
print(f'MNIST CNN (ONNX, embedded): {m}: {os.path.getsize(m)} bytes')
print(f'parameter tables total (excluding XGBoost code and ONNX): {total} bytes')
