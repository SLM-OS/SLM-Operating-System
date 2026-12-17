# GPU Weights Pool: staging SLM weights for the per-op GPU path

The weights pool is GPU-mapped memory that `slm load` copies a language
model's tensors into, so that single operators can run on the GPU against
them. It serves the **per-op hybrid path** only.

**Status:** implemented on the GA10B cold channel (Jetson), off by default,
and not used in normal operation. The GPU program, which runs language models
on the Jetson today, maps the GGUF in place without a copy
([ADR 0003](../adr/0003-slm-gpu-graph.md),
[`slm-gpu-program.md`](slm-gpu-program.md)). Which path a session takes is in
[`slm-integration.md`](slm-integration.md#forward-paths).

---

## Using it

1. Boot a Jetson; the GPU bring-up attaches the operator library to the cold
   channel.
2. `nvgpu oplib wpool <MB>` creates the pool. It must run before `slm load`,
   because only the load copies tensors. 1536 MB is enough for Qwen2.5-1.5B
   Q4_K_M.
3. `slm load <file>` copies every tensor it can into the pool. A tensor that
   doesn't fit stays on the CPU path; the load still succeeds.
4. `slm gpu ops` shows what the per-op path did with it: for each operator,
   the number of GPU runs, CPU runs by design and CPU runs after an error.
   "Unstaged" means the weight was not in the pool (#1349).

`nvgpu oplib cold` prints the pool's address, size, chunks and bytes used. A
normal `slm launch` builds the GPU program, so it reads nothing from the pool;
`slm gpu ops` then shows no GPU runs for the per-op path.

---

## Why a pool

The first GPU operator, RMSNorm, copies its 3 KB input row through a 64 KB
scratch slot on every call. Other operators read data far larger than a slot:

| Operator | Largest input | Fits a 64 KB slot? |
|---|---|:-:|
| EMBEDDING | `token_embd.weight`, over 100 MB | no |
| Q4K_DOT (each matmul) | a weight matrix, hundreds of KB to several MB | no |
| GQA_ATTN | K and V rows, growing with the sequence length | up to 128 positions for Qwen2.5-1.5B |
| SWIGLU (element-wise) | 8,960 FP16 values, 17.5 KB | yes |

For Qwen2.5-1.5B, a token needs one embedding lookup, 28 attention operations
(one per layer) and 7 matmuls per layer, 196 in all, plus the output head.
The weights have to be at a fixed GPU address instead of being copied per
call. The KV cache was never staged: a longer sequence falls back to the CPU.

---

## How it works

### The pool

`oplib_cold_weights_pool_init()` in `kernel/gpu/oplib_cold.c` allocates the
pool from SLM-OS's page allocator in physically contiguous 64 MB chunks, and
maps them back to back into one GPU address range of the cold channel
(`struct ga10b_vm`). Nothing is reserved at boot. If memory runs out, the pool
gets fewer chunks.

`kernel/gpu/oplib_weights_pool.c` hands out addresses from that range, first
fit, aligned to 256 bytes. It keeps a sorted table of live allocations (at most
4096, for all loaded models); free space is the gaps between them. A tensor
that fits no gap stays on the CPU path.

`slm unload` gives the model's tensors back (#1556), and so does a load that is
refused after staging. Other loaded models keep theirs. The pool itself lasts
until reboot: its pages stay mapped and never return to the page allocator, so
reusing a range needs no GPU TLB invalidate. `nvgpu weights-pool status` prints
`used`, the bytes of the tensors staged now.

### Staging

`slm_runtime_stage_weight()` in `kernel/src/slm_ffi.c` takes the GPU dispatch
lock, allocates a slot, copies the bytes into the chunks with the CPU and
cleans the cache, so the data is in DRAM. It then evicts the GPU L2, which can
still hold lines of whatever the range held before. If the copy or the evict
fails, the slot is given back. While the channel is down it
returns `SLM_GPU_ERR_CHANNEL_DOWN`.

On the Rust side, `populate_gpu_tensor_map()` in
`runtime/src/slm/registry.rs` runs during `slm load`. It stages each tensor
and records the result on the model:

```rust
pub struct GpuTensorRef { pub gpu_va: u64, pub size_bytes: usize }
// LoadedSlm: gpu_tensor_map: BTreeMap<String, GpuTensorRef>
```

The key is the GGUF tensor name, for example `blk.0.attn_q.weight`. A GGUF
with other names misses the map and runs on the CPU.

`slm_runtime_release_weight()` frees a slot under the same lock. A dispatch
holds the lock from submit until it completes or times out, so no dispatch whose
result is used is reading the tensor then. A kernel that outlives its timeout
only reads the pool, which stays mapped, and its output is discarded.
It works while the channel is down, so an unload never leaks. On the Rust side
the model owns its tensors: `Drop` for `LoadedSlm` releases them.

### Dispatch

Two wrappers in `runtime/src/slm/forward.rs` use staged weights:
`embedding_lookup_hybrid()` and `matmul_q4k_rows_hybrid()`. They use the GPU
when all of these hold, and otherwise run the CPU code and record why:

- the session is on the per-op path;
- the tier table allows the operator on the GPU;
- the weight is Q4_K and its row length is a multiple of 256;
- the weight is in `gpu_tensor_map`.

Activations are still copied in and out of scratch slots on every call. That
per-call cost is why the whole-model GPU program replaced this path.

---

## Memory cost

The pool is a second copy: the CPU path keeps reading the original weights, so
a staged model takes about twice its file size (1065 MB for Qwen2.5-1.5B)
for as long as it is loaded.

Mapping the existing pages instead of copying them was listed here as a later
optimisation. The GPU program does that for its own weights; the per-op path
was not changed.

---

## Implementation record

The work was planned as eight steps (#714).

| Step | Scope | Status |
|---|---|---|
| W1 | The pool itself | ✅ first on the kexec path; on the cold channel since #1092 |
| W2 | `slm_runtime_stage_weight` and `gpu_tensor_map` | ✅ |
| W3 | `slm load` stages the tensors | ✅ `populate_gpu_tensor_map()` |
| W4 | EMBEDDING | ✅ `embedding_lookup_hybrid()` |
| W5 | Q4K_DOT | ✅ `matmul_q4k_rows_hybrid()` |
| W6 | GQA_ATTN | ✅ `gqa_decode_hybrid()`, with K and V copied per call |
| W6 | Persistent KV cache in GPU memory | not built on this path; the GPU program has one |
| W7 | SWIGLU | ✅ `swiglu_elementwise_hybrid()` |
| W8 | Q4K_DEQUANT | not built; nothing calls it |

**The kexec path (removed in #1252).** The pool was first allocated by a Linux
helper before kexec, 1.5 GB through nvmap, and published to SLM-OS in the
`weights_pool_*` fields of `struct ga10b_channel_handoff`. The fields remain in
`kernel/gpu/nvidia/ga10b_channel_handoff.h` so the layout stays fixed. The
helper is `scripts/gpu-channel-helper.c` at commit `2d6d4d01`.
`scripts/cma-probe.c`, which checked that Linux could allocate 1.5 GB at once,
is still in the tree.

---

## Tests

- `kernel/tests/test_oplib_weights_pool.c`: the allocator, staging, and real
  `slm load` / `slm unload` over a small test pool in QEMU (#1556)
- `runtime/src/inference/gpu_slm.rs`, `runtime/src/slm/registry.rs`: host
  tests of the Rust side, including a failed staging call
- On hardware: the operator checks in
  [`../jetson-bringup.md`](../jetson-bringup.md#operator-library-on-the-cold-channel-1092)

---

*Last updated: 16 December 2026*
