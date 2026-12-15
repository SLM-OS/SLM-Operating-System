# Lua Scripting

SLM-OS includes an embedded Lua 5.4 interpreter for scripting and automation.

## Overview

Lua integration provides:
- Interactive REPL (Read-Eval-Print Loop) for experimentation
- Direct code execution via command line
- Kernel API access through the `slm` module
- Standard Lua libraries: base, table, string, math

## Shell Commands

```
lua              # Enter interactive REPL
lua -e "code"    # Execute Lua code directly; non-zero status on a Lua error
lua <file>       # Run script from filesystem
lua-admin        # Full admin/global-control Lua REPL
```

In `"code"`, write `\"` for a double quote, or use `'code'` when the code has
double quotes of its own.

`lua` is the default concurrent-safe surface. It exposes the
session-local / read-mostly bindings intended for multiple interactive
sessions. `lua-admin` is the serialized surface for global mutators
such as task control, shell escape, component hot-swap, and telnetd
control. The lock is released while a script waits in `slm.read_line()`
or at the REPL prompt, so another session can change global state during
the wait. A script must look up models, tasks and other global state
again after a prompt rather than reuse what it read before.

### Interactive REPL

```
slmos> lua
Lua 5.4 REPL - type 'exit' to quit
>>> print("Hello from Lua!")
Hello from Lua!
>>> 1 + 2
>>> print(1 + 2)
3
>>> exit
Exiting Lua REPL
```

REPL controls:
- `exit` - Exit the REPL
- `Ctrl+D` - Exit the REPL
- `Ctrl+C` - Cancel current line

### Direct Execution

```
slmos> lua -e "print(1+2)"
3
slmos> lua -e "for i=1,5 do print(i) end"
1
2
3
4
5
```

### Script Files

Scripts can be loaded from the mounted filesystem:

```
slmos> write /mnt/files/hello.lua print('Hello from file!')
slmos> lua /mnt/files/hello.lua
Hello from file!
```

Scripts have full access to the `slm` module:

```
slmos> write /mnt/files/status.lua slm.print('Up: ' .. slm.uptime() .. 'ms')
slmos> lua /mnt/files/status.lua
Up: 12345ms
```

Scripts are limited to ~16 KB (fits the largest embedded demo with headroom —
the buffer lives on the shell task's 64 KB stack). If the file cannot be read,
exceeds the size limit, or contains errors, `lua` prints a diagnostic and
returns to the shell.

## SLM-OS Kernel Bindings

The `slm` module provides access to kernel functionality:

### System

| Function | Description |
|----------|-------------|
| `slm.print(...)` | Print to console (replaces Lua's print) |
| `slm.uptime()` | Get system uptime in milliseconds |
| `slm.mem_stats()` | Get memory statistics table |
| `slm.tasks()` | Get list of running tasks |
| `slm.sleep(ms)` | Sleep for milliseconds |
| `slm.yield()` | Yield CPU to scheduler |
| `slm.version()` | Get SLM-OS version string |
| `slm.cpu_count()` | Get number of CPUs |
| `slm.cpu_id()` | Get current CPU ID |

The `slm` module also exposes three string constants sourced from
`build_info.h` (regenerated on every build under
`${CMAKE_BINARY_DIR}/include/` from `version.txt` + git state + UTC):

| Constant | Description |
|----------|-------------|
| `slm.VERSION` | Semantic version (e.g. `"0.4.0"`). Same value as `slm.version()` minus the `"SLM-OS "` prefix. |
| `slm.BUILD_STAMP` | UTC build timestamp, exactly 14 ASCII digits in `YYYYMMDDhhmmss` form (string-sortable). |
| `slm.BUILD_SHA` | Short git SHA of the source tree at build time, with a `-dirty` suffix when the working tree had uncommitted changes. |

The same triple is printed in the boot banner and is reflected by
`cat /sys/version`.

### Component Management

| Function | Description |
|----------|-------------|
| `slm.component_count()` | Number of registered components |
| `slm.component_list()` | Array of component tables (name, version, type, state, priority, task_id, index) |
| `slm.component_find(name)` | Find component by name, returns index or nil |
| `slm.component_run(name)` | Admin surface only. Run a built-in component, returns index or nil |
| `slm.component_hot_swap(old, new)` | Admin surface only. Replace component preserving subscriptions, returns index or nil |
| `slm.component_hot_swap_stateful(old, new)` | Admin surface only. Replace component, transfer state + subscriptions. Sensor monitor transfers alert count. |

### Message Routing

| Function | Description |
|----------|-------------|
| `slm.msg_publish(topic, data)` | Publish a message to a topic. Returns number of subscribers that received it. Wildcard subscribers matching the topic prefix also receive the message. |
| `slm.msg_publish_priority(topic, data, priority)` | Publish with explicit priority (0=normal, higher=more urgent). Higher-priority messages are delivered first by `msg_router_receive`. |
| `slm.msg_subscribe(topic, fn)` | Register a Lua callback for a topic. Pass `"/foo/*"` for wildcard prefix match. Returns a subscription handle (integer ≥ 1) on success or `nil` when the Lua subscription pool is full. Callbacks are dispatched as `fn(topic, data)` at `slm.yield` / `slm.sleep` / `slm.read_line` points — they do not run truly concurrently. Callback errors are logged and swallowed so one bad handler does not break the drain loop. |
| `slm.msg_unsubscribe(handle)` | Remove a subscription. Returns `true` on success, `false` if the handle is unknown. |
| `slm.msg_drain()` | Manually dispatch any pending callbacks. Usually not needed — drains happen automatically at yield points — but useful for scripts that compute without yielding. |
| `slm.try_getc()` | Nonblocking one-character read from the current shell session. Returns a one-byte string or `nil` when no input is pending. Useful for live dashboards that refresh without blocking on `read_line()`. |

### Scheduler

| Function | Description |
|----------|-------------|
| `slm.sched_policy()` | Get current scheduler policy name (e.g., `"heuristic"`). |
| `slm.sched_stats()` | Scheduler statistics: `{task_count, ready_count, context_switches, timer_ticks, policy}`. |
| `slm.sched_set_policy(name)` | Admin surface only. Switch active scheduler policy at runtime. Returns `true` on success, `false` on unknown name. |
| `slm.sched_policy_list()` | Array of `{name, active}` tables for every registered policy. Exactly one entry has `active=true`. |
| `slm.ai_sched_stats()` | AI scheduler statistics: `{policy, decisions, fallbacks, avg_latency_ns, histogram}`. Returns `nil` when `CONFIG_AI_SCHEDULER` is off. |
| `slm.ai_sched_decision(task_id)` | Last AI-scheduler decision recorded for this task: `{core, priority_adj, preempt, raw}`. `priority_adj` is `0`/`1`/`2` (lower/keep/raise, #1069); `preempt` is `0`/`1`; `raw` is the packed action index (`core*6 + priority_adj*2 + preempt`). Returns `nil` when `CONFIG_AI_SCHEDULER` is off, the task id is unknown, or the AI policy has never run on the task. |
| `slm.sched_model_status(kind)` | Runtime blob status for one scheduler model kind. Valid kinds: `"mlp"`, `"ppo"`, `"xgboost"` (added by #855), `"config"`, `"thresholds"`, `"rebalance"`. Returns `{kind, state, has_staged, has_active, has_rollback, staged?, active?, rollback?}` or `nil`. |
| `slm.sched_model_stage(kind, path)` | Admin surface only. Stage a blob for `kind` from a VFS path. The XGBoost cascade (`xgboost`) is the only kind that exceeds the static dense pool — its bytes are copied into Rust-side heap. Returns `true` on success, `false` on parse / kind / path failure. |
| `slm.sched_model_activate(kind)` | Admin surface only. Promote staged → active for `kind`. Returns `true` on success, `false` when no staged blob exists. |
| `slm.sched_model_rollback(kind)` | Admin surface only. Restore the prior active for `kind`, keeping the displaced one in the rollback slot, so a second rollback undoes the first. Returns `true` on success, `false` when no rollback slot is filled or a reader holds the staged or active slot. |
| `slm.sched_model_clear(kind)` | Admin surface only. Drop staged + active + rollback for `kind`. Returns `true` on success. |
| `slm.task_migrate(task_id, target_cpu)` | Admin surface only. Move a non-running task to a specific CPU. Returns `true` on success, `false` if the task is running, the affinity forbids it, the arguments are out of range, or the task was in transit between two run queues (a steal, rebalance or wake in flight; retry). |
| `slm.task_create(name, fn)` | Admin surface only. Spawn a kernel task that runs `fn` in a fresh `lua_State`. `fn` is serialized via `lua_dump` (bytecode only — no upvalues or global captures). Returns the task id (≥1) on success, `nil` on pool exhaustion / dump failure / task creation failure. Concurrency: each running Lua task keeps its own `lua_State`, but all share one Lua heap — `heap_reset` is deferred until the last state closes. Pool is capped at 16 concurrent Lua tasks. |
| `slm.task_kill(task_id)` | Admin surface only. Terminate a task through `task_kill()`, the path the shell's `kill` uses (#1147): a task blocked in a pi_mutex, sleep or message-queue wait is taken out of it before its slot is reclaimed. Refuses the idle task (id 0), the current task (use `task_exit` for self-termination), already-terminated tasks and a task that holds a pi_mutex. Returns true when the task was killed and reclaimed, false otherwise. |
| `slm.task_set_priority(task_id, priority)` | Admin surface only. Change a task's priority. `priority` must be in `[0, 7]` (0=idle, 7=critical). Returns bool. |
| `slm.task_pin(task_id, cpu)` | Admin surface only. Pin a task to a specific CPU. Pass a negative `cpu` to clear affinity (task becomes CPU_AFFINITY_ANY). Returns bool: `false` for bad arguments, or when the affinity was recorded but the task stayed in transit between two run queues for 100 ms and was not moved. |

### CPU / Memory / IPC

| Function | Description |
|----------|-------------|
| `slm.cpu_info()` | Per-CPU state: `{online_count, total_count, current_cpu, cpus={{id, isolated, ticks, schedules}, ...}}`. |
| `slm.term_size()` | Current shell-session terminal metadata: `{cols, rows, term}`. `cols`/`rows` default to 80x24 when the client did not negotiate NAWS. |
| `slm.vmm_stats()` | Virtual memory statistics: `{l1_tables, l2_tables, blocks_mapped, bytes_mapped}`. Returns `nil` on x86-64 (no VMM yet). |
| `slm.ipc_stats()` | IPC statistics: `{queue_count, buffer_count, msgs_sent, msgs_recv}`. |

### Eviction

Available by default. When the kernel is built with
`DISABLE_EVICTION=ON`, every
binding returns `nil`/`false` — scripts can branch on the return value
without a compile-time guard.

| Function | Description |
|----------|-------------|
| `slm.eviction_policy()` | Current policy name string (`"lru"`, `"lfu"`, `"cacheus"`, `"xgboost"`, ...) or `nil`. |
| `slm.eviction_set_policy(name)` | Admin surface only. Switch active eviction policy. Returns `true` on success, `false` on unknown name / feature off. |
| `slm.eviction_stats()` | `{enabled, policy, weight_evictions, workspace_evictions, weight_allocated, weight_total, workspace_allocated, workspace_total, snapshot_candidates, expert_weights_bp}` or `nil`. CACHEUS expert weights are in basis points (0–10000). |
| `slm.eviction_model_status(kind)` | Runtime blob status for one kind (`"xgboost"`, `"mlp"`, `"cacheus_config"`): `{kind, state, has_staged, has_active, has_rollback, staged?, active?, rollback?}` or `nil`. Each `*_meta` table contains `{version, kind_id, feature_schema_version, payload_len, checksum}`. |
| `slm.eviction_model_load(kind, path)` | Admin surface only. Stage a blob from a VFS path into the RAM-backed eviction store. Returns `true` on success, `false` on invalid kind/path/blob. |
| `slm.eviction_model_activate(kind)` | Admin surface only. Promote the staged blob for `kind` to active. Returns `true` on success, `false` when no staged blob exists or the feature is off. |
| `slm.eviction_model_rollback(kind)` | Admin surface only. Restore the previous active blob for `kind`, keeping the displaced blob in the rollback slot, so a second rollback undoes the first. Returns `true` on success, `false` when no rollback blob exists or the feature is off. |
| `slm.eviction_model_clear(kind)` | Admin surface only. Clear staged, active, and rollback slots for `kind`. Returns `true` on success, `false` on invalid kind / feature off. |

### Model Memory and Inference

| Function | Description |
|----------|-------------|
| `slm.model_stats()` | Pool statistics: `{weights={total_blocks, free_blocks, allocated_blocks, shared_blocks, peak_usage}, workspace={...}}` |
| `slm.model_load_mnist()` | Admin surface only. Load the built-in MNIST ONNX model (26 KB). Returns model index or -1. |
| `slm.model_list()` | Array of loaded models: `{{index, name, format, params, weight_size, nodes}, ...}`. |
| `slm.model_info(index)` | Detailed info: `{index, name, format, params, weight_size, workspace_size, nodes, inputs, outputs}` or `nil` if index invalid. |
| `slm.model_find(name)` | Find a loaded model by name. Returns index or -1. |
| `slm.model_infer(index)` | Admin surface for now. Run inference on a loaded model. Returns predicted class (0-9 for MNIST). |
| `slm.model_bench(index, iters)` | Admin surface only. Run inference benchmark for `iters` iterations. Results printed to UART. Returns 0 on success, -1 on error. |
| `slm.model_load(path[, name])` | Admin surface only. Load an ONNX model from a VFS path. Mirrors the `model load <path>` shell command: reads the file, allocates a transient PMM buffer, calls `rust_model_load`, frees the buffer. If `name` is omitted, the model name is derived from the filename (extension stripped). Returns the model index (≥0) on success, -1 on any error. |
| `slm.model_swap(index, path[, name])` | Admin surface only. Atomically replace the weights and graph of an already-loaded model with a new ONNX file. In-flight inferences hold a refcount lease on the OLD weight block and continue to read it safely; subsequent inferences see the NEW weights. Slot identity (pinned flag, GPU-dispatch toggle) is preserved across the swap; `use_count` resets. Returns 0 on success, -1 on argument / read error, -2 if the slot is empty, -3 if the slot's backend does not support swap (Hailo CCW re-upload tracked in [#532](https://github.com/SLM-OS/SLM-Operating-System/issues/532)), -4 on parse / alloc failure. |
| `slm.model_pin(index)` | Admin surface only. Pin a model to prevent LRU eviction. Returns 0 on success, -1 on error. |
| `slm.model_unpin(index)` | Admin surface only. Unpin a model (allow LRU eviction). Returns 0 on success, -1 on error. |
| `slm.infer_stats()` | Cumulative inference statistics: `{total, total_ns, min_ns, max_ns, last_ns, errors}`. |
| `slm.infer_batch_status()` | Dynamic-batching dispatcher snapshot: `{enabled, batch_size, timeout_us, queue_depth, total_submitted, completed, failed, batches_dispatched, batches_full, batches_timeout, bypassed_deadline, singleton_dispatches}`. Read-only; safe surface. |
| `slm.infer_batch_mode(s)` | Admin surface only. `s = "on"` enables batched dispatch; `"off"` disables (default). Returns the resulting mode as a boolean. SLM-OS exposes batching as a runtime-toggleable option (#848); the default is OFF — flip it on for multi-tenant inference workloads. |
| `slm.infer_batch_config({size=N, timeout_us=T})` | Admin surface only. Configure the batch-size threshold (1..32, default 8) and the partial-batch flush timeout (100..100000 µs, default 5000). Returns `{size, timeout_us}` reflecting the actually-applied values (out-of-range inputs clamp to the nearest bound). Either field may be omitted to keep the current value. |
| `slm.infer_stress(N, iters)` | Admin surface only. Spawn `N` (1..32) concurrent task workers, each calling `submit_inference_sync` against MNIST for `iters` (1..100000) iterations. Returns a results table: `{n_workers, iters_per_worker, success, errors, wall_us, min_us, avg_us, max_us, req_per_s, batches_dispatched, batches_full, batches_timeout, bypassed_deadline, singleton_dispatches}`. MNIST must be loaded first. The exact ratio of batched vs singleton dispatches depends on the current `infer_batch_mode`/`infer_batch_config`. |
| `slm.gpu_status()` | GPU subsystem info: `{available, name, device, compute_ready, unified_memory, memory_size}`. `.available` is always set; other fields populated when a driver is present. |

### Hailo NPU (AI HAT+)

Available on `lua-admin` for now, not the default concurrent `lua`
surface.

The `slm.hailo` sub-table exposes the Hailo-8L NPU backend when the Pi 5
AI HAT+ is present (the backend registers itself during boot after
probing the external PCIe link). On platforms without the AI HAT+ —
QEMU, x86-64, Pi 5 without the HAT, Jetson — every function below
degrades gracefully: `status()` reports `available=false`,
`load()`/`infer()` return `nil`, `unload()` returns `false`. Scripts
that use `slm.hailo.*` therefore remain portable across platforms.

| Function | Description |
|----------|-------------|
| `slm.hailo.status()` | Device probe. Returns a table: `{available}` when the backend is absent; `{available, name, slots_in_use, slots_max}` when present. `name` is `"hailo-8"`; `slots_max` is the hard cap (currently 4 concurrent models). |
| `slm.hailo.load(path)` | Load a compiled HEF from the VFS, staging it through a PMM-allocated buffer. Drives the firmware context-switch sequence (ACTIVATION → PRELIMINARY → DYNAMIC → ENABLED). Returns the model handle (integer ≥ 0) on success or `nil` on any failure (missing file, bad header, backend absent, all slots full). |
| `slm.hailo.infer(handle, input_bytes)` | Run one inference. `input_bytes` is a Lua string whose byte length must match the model's declared input tensor size (retrieved from the HEF at load time). Returns the raw output tensor as a Lua string, or `nil` on any failure (wrong input size, invalid handle, backend absent, firmware error). |
| `slm.hailo.unload(handle)` | Release the NPU slot claimed by a prior `load()`. Returns `true` on success, `false` on any failure. Required before `load()`ing a fifth model once the four-slot cap is reached. |

Typical lifecycle:

```lua
local s = slm.hailo.status()
if not s.available then
    print("No Hailo NPU on this platform")
    return
end

local h = slm.hailo.load("/mnt/files/mobilenet_v1.hef")
if h == nil then error("load failed") end

-- Input size is model-specific. For a probe-style demo, see
-- scripts/demo_hailo.lua which tries common shapes until one is
-- accepted.
local input = string.rep("\0", 150528)  -- 224 * 224 * 3
local output = slm.hailo.infer(h, input)
if output == nil then error("infer failed") end

-- output is a raw INT8 tensor (1000 classes for MobileNet-V1).
print("output length:", #output)

assert(slm.hailo.unload(h))
```

Full walkthrough with a rolling-FPS benchmark: `lua /mnt/files/demo_hailo.lua`
(see `docs/demo.md` §"Hailo NPU demo").

### Camera capture

The `slm.camera` sub-table exposes the camera capture API. Available on
both the safe and admin Lua surfaces — the bindings themselves perform no
mutation; running inference on the captured frame still requires admin
(`slm.model_infer_bytes` lives on the admin surface).

Backends recognised:

| Name | Status | Notes |
|------|--------|-------|
| `"mock"` | Always reachable when the kernel is built with `MOCK_CAMERA_FRAME=ON` (default). | Returns a baked-in 1640×1232 RAW10 RGGB frame produced from a single MNIST test digit at build time. Used for QEMU CI coverage. |
| `"imx219-0"` | Jetson Orin Nano builds only (`-2` elsewhere). | The IMX219 on the dev kit's camera connector: one fresh 1640×1232 T_R16 capture per `open` / `capture` call through the RCE (PRs #813, #814). Works after a UEFI-direct boot, the only Jetson boot path (#1235, ADR 0018). Hardware details: `docs/jetson-camera-imx219-plan.md`, `docs/jetson-camera-imx219-driver-notes.md`. |
| `"imx219-1"` | Not implemented. | Reserved for the second connector; `open()` returns `(nil, -1)`. |

| Function | Description |
|----------|-------------|
| `slm.camera.open(name)` | Capture one frame from `name` and return a handle table `{name, capture, close}`, or `(nil, rc)` on failure with the `camera_open` code: `-1` unknown name, `-2` backend not built, `-3` capture failed, `slm.camera.ERR_NOT_POWERED` (`-4`) the camera's I2C controller (cam_i2c) is not powered, so the capture was refused before any sensor I2C or RCE access. The returned table is method-callable (`cam:capture()`, `cam:close()`). |
| `slm.camera.capture(arg)` | Procedural form. `arg` is the camera name (string) OR a handle table whose `.name` field is read — so `cam:capture()` works through Lua's `a:b()` sugar. Captures a fresh frame and returns `(frame_id, width, height, bayer)`, or `(nil, rc)` with the same codes as `open` (`-1` also for a bad argument). `frame_id` names the captured buffer for `preprocess_mnist`; only `0` is valid. `bayer` is `0` for RGGB. |
| `slm.camera.close(arg)` | Procedural form. Returns `true`. Neither backend owns per-handle state; the IMX219 capture session stays open (see `imx219_session_reset`). |
| `slm.camera.preprocess_mnist(frame_id, width, height, bayer [, name [, invert [, center_crop [, normalize_mode]]]])` | Decode a frame of `name` (default `"mock"`) into 3,136 bytes of fp32 in `[0, 1]` suitable for `slm.model_infer_bytes`. For `"imx219-0"` it captures a fresh frame. Pipeline: centred crop (1232×1232, or 616×616 with `center_crop`) → green-channel-only Bayer extract → box-average to 28×28 → integer-only IEEE 754 normalise, inverted with `invert`. `invert` and `center_crop` default to the backend's recommendation (mock: off; imx219: on, PR #827). `normalize_mode` is one of the `NORMALIZE_*` / `FLATFIELD_*` constants (default `NORMALIZE_NONE`); the flat-field modes need a stored reference and `center_crop` (PR #836). Returns the bytes string on success; `(nil, rc<0)` on error: `-1` bad `frame_id`, `-2` the frame could not be produced, `-3` `(w, h, bayer)` don't match the frame. |
| `slm.camera.flatfield_capture([name])` | Capture one frame (default `"imx219-0"`; `"mock"` seeds a uniform reference for testing) and store its 28×28 per-block green sums as the flat-field reference. Returns `0`, a `camera_open` code, or a `camera_flatfield_capture` code. |
| `slm.camera.flatfield_clear()` / `flatfield_valid()` | Drop the stored reference / `true` if one is stored. |
| `slm.camera.flatfield_get(i, j)` / `flatfield_anchor(mode)` | One cell of the reference, or the anchor scalar of a `FLATFIELD_*` mode; `nil` out of range or with no reference. |
| `slm.camera.bayer_stats([name])` | Per-Bayer-channel statistics of the last frame `name` (default `"imx219-0"`) produced, without capturing again (#1235). Returns a table keyed `R`, `Gr`, `Gb`, `B`, each `{count, mean_milli, var_milli, min, max, hist = {16 bins}, zeros, zero_rows, zero_row_min, zero_row_max, zero_col_min, zero_col_max}` over the 10-bit samples (mean and variance in thousandths; the kernel Lua is 32-bit; zero ranges are `-1` with no zero sample), or `(nil, rc)`. |
| `slm.camera.imx219_capture_status()` | The RCE `capture_status` of the last capture request, successful or not (#1235): `{status, err_data, notify_bits, frame_id, sof_ts, eof_ts, sof_eof_ns, sof_us31, flags, src_stream, vc}`. `err_data`, `notify_bits`, `sof_ts`, `eof_ts` and `flags` are `"0x..."` strings. `nil` when the last request got no status (always off Jetson). |

Constants: `NORMALIZE_NONE`, `FLATFIELD_CENTER`, `FLATFIELD_MAX`,
`FLATFIELD_MID_EDGE`, `FLATFIELD_DIM` (28), `ERR_NOT_POWERED` (`-4`) and
`IMX219_ERR_NOT_POWERED` (`-6`).

Admin-only additions (`lua-admin`):

| Function | Description |
|----------|-------------|
| `slm.camera.imx219_set_gain(analog, digital)` / `imx219_get_gain()` | Analog gain 0..255, digital gain 0..0xFFFF (sensor cap 0x0FFF); PR #827. |
| `slm.camera.imx219_set_exposure(lines)` / `imx219_get_exposure()` | Coarse exposure in lines, 0..0xFFFF. |
| `slm.camera.imx219_session_reset()` | Close the capture session, clear a wedged cam_i2c state and mark the bus unpowered, so the next capture brings the controller up again (the cam_i2c cold run); this also recovers a controller that faulted mid-session. Each close leaks one RCE VI channel until power-cycle (the pool holds about 35). Returns `true` if a session was open. |

Error codes and recovery for `"imx219-0"` (#1235):

- `slm.camera.ERR_NOT_POWERED` (`-4`) from `open` / `capture`: cam_i2c
  could not be powered; nothing touched the sensor or RCE.
- `-3` covers every real capture failure, including a cam_i2c
  controller that was reached but wedged during init. A wedged
  controller is sticky: later captures fail at once with `-3` without
  re-running the init. On `-3`, a script can call
  `slm.camera.imx219_session_reset()` (admin) to clear that state and
  the capture session, then retry once.
- The setters return imx219 / I2C codes, not camera codes. For them
  "cam_i2c not powered" is `slm.camera.IMX219_ERR_NOT_POWERED` (`-6`).
  While the sensor is not streaming (no session yet, or an open
  channel after a `csidiag` stream-off) they only stage the value and
  return `0`; the next capture's mode-init applies it. On a streaming
  sensor they also write it live.
- A capture after `csidiag`, or after the `imx219` command while a
  session is open, restarts streaming on the open RCE channel; before
  #1235 it failed with status=14 (FRAME_START_TIMEOUT).

Embedded scripts under `/mnt/files/` (run with `lua-admin`):
`demo_imx219_mnist.lua` (capture → MNIST, PR #818), `camera_sweep.lua`
(gain grid, PR #827), `camera_flatfield.lua`
(`capture | show | clear | sweep N | heatmap N`, PR #836) and
`camera_metrics.lua [N] [camera] [reopen] [zeros]` (capture reliability,
SOF/EOF timing, Bayer statistics, gain/exposure response, #1235; see
[`jetson-camera.md`](jetson-camera.md#running-the-checks-on-a-board)).
The camera exists on jetson-nano-1 only.

Frame bytes are not exposed to Lua because the 1640×1232 RAW10 frame is
2.5 MB — well above the Lua heap cap. `preprocess_mnist` therefore reads
the bytes through the kernel-side `frame_id`. Future small-mode captures
(e.g. 640×480) could grow a string-bytes overload.

Typical lifecycle:

```lua
local cam = slm.camera.open("mock")
if cam == nil then error("camera backend missing") end

local fid, w, h, bayer = cam:capture()
local mnist_bytes = slm.camera.preprocess_mnist(fid, w, h, bayer)

local idx = slm.model_load_mnist()
local logits, argmax = slm.model_infer_bytes(idx, mnist_bytes)
slm.print("predicted digit: " .. argmax)

cam:close()
```

The QEMU integration test (`test_slm_camera_e2e_mnist_mock` in
`kernel/tests/test_lua.c`) runs this exact sequence against the mock
frame and asserts `argmax == 3` (the baked digit's class). The IMX219
hardware backend (RCE transport, VI wire format, sensor power-on, capture
session) is described in [`jetson-camera.md`](jetson-camera.md); the
original plan and the per-driver code-read notes are archived under
`docs/archive/plans/` and `docs/archive/investigations/`.

### Memory Statistics

```lua
>>> stats = slm.mem_stats()
>>> for k,v in pairs(stats) do print(k, v) end
total_kb    1048576
free_kb     1020432
used_kb     28144
```

### Task Information

```lua
>>> for _,t in ipairs(slm.tasks()) do
...   print(t.id, t.name, t.state, t.cpu)
... end
0       idle    ready   0
1       idle    ready   1
2       idle    ready   2
3       idle    ready   3
4       init    blocked 0
5       test    running 1
6       shell   running 2
```

### Component Management

```lua
>>> slm.component_run('counter')
0
>>> slm.component_run('echo')
1
>>> for _,c in ipairs(slm.component_list()) do
...   print(c.name, c.state, c.type)
... end
counter   running   service
echo      running   service
>>> slm.component_hot_swap('counter', 'listener')
0
```

### Model Memory Statistics

```lua
>>> stats = slm.model_stats()
>>> w = stats.weights
>>> print('Weight pool: ' .. w.free_blocks .. '/' .. w.total_blocks .. ' free')
Weight pool: 128/128 free
>>> ws = stats.workspace
>>> print('Workspace: ' .. ws.free_blocks .. '/' .. ws.total_blocks .. ' free')
Workspace: 64/64 free
```

## Implementation Details

### Build Configuration

Lua is built as a separate static library to allow floating-point operations
while the kernel itself uses `-mgeneral-regs-only`. The Lua library includes:

- Lua 5.4 core (`kernel/lib/lua/src/`)
- Libc stubs for freestanding environment (`kernel/src/lua_stubs.c`)
- SLM-OS bindings (`kernel/src/lua_slm.c`)
- Shell command (`kernel/src/lua_shell.c`)
- setjmp/longjmp for error handling (`kernel/arch/arm64/setjmp.S`)

### Lua Configuration

Lua is configured for embedded use with:
- `LUA_32BITS=1` - 32-bit integers and floats
- `LUA_USE_C89=1` - C89 compatibility mode
- `LUAI_MAXSTACK=15000` - Reduced stack size
- `LUA_MINBUFFER=32` - Smaller buffers

### Memory

Lua uses a 1MB heap allocated in `.bss` for all allocations. The heap
uses a first-fit allocator with coalescing on free.

### Libc Stubs

The freestanding environment provides minimal implementations of:
- Memory: `malloc`, `free`, `realloc`, `calloc`
- Strings: `strrchr`, `strcat`, `strstr`, `strdup`, etc.
- Math: `sin`, `cos`, `exp`, `log`, `sqrt`, `pow`, etc.
- I/O: `printf`, `fprintf` (output to UART)
- Time: `time`, `clock` (based on timer counter)

## Limitations

- **~16 KB script size limit**: Scripts loaded via `lua <path>` must fit in the shell task's on-stack buffer (16 KB today).
- **No coroutines**: The coroutine library is not enabled
- **No debug library**: The debug library is not enabled
- **No os library**: System calls are not available
- **Limited math precision**: Math functions use Taylor series approximations
- **Inverse-trig stubs**: `math.asin`, `math.acos`, `math.atan`, `math.atan2`
  are placeholder stubs that return `0.0`. The first call to each logs a
  one-time warning to the kernel console. Lua code that depends on inverse
  trig must implement the approximation locally or run on a host build.
- **No `msg_subscribe` yet**: Scripts can publish messages via
  `slm.msg_publish()` but cannot register a Lua callback as a subscriber.
  A Lua-defined pure-subscriber component requires callback-queue plumbing
  that has not landed yet (see audit in #152).
- **No Lua-defined tasks**: Task *introspection* is available via
  `slm.tasks()`, but `slm.task_create(fn)` / `slm.task_kill(id)` etc. have
  not been implemented. Scripts drive work through existing native components
  and hot-swap.

## Future Enhancements

- `slm.msg_subscribe(topic, callback)` — requires callback queuing design.
- `slm.task_*` — create/kill/pin Lua tasks; requires per-task Lua state or
  bytecode-trampoline design.
- `slm.model_load(path, name)` — generic ONNX loader from VFS (today only
  the built-in MNIST model can be loaded from Lua).
- Script-driven test automation (subset of the existing C unit tests expressed
  as Lua scripts).
- Configuration files in Lua.
