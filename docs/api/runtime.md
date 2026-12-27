# Rust Runtime API Reference

The functions the Rust runtime (`runtime/src/`) exports to the C kernel,
grouped by subsystem. `kernel/include/slm_ffi.h` holds the exact signatures,
structs and return codes; this page says what exists and what to watch for.
The boundary rules (ownership, errors, context) are in
[`../ffi.md`](../ffi.md).

Unless stated otherwise, a function returns 0 or a non-negative value on
success and a negative value on error, and strings are NUL-terminated.

| Subsystem | Source | Reference |
|---|---|---|
| Start-up, heap, logging | `lib.rs`, `log.rs` | below |
| Model memory pools | `mm/model_mem.rs` | below |
| ONNX loader, inference, batching | `loader/`, `inference/`, `sched/inference.rs` | [`onnx-engine.md`](onnx-engine.md) |
| Language models | `slm/` | below |
| Eviction | `mm/eviction/` | below |
| Scheduler model (XGBoost) | `sched/xgb.rs` | below |
| Components | `component/` | below |
| Message router | `msg_router.rs` | below |
| CPU topology | `sched/heterogeneous.rs` | below |

---

## Start-up, heap and logging

| Function | Behavior |
|---|---|
| `void rust_heap_init(void *start, size_t size)` | Give the Rust heap its memory. Called once at boot, before any other Rust call that allocates. |
| `size_t rust_heap_size_bytes(void)`, `rust_heap_used_bytes`, `rust_heap_free_bytes` | Heap size and use. |
| `uint64_t rust_heap_section_max_ns(uint32_t kind, uint32_t reset)`, `uint32_t rust_heap_section_stats_enabled(void)` | Longest heap-lock section. Measured only in test kernels and with `HEAP_STATS=ON`. |
| `int rust_init(void)` | Check the FFI types. Returns 42, or a negative value. |
| `int rust_ffi_validate(void)` | The check itself; 0 when it passes. |
| `int rust_run_tests(void)` | FFI integration tests; number of failures. |
| `void rust_hello(void)`, `void rust_test_panic(void)` | Print a greeting; panic on purpose (does not return). |

The logging functions `rust_log_set_level(level)`, `rust_log_get_level()`,
`rust_log_debug(msg)`, `_info`, `_warn` and `_error` write to the UART. Levels
are 0 debug, 1 info, 2 warn, 3 error and 4 off. They have no C header.

---

## Model memory

Two pools of 2 MB blocks, one for ONNX weights and one for inference
workspaces. Design and eviction: [`../model-memory.md`](../model-memory.md).

| Function | Behavior |
|---|---|
| `int rust_model_mem_init(uint32_t weight_mb, uint32_t workspace_mb)` | Create the pools. Both sizes must be multiples of 2. |
| `RustPoolStats rust_weight_pool_stats(void)`, `rust_workspace_pool_stats` | Total, free, allocated and shared blocks, peak use and evictions. |
| `rust_model_alloc_weights(size)`, `rust_model_alloc_workspace(size)` | Allocate; returns a `ModelHandle`, null on failure. |
| `rust_model_free(handle)` | Drop one reference; 0 or -1. |
| `rust_model_share(handle)` | Add a reference; returns a handle, null on error. |
| `rust_model_get_ptr(handle)`, `rust_model_get_size(handle)` | Address and size; NULL and 0 for an invalid handle. |
| `int rust_model_mem_test(void)` | Self-test; number of failures. |

The boot code passes `MODEL_MEM_WEIGHT_MB` and `MODEL_MEM_WORKSPACE_MB` from
`kernel/include/config.h`:

| Platform | Weights | Workspace |
|---|---|---|
| Jetson | 1024 MB | 256 MB |
| Pi 5 | 512 MB | 256 MB |
| QEMU ARM64, x86-64 | 256 MB | 128 MB |

The functions that take or return a `ModelHandle`, and the per-block metadata
functions (`rust_model_touch`, `rust_model_set_metadata`,
`rust_model_get_access_count` and others), exist for kernel tests and have no
C header. `rust_model_mem_reinit()` recreates the pools with other sizes, for
kernel tests. It returns -2 and changes nothing while an ONNX model is loaded or
a pool block is in use, and -1 for any other failure.

---

## Language models

GGUF models, sessions and text generation. Built with the Cargo feature `slm`,
which is on by default. The engine is described in
[`../design/slm-integration.md`](../design/slm-integration.md); the `slm` shell
command (`kernel/src/slm_shell.c`) is the main user of these functions.

### Models

| Function | Behavior |
|---|---|
| `int rust_slm_load(name, data, data_len)` | Load a GGUF image, copying it. Returns the slot. |
| `int rust_slm_load_take_pages(name, data, pages, data_len)` | The same without a copy: on success the registry owns the pages. |
| `int rust_slm_load_borrow_pages(...)` | For models delivered at boot in reserved pages, which are never freed (`kernel/include/boot_models.h`). |
| `int rust_slm_unload(index)` | Free a slot. `SLM_ERR_BUSY` while a prompt or a GPU program uses the model. |
| `int rust_slm_get_info(index, SlmModelInfoC *)` | Model metadata. |
| `uint32_t rust_slm_count(void)` | Number of loaded models. |
| `int rust_slm_latest_loaded(handle, seq)`, `uint64_t rust_slm_load_seq(index)` | Most recent load, and a number that changes when a slot is reloaded. |
| `uint64_t rust_slm_max_gguf_bytes(void)` | Largest accepted file. |

### Sessions and generation

| Function | Behavior |
|---|---|
| `int32_t rust_slm_session_open(model, max_ctx, sampler_kind, temperature, top_k, top_p, seed)` | Open a session (at most 4, `SLM_MAX_SESSIONS`). -1 on error, a KV cache that doesn't fit the Rust heap included. Takes two `float` arguments by value. |
| `int32_t rust_slm_session_configure(session, gpu_mode, threads)` | Apply `--gpu` and `--threads`. `SLM_GPU_ON` fails with `SLM_ERR_GPU_PROGRAM` when no GPU program can be built. -1 on a bad argument, or when a session leaves the GPU program and the CPU's KV cache doesn't fit; it then keeps the program. `threads` (1 to 64) is the number of CPUs a step on the CPU path may use. |
| `int32_t rust_slm_prompt(session, prompt, len, max_new, cb, user)` | Run one prompt as a user turn in the chat template. `cb` gets each token. -1 on error, no memory for the prompt's buffers included. |
| `int32_t rust_slm_prompt_ex(...)` | Adds flags (`SLM_PROMPT_RAW` skips the template) and a stop-poll callback. |
| `int32_t rust_slm_stop(session)` | Ask a running prompt to stop before its next forward step. |
| `int32_t rust_slm_session_reset(session)`, `rust_slm_session_close` | Clear the KV cache and counters; release the slot. |
| `rust_slm_session_info`, `rust_slm_session_busy`, `rust_slm_stats` | Configuration and state; whether a prompt runs; totals. |
| `rust_slm_telemetry`, `rust_slm_telemetry_profile` | Live figures behind `slm stats`. |

- Only one prompt runs at a time in the whole system. A second one gets
  `SLM_ERR_BUSY`, as do close, reset and configure on a session whose prompt
  is running.
- A session belongs to one load of its model. Once that model is unloaded, a
  prompt or configure on the session returns `SLM_ERR_STALE_MODEL`, whatever
  the slot holds by then (#1159).
- A stop ends only the prompt it finds running. One that arrives as the prompt
  ends, or while configure has the session, changes nothing (#1864).
- `rust_slm_prompt` blocks until the reply is finished. It returns 0 also when
  it stopped early; `SlmStatsC.last_stop_reason` (`SLM_STOP_*`) says why.
- A token callback returns non-zero to continue. Its bytes are valid only
  during the call and are always complete UTF-8, so a token can deliver none.
  A final call with `SLM_TOKEN_ID_FLUSH` is not a model token.
- The `_seq` variants (`rust_slm_prompt_ex_seq`, `rust_slm_stop_seq`,
  `rust_slm_session_reset_seq`, `rust_slm_session_close_seq`) act only if the
  slot still holds the session with that `rust_slm_session_open_seq()` number.

### GPU and diagnostics

| Function | Behavior |
|---|---|
| `rust_slm_session_gpu_info(session, SlmSessionGpuC *)` | Where the session runs (`SLM_PATH_PROGRAM`, `_PER_OP`, `_CPU`) and why it is not on the GPU program. |
| `rust_slm_gpu_tier_ops(void)` | Number of ops the tier table sends to the GPU. |
| `rust_slm_backend_count(op, outcome)`, `_last`, `_last_rc`, `_reset` | Which backend each per-op call used (`slm gpu ops`, #1349). Lock-free. |
| `rust_slm_gpu_opcheck`, `rust_slm_gpu_actdiff`, `rust_slm_gpu_smoke`, `rust_slm_gpu_golden`, `rust_slm_output_check` | Compare the GPU with a CPU or recorded reference. |
| `rust_slm_trace_ctl`, `rust_slm_trace_counts`, `rust_slm_trace_copy` | Memory-access recorder (`slm trace`). |
| `rust_slm_pager_ctl(op, weight_mb, sd_seqs, verify_all, why, why_len)` | `WEIGHT_PAGER=ON` only: weight pager on, off or reset (`slm pager`, #1534). -1 with the reason in `why`. |
| `rust_slm_pager_stats(RustSlmPagerStats *)`, `rust_slm_pager_model(slot, len, seq)` | `WEIGHT_PAGER=ON` only: the pager's counters, lock-free but for the pool's own lock; a loaded model's file length and load number. |

In the other direction, the runtime builds its GPU programs through the
`slm_prog_*` functions in `kernel/include/slm_prog.h`
([ADR 0003](../adr/0003-slm-gpu-graph.md)) and dispatches single operators
through `slm_runtime_dispatch_*` in `slm_ffi.h`.

---

## Eviction

Built with the Cargo feature `ai_eviction`. Without it the functions exist and
report "disabled". Policies and results: [`../eviction.md`](../eviction.md).

| Function | Behavior |
|---|---|
| `rust_eviction_policy_set(name)`, `_name(buf, len)`, `_list()` | Switch, read and list policies. `_set` returns -1 for an unknown name and -2 when the feature is off. |
| `rust_eviction_policy_set_pool(pool, name)`, `rust_eviction_policy_name_pool` | The same for one pool: 0 weights, 1 workspace. |
| `rust_eviction_get_stats(RustEvictionStats *)` | Counters and CACHEUS expert weights in basis points. |
| `rust_eviction_blob_validate`, `_stage`, `_activate`, `_rollback`, `_clear`, `_status` | Runtime policy models ([blob format](../contracts/runtime-blob-formats.md)). |
| `rust_eviction_active_policy_has_gpu_backend(void)` | Whether an active policy can score on the GPU. |
| `rust_eviction_bump_active_inferences(model, delta)` and `_set_`, `_get_` | Tell the `slm` policy which models are in use. |
| `rust_eviction_decide_bench`, `rust_eviction_bench_latency_ns`, `rust_eviction_workload_compare`, `rust_eviction_e2e_trace` | Benchmarks behind `bench` and `eviction`. |
| `int32_t rust_eviction_e2e_check(void)` | Whether the replay of `rust_eviction_e2e_trace` would be refused now: 0, or `RUST_EVICTION_E2E_IN_USE` / `_PAGER_ON`. |

---

## Scheduler model (XGBoost)

The `ai_xgb` policy keeps its trees on the Rust heap, because they are larger
than the static pool the other scheduler models use. `rust_sched_xgb_validate_blob`,
`_stage_blob`, `_activate`, `_rollback`, `_clear`, `_status`, `_is_active` and
`_predict` are called by `kernel/sched/ai/runtime_model.c`. They return 0 or
-1 (`_is_active` returns 1 or 0).

`rust_sched_xgb_predict` runs in the scheduler, with IRQs masked. Its state
argument is `AI_STATE_DIM` (108) floats. It takes a reference on the active
model under the store lock and walks the trees without it.

---

## Components

A registry of up to 16 components. The kernel-side lifecycle (running, hot
swap) is in `kernel/src/component_runtime.c` and
[`../components.md`](../components.md). Declared in
`kernel/include/component.h`.

| Function | Behavior |
|---|---|
| `int component_system_init(void)` | Initialise the registry. |
| `int component_register(name, version, type, priority)` | Add a component; returns its index, or -1 if the table is full or the name is registered already. |
| `int component_unregister(index)` | Remove it. |
| `uint32_t component_count(void)` | Number registered. |
| `int component_find(name)` | Index, or -1. |
| `int component_get_info(index, component_info_t *)` | Fill in name, version, type, priority, state, task id. |
| `int component_transition(index, task_id, state)` | Change the lifecycle state, for the task that runs it (0: none yet). Returns 0, or `COMPONENT_ERR_NONE` (-1, no such component), `_OWNER` (-2, another task runs it) or `_TRANSITION` (-3, not allowed); an error changes nothing. `COMPONENT_RUNNING` needs a task id. `COMPONENT_UNLOADED` frees the slot. |
| `int component_is_running(index, task_id)` | 1 if that task runs it and it is `COMPONENT_RUNNING`, else 0. |
| `int component_set_task(index, task_id)` | Record the task that runs it. Unregistering or unloading it ends the link. |
| `int component_find_by_task(task_id)` | Index of the component a task runs, or -1. |

| Value | Type | State |
|---|---|---|
| 0 | service | loaded |
| 1 | driver | initializing |
| 2 | application | running |
| 3 | | suspended (reserved, unused) |
| 4 | | updating |
| 5 | | terminating |
| 6 | | unloaded |

Any other type or state is rejected with -1. `priority` uses the task
priority scale (`component_priority_t`: 0 idle, 2 low, 4 normal, 6 high,
7 critical).

---

## Message router

Topic publish/subscribe between components, Lua scripts and kernel services.
Delivery semantics and flow control are in
[`../ipc.md`](../ipc.md#topic-based-pubsub-message-router).

Limits (`msg_router.rs`): 16 topics, 4 subscribers per topic, 8 wildcard
subscriptions. A topic name is at most 15 characters and a payload at most 511
bytes; a longer one is refused, not cut. Each subscription holds one unread
message.

| Function | Behavior |
|---|---|
| `void msg_router_init(void)` | Clear everything. |
| `int msg_router_subscribe(topic, component_idx)` | Subscribe. A topic ending in `*` matches every topic with that prefix. |
| `int msg_router_subscribe_running(topic, component_idx, task_id)` | The same, made for a component by another task (a hot swap): -1 unless `task_id` runs it and it is `COMPONENT_RUNNING`. |
| `int msg_router_publish(topic, data)` | Deliver to every subscriber, waiting for each. Returns how many acknowledged. |
| `int msg_router_publish_priority(topic, data, priority)` | The same with a priority; a receiver gets the highest first. |
| `int msg_router_publish_from(publisher_idx, topic, data, priority)` | For a publisher that also subscribes: no wait on its own mailbox. |
| `int msg_router_publish_nowait(topic, data)` | Never waits; a full mailbox misses the message. |
| `int msg_router_publish_reliable(topic, data, timeout_ms, stats)` | For streams: `stats` separates lost messages from unread ones. -1 for a bad argument. |
| `const char *msg_router_receive(component_idx, topic_out)` | Next message, or NULL. `topic_out` is a 16-byte buffer. |
| `const char *msg_router_receive_topic(component_idx, topic)` | The same for one exact topic. |
| `void msg_router_ack(component_idx)` | Release the message last received. Required after each receive; the pointer is invalid afterwards. |
| `void msg_router_unsubscribe_all(component_idx)` | Remove every subscription of a component. |
| `void msg_router_get_subscriptions(component_idx, names, count_out, max)` | Copy up to `max` topic names, 16 bytes each. |
| `uint32_t msg_router_max_payload(void)` | 511. |
| `void msg_router_list(void)` | Print topics and subscribers. |
| `msg_router_flow_control_stats(busy_retries, nowait_drops)`, `msg_router_flow_control_reset()` | Back-pressure counters. |

The waiting forms give each subscriber up to 5 s to make room and up to 5 s to
acknowledge. They yield while they wait, so they must not be called from an
interrupt handler or with a lock held. Interrupt and scheduler paths use
`msg_router_publish_nowait`.

---

## CPU topology

| Function | Behavior |
|---|---|
| `uint8_t rust_cpu_num_cores(void)` | Number of cores. |
| `bool rust_cpu_is_heterogeneous(void)` | Whether the cores differ (big.LITTLE). |
| `uint8_t rust_select_inference_core(size_t model_size, uint8_t is_urgent)` | Suggested core, or 0xFF. |

No C code calls these today.

---

## Test-only exports

Functions named `rust_*_test`, `rust_slm_test_*`, `rust_slm_golden_*`,
`rust_slm_fixture_check` and `rust_*_bench*` serve the test kernel and the
`bench` command. The lock hooks `rust_test_heap_*` and
`rust_test_engine_lock_*` are compiled only into test kernels (Cargo feature
`boot_test_hooks`).

---

*Last updated: 25 December 2026*
