# ONNX Model Support

What subset of ONNX SLM-OS loads and runs, its limits, and how the CPU engine
and the Jetson GPU path handle it. This is the reference page; the
walkthrough is [`tutorials/models.md`](tutorials/models.md) and the Rust and C
API is [`api/onnx-engine.md`](api/onnx-engine.md).

ONNX is the format of SLM-OS's small vision models (the MNIST classifier, the
camera demo). Language models are GGUF files with their own loader and the
`slm` command: [`tutorials/slm-models.md`](tutorials/slm-models.md).

---

## Overview

The loader (`runtime/src/loader/`) parses the ONNX protobuf with a
hand-written wire-format reader, builds a fixed-size operator graph, copies the
weights into the model weight pool ([`model-memory.md`](model-memory.md)) and
registers the model. The engine (`runtime/src/inference/engine.rs`) walks the
graph in order on the CPU (NEON on ARM64), with intermediate tensors in a bump
allocator over the model's workspace-pool block. On the Jetson, the MNIST model
can instead run as one GPU pipeline (see [GPU path](#gpu-path-jetson)).

Everything is `no_std` Rust with fixed-size arrays and no heap containers in
the graph, which is why the limits below are small.

---

## Supported operators

| Operator | Engine | Notes |
|---|---|---|
| MatMul | runs | M x K by K x N. On a GPU-capable boot the engine tries a per-op GPU matmul first for 256 or more input elements; that path is a stub today and falls back to the CPU (see [GPU path](#gpu-path-jetson)). |
| Gemm | runs | Y = A x B + C. |
| Add | runs | NumPy / ONNX broadcasting by shape (see [Add broadcasting](#add-broadcasting)). |
| Relu | runs | |
| Softmax | runs | Along the last axis. |
| Reshape | runs | Target shape from an int64 initializer (see [Reshape targets](#reshape-targets)). |
| Flatten | runs | To `[first dimension, rest]`. A first dimension of 0 is refused (see [Reshape targets](#reshape-targets)). |
| Conv | runs | 2-D, NCHW. `strides`, `pads`, `auto_pad` honoured (see [Conv / MaxPool attributes](#conv--maxpool-attributes)). |
| MaxPool | runs | 2-D. `kernel_shape` and `strides` honoured; a node with neither runs as 2x2 / stride 2. |
| Shape, Constant, Cast, Unsqueeze | skipped | No work at run time; their values must already be in the weight table. |
| `LayerNorm` (that literal name; ONNX's `LayerNormalization` is `Unknown`), Transpose, Gather, Concat | parsed, not executed | Load succeeds; inference fails with `UnsupportedOp` when the engine reaches the node. |
| anything else | parsed as `Unknown` | Load succeeds; inference fails with `UnsupportedOp`. |

### Conv / MaxPool attributes

The parser reads `kernel_shape`, `strides`, `pads`, `auto_pad`, `dilations`,
`group` and `ceil_mode` from each node (`NodeAttrs`,
`runtime/src/loader/graph.rs`), and the engine applies them:

- Conv: `strides`, explicit `pads`, and `auto_pad` = `NOTSET`, `VALID`,
  `SAME_UPPER` or `SAME_LOWER`. SAME padding is resolved per the ONNX rule
  (`resolve_pads`).
- MaxPool: `kernel_shape` and `strides`. With `kernel_shape`, `strides`
  defaults to 1 when absent, as in the ONNX spec; a node with neither runs as
  2x2 / stride 2, and `strides` without `kernel_shape` is refused. Padding (explicit or `SAME_*`) is accepted only when it
  resolves to zero.

A malformed `AttributeProto` on any node fails the load (`CorruptedData`);
attributes the engine does not use are otherwise ignored. The CPU kernels
cannot do asymmetric padding, dilation, grouped convolution, pooling pads or
`ceil_mode`; a node that needs one fails with `UnsupportedOp` instead of running
with default geometry.

Until #1086 these attributes were ignored (stride 1, pad 0, every pool 2x2 /
stride 2). The ONNX-zoo MNIST model still produced a 16x4x4 tensor for its
MatMul, so its logits were silently wrong.

Conv fails with `ShapeMismatch` when the weight's channel count differs from the
input's, or the bias has fewer values than there are output channels (#1098). A
weight with extra channels used to run, but every filter after the first was read
from the wrong place. Extra bias values are ignored.

### Add broadcasting

`Add` broadcasts like NumPy / ONNX: same shape, a scalar, a trailing-axis bias,
or any shape whose dimensions each equal the other tensor's or are 1 (a Conv
bias `[C, 1, 1]` on `[N, C, H, W]` is added per channel). The broadcast is
one-way in either direction (the smaller operand into the larger); a two-way
broadcast such as `[3, 1] + [1, 4]` is rejected, and so are shapes that do not
broadcast, including an equal element count in another shape (`[2, 3] + [3,
2]`). Before #1086 the smaller tensor was repeated by flat index.

### Reshape targets

The target follows the ONNX rules: `0` copies the input's dimension at the same
place, and one `-1` is inferred. The `allowzero` attribute is ignored. The
inference fails when the target is not INT64 (`ShapeMismatch`), or has another
negative value or a dimension or product that is too large (`ShapeOverflow`)
(#1727).

The engine is more lenient than ONNX, which requires the target to hold exactly
the input's elements. It flattens to `[first dimension, rest]` instead of
failing when:

- the target holds another element count,
- its `-1` does not divide evenly,
- it has no dimensions or more than 8, or
- it is not bound (no second input, or no data the parser can read).

The first two let a model whose target was written for one batch size run with
another. Two more targets that ONNX forbids are accepted: a `0` beyond the
input's dimensions counts as 1, and of several `-1` the last is inferred and the
others count as 1.

The engine counts no elements in a tensor without dimensions, so a scalar
reshaped or flattened gives a tensor without elements, not one value as in ONNX.
Flatten refuses a tensor whose first dimension is 0 (`ShapeMismatch`). Before
#1727 a scalar reshaped to `[-1, 5]` became `[0, 5]`, and Flatten divided by that
0 and halted the kernel. MatMul, Gemm, MaxPool and Conv refuse an input that has
fewer elements than the dimensions they use (`ShapeMismatch`).

---

## Data types

| ONNX type | Enum | Handling |
|---|---|---|
| FLOAT (FP32) | 1 | Weights and activations. |
| FLOAT16 (FP16) | 10 | Initializers converted to FP32 at load (`prepare_onnx_payload`, `runtime/src/loader/registry.rs`). |
| INT64 | 7 | Shape tensors (Reshape targets); `int64_data` is decoded from varints at load. |
| INT32 | 6 | Recognised by the parser; not used by the ONNX operators. |
| INT8, UINT8 | 3, 2 | Recognised by the parser and checked, but not handed to the engine, which reads weights as FP32. The same goes for a type not in this table, whose size is not checked. A node that only passes such a tensor on (Reshape, Flatten) fails with `WeightNotFound`. |

**Integer weights in arithmetic are not supported**
([#1790](https://github.com/SLM-OS/SLM-Operating-System/issues/1790)). MatMul,
Gemm, Conv, Add, Relu, Softmax and MaxPool compute in FP32. A model in which one
of them uses a weight that is not FP32 or FP16, directly or through Reshape and
Flatten nodes, is refused at load (`WeightType`), and the message names the
operator: `integer weights in MatMul are not supported, only FP32/FP16`. (For a
type the parser does not know it starts `weights of this type in`.) Before #1726
INT32 and INT64 weights were taken for FP32 values and gave a wrong result, and
the other types failed at inference. Reshape targets stay INT64, and an integer
tensor that no arithmetic operator uses does no harm.

Weights may be stored as `raw_data` (field 9) or as typed `float_data` /
`int64_data`; if a file fills both, the typed data is used. Before #1726
`raw_data` was read from the wrong field, so a node that used such a weight
failed with `WeightNotFound`, and a Reshape target in `raw_data` was ignored.
Inputs and outputs are FP32.

**External data is not supported.** Exporters can keep weights in a second file
next to the `.onnx` file (`external_data`, field 13, with `data_location`, field
14, set to `EXTERNAL`). Such a model is refused at load (`ExternalData`): `its
weights are in a separate file, which is not supported`. The `onnx` Python
package puts the weights back into the model file:
`onnx.save(onnx.load("in.onnx"), "out.onnx")`.

**Where the reason of a refusal shows.** `model load` and `model swap` print
`failed to load <name> (<reason>)`, `model preload-status` prints it under the
slot, and `slm.model_load` and `slm.model_swap` return it as a second value.
All use `rust_model_load_failure` ([`api/onnx-engine.md`](api/onnx-engine.md)).

**Shapes are checked at load** (#1700). The model is refused (`CorruptedData`;
the shell prints `model load: failed to load <name> (parse error)`) when an
initializer's data is not exactly its element count times its element size,
when it has more than 8 dimensions or one that is negative or over 2^32 - 1, or
when a graph input or output has a dimension or an element count over 2^32 - 1.
An initializer for which the parser finds no data does not fail the load; a
node that uses it fails with `WeightNotFound` (a Reshape target excepted, see
[Reshape targets](#reshape-targets)). A zero or negative dimension of
a graph input or output counts as 1.

---

## Limits

| Constraint | Value | Where |
|---|---|---|
| Graph nodes | 16 parsed, **12 in the graph** (the effective limit); see the warning below | `MAX_NODES` (`onnx_parser.rs`), `MAX_GRAPH_NODES` (`graph.rs`) |
| Initializers (weight tensors) | 16 | `MAX_INITIALIZERS` |
| Inputs per node | 3 parsed, 4 in the graph | `MAX_NODE_INPUTS_PARSE`, `MAX_NODE_INPUTS` |
| Outputs per node | 2 | |
| Graph inputs / outputs | 4 | `MAX_IO`, `MAX_GRAPH_IO` |
| Tensor and node name length | 40 bytes, truncated beyond | `NAME_LEN`, `TENSOR_NAME_LEN` |
| Tensor dimensions | 8 | `MAX_DIMS` |
| Shapes | static only | dynamic dimensions are not supported |
| Loaded ONNX models | 8 | `MAX_MODELS` (`loader/registry.rs`); a full registry evicts the least recently used unpinned model, and `ModelTooLarge` means every slot is pinned |
| Weights per model | **2 MB**, one weight-pool block | `alloc_weights` returns one block whatever the request ([`model-memory.md`](model-memory.md)) |
| Workspace per model | one 2 MB workspace-pool block | sized at 25 % of the weights, at least 64 KB, within that block |

**A model with more than 2 MB of weights is refused at load** (`WeightsTooLarge`),
with a message such as `weights take 3.1 MB, the limit is 2 MB per model` (the
size is rounded up). What counts is the size in the block: FP16 weights at
their FP32 size, twice that in the file, and not the tensors that are never
copied (INT8, UINT8 and unknown types). Exactly 2 MB loads. Before #1726 the
weights were written past the end of the block
([#1395](https://github.com/SLM-OS/SLM-Operating-System/issues/1395)). Support
for more than one block is
[#1790](https://github.com/SLM-OS/SLM-Operating-System/issues/1790). MNIST needs
24 KB.

**A model over the node or initializer limit loads truncated, with no error.**
The parser skips nodes past 16 and initializers past 16, and the graph keeps
the first 12 nodes
([#1478](https://github.com/SLM-OS/SLM-Operating-System/issues/1478), open).
What inference then does depends on what was dropped; count the nodes and
initializers of a model (for example with the `onnx` Python package) before
loading it.

---

## Parsing

**Wire format** (`runtime/src/loader/protobuf.rs`): varint, fixed32, fixed64
and length-delimited fields, read from a borrowed `&[u8]` with no allocation.
A `ProtoIter` yields fields that point into the original buffer.

**Schema** (`runtime/src/loader/onnx_parser.rs`): hard-coded field numbers from
`onnx.proto3`, so no protobuf code generator is needed: `ModelProto.graph` (7);
`GraphProto.node` (1), `initializer` (5), `input` (11), `output` (12);
`NodeProto.input` (1), `output` (2), `op_type` (4), `attribute` (5);
`TensorProto.dims` (1), `data_type` (2), `float_data` (4), `int64_data` (7),
`raw_data` (9), `external_data` (13) and `data_location` (14).

**Graph** (`build_graph`): each node gets an `OpType` and its `NodeAttrs`;
graph inputs that are initializers are dropped (ONNX lists initializers as
inputs); names go into fixed 40-byte buffers; nodes keep the file's
topological order.

---

## The MNIST test model

`models/test/mnist.onnx` is the ONNX Model Zoo MNIST-12 classifier, embedded in
the kernel image (`include_bytes!` in `runtime/src/lib.rs`), so
`model load mnist` loads it with no file. At boot, `/mnt/files/preload.conf`
lists the models to preload, one name per line; the first boot creates it
containing `mnist`, so MNIST is usually already in slot 0 (`model
preload-status` shows it).

| Property | Value |
|---|---|
| File | 26,143 bytes, sha256 `5c688690f8bacf667d4c2074af5ad0646ca328d7ab03eccf944a65b320171bdd` |
| Task | 28x28 grayscale digit, input `[1, 1, 28, 28]` FP32 (784 values, 3,136 bytes) → 10 logits |
| Graph | 12 nodes: Conv, Add, Relu, MaxPool, Conv, Add, Relu, MaxPool, Reshape, Reshape, MatMul, Add |
| Weights | 8 initializers, 5,998 values, 24,008 bytes (`model info`: 5,994 FP32 weights plus 4 int64 shape values) |
| Output | raw logits; there is no Softmax node |

```
Input [1,1,28,28]
  Conv 8x5x5 (SAME_UPPER) + bias → Relu → MaxPool 2x2 / 2      → [1,8,14,14]
  Conv 16x5x5 (SAME_UPPER) + bias → Relu → MaxPool 3x3 / 3     → [1,16,4,4]
  Reshape → [1,256] → MatMul 256x10 + bias
Output [1,10] (logits)
```

---

## Accuracy

- **CPU engine against ONNX Runtime:** `mnist_cpu_logits_match_onnxruntime`
  (host, `make runtime-test`) and the in-kernel `mnist: CPU logits match
  onnxruntime (#1086)` test (`make test`) run two asymmetric inputs and require
  every logit within 5e-3 of onnxruntime 1.24's output.
- **GPU pipeline:** no test or recorded run compares its logits with ONNX
  Runtime; no accuracy figure is claimed for it.

## Speed

ONNX Runtime runs MNIST 12 to 26 times faster than SLM-OS's CPU engine with
one thread, and 23 to 52 times faster with its default thread count, on the
same board. The figures and conditions are in
[`results.md`](results.md#other-models-the-cpu-path-and-the-pi-5).

---

## GPU path (Jetson)

On a UEFI-direct Jetson boot, SLM-OS powers the GA10B GPU up and uploads an
8-op MNIST pipeline to its own GPU channel (#1088). `model infer-file` and
`rust_infer` then run the whole MNIST forward pass as that one pipeline
(`run_mnist_gpu_fastpath`, `runtime/src/inference/gpu.rs`) when **all** of
these hold:

1. the master flag is on: `gpu use inference on` (off at boot);
2. the model's own flag is on: `model use-gpu <name|idx> on` (on at load);
3. the model is `mnist` and the input is exactly 784 FP32 values;
4. the GPU channel with the MNIST pipeline is up.

Otherwise, or if the dispatch fails, the CPU engine runs. Other models never
use the GPU. The engine asks `select_backend` only for MatMul: with 256 or more
input elements on a GPU-capable boot it tries the per-op GPU matmul
(`gpu_execute_matmul`), a stub that returns an error, and then runs the CPU
kernel. Gemm and Conv always go straight to the CPU kernels.
`gpu use status` shows the master flag; `model gpu` the GPU state.

---

## Source files

| File | Purpose |
|---|---|
| `runtime/src/loader/protobuf.rs` | Protobuf wire-format reader |
| `runtime/src/loader/onnx_parser.rs` | ONNX schema parser |
| `runtime/src/loader/graph.rs` | `OpType`, `NodeAttrs`, `OperatorGraph`, `GraphNode`, limits |
| `runtime/src/loader/registry.rs` | Model registry: load, unload, swap, pin, LRU |
| `runtime/src/loader/error.rs` | `LoadError` (shared with the GGUF loader) |
| `runtime/src/inference/engine.rs` | Engine: graph walk, workspace, `run_inference` |
| `runtime/src/inference/ops.rs` | CPU operator kernels |
| `runtime/src/inference/gpu.rs` | Backend selection, MNIST GPU fastpath, per-op GPU stub |
| `kernel/include/slm_ffi.h` | C declarations of the FFI |
| `kernel/src/shell_sys.c` | The `model` shell command |

*Last updated: 23 December 2026*
