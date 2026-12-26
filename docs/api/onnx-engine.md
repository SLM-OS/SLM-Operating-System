# ONNX Engine API Reference

The C FFI and the main Rust types of SLM-OS's ONNX model loader and CPU
inference engine. It replaces the former `api/inference.md` and
`api/model-loader.md`. What the engine supports (operators, data types,
limits) is in [`../onnx-support.md`](../onnx-support.md); a walkthrough is in
[`../tutorials/models.md`](../tutorials/models.md).

Language models (GGUF) have a separate loader and FFI (`rust_slm_*`):
[`../design/slm-integration.md`](../design/slm-integration.md).

| Code | Path |
|---|---|
| C declarations | `kernel/include/slm_ffi.h` |
| FFI implementations | `runtime/src/lib.rs` |
| Loader, graph, registry | `runtime/src/loader/` |
| Engine, tensors, kernels, GPU selection | `runtime/src/inference/` |
| Shell `model` and `infer` commands | `kernel/src/shell_sys.c` |
| Lua bindings | `kernel/src/lua_slm.c` ([tutorial table](../tutorials/models.md#step-6-the-same-from-lua)) |

---

## C FFI

Unless a function says otherwise, it returns 0 or a non-negative value on
success and -1 on error. Models are named by their registry index (slot).

### Loading and the registry

| Function | Behavior |
|---|---|
| `int rust_model_loader_init(void)` | Initialise the registry. Called once at boot. |
| `int rust_model_load(const char *name, const uint8_t *data, size_t data_len)` | Parse an ONNX buffer, copy its weights into the weight pool, register it. Returns the slot, -2 if the model keeps weights in a separate file (not supported), or -1. The caller keeps `data`. A full registry (8 models) evicts the least recently used unpinned model first. |
| `void rust_model_load_failure(const uint8_t *data, size_t data_len, char *text, size_t text_len)` | After a failed load or swap of `data`: write the reason into `text`, for example `weights take 3.1 MB, the limit is 2 MB per model`. It checks `data` again and keeps no state, so two loads at a time can't mix up their reasons. `MODEL_LOAD_FAILURE_LEN` bytes hold every text. |
| `int rust_model_load_builtin_mnist(void)` | Load the MNIST model embedded in the kernel. Returns the slot. |
| `int rust_model_unload(uint32_t index)` | Free a slot. |
| `int rust_model_swap(uint32_t index, const char *name, const uint8_t *data, size_t data_len)` | Replace the graph and weights at a slot with a new ONNX payload; inferences already running keep the old graph, weights and workspace until they finish. 0; -1 bad argument; -2 empty slot; -3 the slot's backend cannot swap; -4 parse, allocation or shape failure; -5 the new model keeps weights in a separate file. Shell: `model swap <name\|idx> <path>`. |
| `int rust_model_pin(uint32_t index)` / `rust_model_unpin` | Exclude a model from LRU eviction, or allow it again. |
| `int rust_model_share_weights(uint32_t index)` | Take a reference on the model's weight block. |
| `int rust_model_get_info(uint32_t index, RustModelInfo *info)` | Fill `info` (below). |
| `uint32_t rust_model_count(void)` | Number of loaded models. |
| `int rust_model_find(const char *name)` | Slot of a model by the name it was loaded under (at most 127 characters; a load or swap under a longer one is refused), or -1. |
| `rust_model_load_id`, `rust_model_load_builtin_mnist_id`, `rust_model_find_id` | The same as the functions without `_id`, with a last argument `uint64_t *load_id` that gets the model's `RustModelInfo.load_id` in the same step. |
| `int rust_model_set_gpu_dispatch(uint32_t index, uint8_t enabled)` | The per-model GPU switch (`model use-gpu`); on at load. |
| `int rust_model_expected_input_floats(uint32_t index)` | FP32 elements the model's input takes (784 for MNIST); -1 for a bad slot. Used by `model infer-file` to refuse wrong-size files. |

```c
typedef struct {
    uint8_t  name[128];     /* RUST_MODEL_NAME_LEN */
    uint8_t  format;        /* 0=GGUF, 1=ONNX, 2=Raw */
    uint8_t  _pad[3];
    uint64_t param_count;
    uint64_t weight_size;
    uint64_t workspace_size;
    uint64_t load_id;       /* this load or swap and no other; never 0 */
    uint32_t node_count;
    uint32_t input_count;
    uint32_t output_count;
    uint8_t  pinned;        /* 1 if pinned, 0 if evictable */
    uint8_t  _pad2[3];
    uint32_t use_count;     /* inference calls */
    uint32_t last_used_ms;  /* ms since boot of the last access */
} RustModelInfo;
```

### Inference

| Function | Behavior |
|---|---|
| `int rust_infer(uint32_t model_index, const float *input_data, size_t input_len, float *output_buf, size_t output_len)` | Run one inference. Returns the number of output floats; -1 for a null buffer, -2 for any engine error. Takes the MNIST GPU pipeline when the [GPU conditions](../onnx-support.md#gpu-path-jetson) hold. |
| `int rust_infer_buf_and_print(uint32_t model_index, const float *input, size_t input_floats)` | Run and print the outputs and the predicted class (`model infer-file`). Returns the class; -1 model not loaded, -2 null input, -3 engine error. The printed values are misformatted for values outside [0, 1) ([#1475](https://github.com/SLM-OS/SLM-Operating-System/issues/1475)). |
| `int rust_infer_and_print(uint32_t model_index)` | The same with an all-zero input (`model infer`). Returns 0; -1 model not loaded, -3 engine error or no outputs. |
| `int rust_infer_classify(uint32_t model_index)` | All-zero input; returns the argmax class. For kernel code that cannot use floating point. |
| `int rust_infer_bench(uint32_t model_index, uint32_t iterations)` | Timed loop, printed (`model bench`). |
| `int rust_infer_stats(RustInferStats *stats)` | Counters since boot (`model stats`): `total_inferences`, `total_time_ns`, `min_time_ns`, `max_time_ns`, `last_time_ns`, `errors`, all `uint64_t`. |

### Batching, profiling, stress

| Function | Shell |
|---|---|
| `rust_infer_batch_set_mode`, `_get_mode`, `_set_config(batch_size, timeout_us)`, `_status(RustBatchStatus *)` | `infer batch <on\|off\|config <size 1..32> <timeout_us 100..100000>\|status>` |
| `rust_infer_profile_enable`, `_reset`, `_snapshot(RustOpProfileEntry *, max)` | `model profile <on\|off\|reset\|show>` |
| `rust_infer_stress_run(n_workers, iters_per_worker, RustStressResult *)` | `bench infer-stress <N 1..32> [iters]`; one run at a time, a second caller gets -3 |

Batched inference runs on the CPU only; the MNIST GPU pipeline takes one
sample.

### Self-tests and GPU status

`rust_model_loader_test`, `rust_model_swap_test`, `rust_inference_test` and
`rust_batch_inference_test` run in the test kernel (`make test`) and return the
number of failures. `rust_gpu_print_status` prints the GPU state (`model gpu`);
`rust_gpu_compute_test` is a GPU smoke test.

---

## Rust types

### Graph (`runtime/src/loader/graph.rs`)

```rust
pub struct OperatorGraph {
    pub nodes: [GraphNode; MAX_GRAPH_NODES],
    pub node_count: usize,
    pub input_shapes: [TensorShape; MAX_GRAPH_IO],
    pub input_names: [TensorName; MAX_GRAPH_IO],
    pub input_count: usize,
    pub output_shapes: [TensorShape; MAX_GRAPH_IO],
    pub output_names: [TensorName; MAX_GRAPH_IO],
    pub output_count: usize,
}

pub struct GraphNode {
    pub op_type: OpType,
    pub name: TensorName,
    pub attrs: NodeAttrs,          // Conv / MaxPool attributes; EMPTY otherwise
    pub inputs: [TensorName; MAX_NODE_INPUTS],
    pub input_count: u8,
    pub outputs: [TensorName; MAX_NODE_OUTPUTS],
    pub output_count: u8,
}
```

`OpType` lists the operators in [`../onnx-support.md`](../onnx-support.md#supported-operators)
plus `Unknown`. Weights are described by a `WeightTable` of up to 16
`WeightEntry`s (`MAX_WEIGHT_ENTRIES`), each a name, offset and size in the
model's weight block, and shape (which carries the element type).

| Constant | Value |
|---|---|
| `MAX_MODELS` (registry) | 8 |
| `MODEL_NAME_LEN` (with the NUL) | 128 |
| `MAX_GRAPH_NODES` | 12 |
| `MAX_NODE_INPUTS` / `MAX_NODE_OUTPUTS` | 4 / 2 |
| `MAX_GRAPH_IO` | 4 |
| `MAX_WEIGHT_ENTRIES` | 16 |
| `TENSOR_NAME_LEN` | 40 |
| `MAX_DIMS` | 8 |

### Registry (`runtime/src/loader/registry.rs`)

`load_model(name, data) -> Result<usize, LoadError>`, `unload_model`,
`swap_model`, `pin_model` / `unpin_model` (`bool`), `get_info`,
`find_by_name`, `count`. The registry lock (`loader::registry`) is a yielding
lock: it is held while graphs and weight tables are copied and model memory is
freed, so it is for task context only.

```rust
pub enum LoadError {
    AllocFailed,          // pool or PMM exhausted
    AllocStaleHandle,     // handle freed and reused under the loader
    AllocInvalidHandle,   // handle no longer names a live block
    AllocInternal,        // allocator precondition violated
    InvalidFormat,
    ModelTooLarge,        // registry full and every model pinned
    CorruptedData,        // e.g. an initializer whose shape and data disagree
    ExternalData,         // the model keeps weights in a separate file
    WeightsTooLarge { bytes: usize },           // over 2 MB (#1790)
    WeightType { op: OpType, integer: bool },   // not FP32/FP16 in arithmetic (#1790)
    InvalidIndex,         // slot not active
    SwapNotSupported,     // the slot's backend cannot hot-swap
    InUse,                // a GPU program still maps the memory
}
```

`LoadError` is shared with the GGUF loader (`runtime/src/loader/error.rs`). Its
`Display` text is the reason that the shell and Lua show.

### Engine (`runtime/src/inference/engine.rs`)

```rust
pub unsafe fn run_inference(model_index: usize, input: *const f32, input_len: usize,
                            output: *mut f32, output_len: usize) -> Result<usize, EngineError>;
pub unsafe fn run_inference_batched(model_index: usize, batch_size: usize, input: *const f32,
                                    input_len: usize, output: *mut f32, output_len: usize)
                                    -> Result<usize, EngineError>;
```

`run_inference` takes the engine lock (yielding, held for the whole
inference), loads the model's graph, weight table and memory into the one
static `InferenceEngine`, tries the MNIST GPU pipeline when it applies, else
walks the graph on the CPU, and records the statistics. The input and output
pointers must be valid for `input_len` / `output_len` floats for the whole call.
Intermediate tensors come from a `BumpAllocator` over the model's workspace
block, reset per inference; the engine binds up to 32 tensor names.

```rust
pub enum EngineError {
    ModelNotFound,
    WorkspaceExhausted,  // bump allocator out of space
    UnsupportedOp,       // operator or attribute the CPU kernels cannot do
    ShapeMismatch,
    ShapeOverflow,       // dimensions overflow usize: a malformed model
    InvalidInput,
    WeightNotFound,
    InternalError,
}
```

### Tensor (`runtime/src/inference/tensor.rs`)

```rust
pub struct Tensor {
    pub data: *const f32,
    pub shape: [u32; MAX_DIMS],
    pub ndim: u8,
    pub elem_type: TensorElemType,   // Float32, Float16, Int8, Int64
    pub quant: QuantParams,          // scale, zero_point (INT8)
}
```

A non-owning view into weight or workspace memory. Constructors: `new` (FP32),
`new_fp16`, `new_int8(data, shape, scale, zero_point)`, `new_int64` (Reshape
targets). The loader converts FP16 ONNX weights to FP32, so the graph walk
computes on FP32.

### CPU kernels (`runtime/src/inference/ops.rs`)

`conv2d`, `maxpool2d`, `reshape`, `relu`, `add`, `matmul`, `gemm`,
`softmax`, plus `layer_norm`, `rms_norm`, `gelu` and `quantize_fp32_to_int8`,
which the ONNX graph walk does not call. NEON on ARM64, SSE on x86-64, with
scalar fallbacks.

### GPU selection (`runtime/src/inference/gpu.rs`)

- `select_backend(op, input_elements, caps)` picks `Backend::Gpu` for MatMul,
  Gemm and Conv with at least 256 input elements when the GPU has compute,
  else `Backend::Cpu`. The per-op GPU matmul it leads to
  (`gpu_execute_matmul`) is a stub returning `GpuError::NotReady`, so the CPU
  kernel runs.
- `run_mnist_gpu_fastpath` runs the whole MNIST graph as the GPU pipeline
  uploaded at boot on a UEFI-direct Jetson. Errors come back as
  `GpuError::DispatchFailed(rc)` and the engine falls back to the CPU.
- `GpuError`: `NotAvailable`, `NotReady`, `OutOfMemory`, `SyncFailed`,
  `DispatchFailed(i32)`.

---

## Shell

`help model` documents the `model` command; it omits `model swap <name|idx>
<path>`, `model profile <on|off|reset|show>`, and the `preload-wait`, `meta`
and `launch` verbs (not covered here)
([#1474](https://github.com/SLM-OS/SLM-Operating-System/issues/1474)).

| Command | FFI |
|---|---|
| `model load <path\|mnist>` | `rust_model_load` / `rust_model_load_builtin_mnist` |
| `model list`, `model info <name\|idx>` | `rust_model_get_info` |
| `model unload`, `pin`, `unpin`, `swap` | as named |
| `model preload <name\|path>`, `model preload-status` | load a model in a background task; the boot does this for each name in `/mnt/files/preload.conf` |
| `model infer <name\|idx>` | `rust_infer_and_print` |
| `model infer-file <name\|idx> <path>` | `rust_model_expected_input_floats`, `rust_infer_buf_and_print` |
| `model use-gpu <name\|idx> <on\|off>` | `rust_model_set_gpu_dispatch` |
| `model bench <name\|idx> [iters]`, `model stats` | `rust_infer_bench`, `rust_infer_stats` |
| `model pools` | pool statistics ([`../model-memory.md`](../model-memory.md)) |
| `model gpu`, `model engines`, `model profile` | GPU status, engines, profiler |

*Last updated: 23 December 2026*
