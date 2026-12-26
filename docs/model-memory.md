# Model Memory Management

The two memory pools that hold ONNX model weights and inference workspaces
(`runtime/src/mm/model_mem.rs`), and what does not use them.

---

## What uses the pools

| Memory | Where it lives |
|---|---|
| ONNX model weights | **weight pool**, one 2 MB block per model |
| ONNX inference workspace (intermediate tensors) | **workspace pool**, one 2 MB block per model |
| GGUF language-model files | **not the pools**. `slm load` of a VFS file: one contiguous PMM run, copied (`load_slm`, `runtime/src/slm/registry.rs`). `slm xload`: the stream buffer, virtually contiguous and possibly built from scattered 2 MB blocks (`kbuf_alloc`), adopted without a copy. `/boot/models`: the pages the EFI stub reserved at boot ([ADR 0002](adr/0002-uefi-model-delivery.md)) |
| Language-model KV cache and forward scratch | the Rust heap (`RUST_HEAP_MB`) |
| GPU program arena (Jetson) | GPU memory set up by the GPU program |

Some older text (including [`results.md`](results.md) and
[`design/slm-integration.md`](design/slm-integration.md)) says GGUF weights
use the weight pool and gives the Pi 5's 512 MB pool as the reason Qwen does not
run there; the code does not do that
([#1473](https://github.com/SLM-OS/SLM-Operating-System/issues/1473)).

## Layout and sizes

Each pool is a run of 2 MB blocks (`BLOCK_SIZE`), aligned to 2 MB so a block
maps with one ARM64 level-2 entry. `model_mem_init(weight_mb, workspace_mb)`
makes **two separate PMM allocations**, `weight_mb * 256` and
`workspace_mb * 256` pages, so each pool must fit one power-of-two buddy block
on its own. If the second allocation fails the first is freed.

Sizes come from `MODEL_MEM_WEIGHT_MB` / `MODEL_MEM_WORKSPACE_MB` in
`kernel/include/config.h`:

| Platform | Weight pool | Workspace pool |
|---|---|---|
| Jetson Orin Nano | 1024 MB, 512 blocks | 256 MB, 128 blocks |
| Pi 5 | 512 MB, 256 blocks | 256 MB, 128 blocks |
| QEMU virt, x86-64, host tests | 256 MB, 128 blocks | 128 MB, 64 blocks |

Both values must be even (`_Static_assert`) and at most 1024 MB: the PMM's
largest block and `MAX_BLOCKS_PER_POOL` (512) set that ceiling (#578). A value
past 512 blocks returns `AllocError::Oversized` instead of a smaller pool.
QEMU guests have 1 GB of RAM, enough for both pools plus the kernel.
`kernel/tests/test_model_mem_smoke.c` fails if the pools come up empty.

`model pools` shows the state. QEMU, this checkout, with MNIST loaded:

```
slmos> model pools
Model Memory Pools:

  Weight Pool (read-only model parameters):
    Block size:      2048 KB
    Total blocks:    128
    Free blocks:     127
    Allocated:       1
    Shared:          0
    Peak usage:      1

  Workspace Pool (inference scratch space):
    Block size:      2048 KB
    Total blocks:    64
    Free blocks:     63
    ...
  Total: 192 blocks (384 MB), 190 free (380 MB)
```

---

## API

```rust
pub fn model_mem_init(weight_mb: usize, workspace_mb: usize) -> Result<(), AllocError>;

pub fn alloc_weights(_size: usize) -> Result<ModelHandle, AllocError>;
pub fn alloc_workspace(_size: usize) -> Result<ModelHandle, AllocError>;
pub fn free(handle: ModelHandle) -> Result<(), AllocError>;   // drops one reference

pub fn share(handle: ModelHandle) -> Result<ModelHandle, AllocError>;  // +1 reference
pub fn unshare(handle: ModelHandle) -> Result<(), AllocError>;

pub fn get_ptr(handle: ModelHandle) -> Option<*mut u8>;
pub fn get_size(handle: ModelHandle) -> Option<usize>;

pub fn weight_pool_stats() -> PoolStats;
pub fn workspace_pool_stats() -> PoolStats;

pub fn gpu_map(handle: ModelHandle) -> Result<u64, GpuError>;   // clean caches, return the address
pub fn gpu_unmap(handle: ModelHandle) -> Result<(), GpuError>;  // invalidate caches
```

**`alloc_weights` and `alloc_workspace` ignore the size** and always return
one 2 MB block. The ONNX loader copies all of a model's initializers into its
block, so **an ONNX model can have at most 2 MB of weights**, FP16 weights
counted at their FP32 size. The loader refuses a larger one before it allocates
anything (`WeightsTooLarge`, [`onnx-support.md`](onnx-support.md#limits)). More
than one block per model is
[#1790](https://github.com/SLM-OS/SLM-Operating-System/issues/1790).

A block is freed when its last reference goes: `free` on a shared block only
drops the count.

**Blocks in use are pinned** (#1694). A `BlockPin` holds a reference and keeps
the block from being evicted until it is dropped. An ONNX inference pins the
weights and the workspace it starts with (`registry::ModelLease`), so a
`model swap`, `model unload` or eviction meanwhile leaves them in place. After a
swap or unload both are freed when the inference ends. A load or swap pins the
weights block while it fills it, and a `kill` of its task waits until it is done
(`kernel_ffi::kill_deferred`, 20 s at most; a task stopped by force after that
leaves the block allocated and pinned until a reboot, as in the first limit
below). Two limits:

- A task killed during its inference never drops its pins, so those two blocks
  (4 MB) stay allocated until a reboot. It is one pair at most: the engine lock
  is not released either, and later inferences wait for it
  ([#1500](https://github.com/SLM-OS/SLM-Operating-System/issues/1500), open).
- An idle model is not pinned. A full pool can evict its blocks, also after
  `model pin`, and its next inference fails
  ([#1763](https://github.com/SLM-OS/SLM-Operating-System/issues/1763), open).
- `model_mem_reinit` gives the pools a new size, for the eviction replay and
  the weight pager. It returns `InUse` and changes nothing while a block of
  either pool is allocated, pinned or not; its C entry point and the replay
  also refuse while an ONNX model is loaded
  ([#1868](https://github.com/SLM-OS/SLM-Operating-System/issues/1868)). The
  blocks a killed inference left pinned (#1500) keep it refused until a
  reboot. A size no pool can have is refused with the pools left alone. If two
  resizes allocate their pages at the same time, the first to publish its
  pools wins, and the other returns `InUse` with those in place.
- A slot's generation goes up at each free and at each `model_mem_reinit`,
  and never restarts. It has 32 bits, so a stale handle validates again only
  after 2^32 reuses of its slot (256 before
  [#1524](https://github.com/SLM-OS/SLM-Operating-System/issues/1524)).

```rust
pub struct ModelHandle {       // opaque, 8 bytes
    block_index: u16,
    pool_id: u8,               // 0 = weight, 1 = workspace
    _reserved: u8,
    generation: u32,           // a stale handle gets StaleHandle
}

pub struct PoolStats {
    pub total_blocks: usize,
    pub free_blocks: usize,
    pub allocated_blocks: usize,
    pub shared_blocks: usize,
    pub peak_usage: usize,
    pub evictions_total: u64,  // blocks evicted to satisfy a request
}

pub enum AllocError {
    OutOfMemory,      // pool exhausted (after eviction, if enabled)
    InvalidHandle,
    StaleHandle,      // generation mismatch: use after free
    AlignmentError,   // pool size not a multiple of 2 MB
    NotInitialized,
    PmmFailed,        // the PMM could not supply the pool
    Oversized,        // pool larger than MAX_BLOCKS_PER_POOL blocks
    InUse,            // reinit: a block is still allocated; init: the pools exist
}
```

`gpu_map` cleans the block from the CPU caches, marks it GPU-mapped for the
eviction policies and returns its physical address (the kernel is
identity-mapped); `gpu_unmap` invalidates so the CPU sees GPU writes, and
clears the mark.

## Eviction

When a pool is full, `alloc_with_eviction` asks the active eviction policy for
a victim among the unpinned blocks with a single reference and retries. The policy
runs with the pool lock dropped; the victim is re-checked under the lock and,
if it changed meanwhile, the policy is asked again, up to 4 times
(`MAX_STALE_VICTIMS`). That needs the eviction framework, which every build
has unless made with `DISABLE_EVICTION=ON`; without it a full pool returns
`OutOfMemory` at once. Every block slot
carries the policy's inputs: load and last-access time, access count, model and
layer id, GPU-mapped, dirty and priority flags, access pattern.

The policies (`runtime/src/mm/eviction/`: LRU, LFU, ARC, SLM heuristic,
XGBoost, MLP, CACHEUS) and the `eviction` shell command are documented in
[`eviction.md`](eviction.md). `runtime/src/mm/weight_cache.rs` replays the
page simulator's access traces through the real pools and policy to measure
fault rates against a real reload path (#979).

This is a separate mechanism from the ONNX registry's own LRU, which unloads
the least recently used unpinned **model** when all 8 registry slots are full
([`api/onnx-engine.md`](api/onnx-engine.md)).

## Locking

One `RtLock` (`mm::model_mem`) covers both pools and is taken with
`lock_irqsave`: the sections are short and allocate nothing, and the network
telemetry reads pool statistics with IRQs masked (#1093). Reads and writes of
block contents take no lock. See `runtime/CLAUDE.md`, "Locking".

## Source files

| File | Contents |
|---|---|
| `runtime/src/mm/model_mem.rs` | Pools, handles, eviction hook, GPU map |
| `runtime/src/mm/eviction/` | Eviction policies and their registry |
| `runtime/src/mm/weight_cache.rs` | Trace-replay harness (#979) |
| `kernel/include/config.h` | Pool sizes per platform |
| `kernel/tests/test_model_mem_smoke.c` | Pools-initialised check |

*Last updated: 23 December 2026*
