# Lua Scripting

SLM-OS embeds a Lua 5.4.7 interpreter. Scripts reach the kernel through one
global table, `slm`, whose functions are registered in
`kernel/src/lua_slm.c`.

## Shell commands

| Command | What it does |
|---------|--------------|
| `lua` | REPL on the safe surface |
| `lua -e "code"` | Runs the code; returns non-zero on a Lua error |
| `lua <file> [args...]` | Runs a script from the filesystem; `arg[0]` is the path, `arg[1]` on are the arguments |
| `lua-admin ...` | The same three forms on the admin surface |
| `admin` | Runs `/mnt/files/admin.lua`, the read-only admin TUI, on the safe surface ([`demo-admin.md`](demo-admin.md)) |

In `"code"`, write `\"` for a double quote, or use `'code'` when the code has
double quotes of its own.

```
slmos> lua -e "print(1+2)"
3
slmos> write /mnt/files/status.lua slm.print('Up: ' .. slm.uptime() .. ' ms')
slmos> lua /mnt/files/status.lua
Up: 12345 ms
```

The REPL leaves on `exit` or `Ctrl+D`; `Ctrl+C` cancels the current line. It
does not echo the value of an expression, so use `print(1 + 2)`. A line is at
most 255 characters.

A script file can be up to 32766 bytes. `lua_slm_dofile()` in
`kernel/src/lua_slm.c` reads it into a 32 KB page-allocator buffer and rejects
a larger file. When a script fails to load or stops with an error, `lua`
prints the error and then tries the path itself as Lua code, which prints a
second, unrelated syntax error; the first message is the real one.

## The safe and admin surfaces

`lua` builds its state with `lua_slm_newstate()`, which registers only
`slm_lib_safe` and `slm.camera`: read-mostly functions that several sessions
can use at the same time. `lua-admin` uses `lua_slm_newstate_admin()`, which
adds `slm_lib_admin`, the admin camera functions and `slm.hailo`. A function
that is not on the current surface is `nil`, so calling it fails with
`attempt to call a nil value`. `test_slm_safe_state_lacks_admin_bindings` in
`kernel/tests/test_lua.c` checks the boundary.

`lua-admin` holds the shell mutation lock, so only one session at a time
runs it or another mutating shell command. The lock is released while a script
waits in `slm.read_line()` or at the REPL prompt. Another session can change
global state during that wait, so a script must look up models, tasks and
other global state again after a prompt. An SSH client that accepts no output
for 60 s while `lua-admin` prints loses its session if another command waits for
the lock, and always if the output is that of an `slm prompt` which the script
started with `slm.shell_exec()` ([`ssh.md`](ssh.md)).

The split is not an authentication boundary: any shell session, including an
unauthenticated telnet session, can run `lua-admin`
([`security.md`](security.md)).

A Lua state lives for one command. The exception is the plain `lua` REPL in a
remote session, which keeps its globals until the session closes.

A script started from a telnet or SSH session ends when the client disconnects
(or `telnetd kick` ends its session). For one second it can still clean up:
`slm.try_getc()` and `slm.sleep()` raise `session closed`, and
`slm.read_line()` returns `nil`. After that second every Lua instruction raises
`session closed`, so a script that catches the error, or never reads input,
ends too. That holds for `__close` functions as well.

An `xpcall` message handler gets the error that `slm.try_getc()` or
`slm.sleep()` raises in the first second. It is not called for the later one,
which stops the script for good.

`__gc` functions (finalizers) that run when the script has ended may go on
until two seconds after the disconnect. Then the running one is stopped, and
those that have not started are dropped: Lua never calls them. SLM-OS frees
what the script and its session hold in any case: its memory, its
subscriptions, the file of an unfinished `xput`. What belongs to the whole
system stays as the script left it, as after any other script: loaded and
pinned models, model sessions, Hailo slots, tasks, servers and settings. A
script that must undo such a change should do it in the first second, not in a
finalizer.

Four limits remain:

- A call that is running in C code is not interrupted; the script ends when the
  call returns. `slm.sleep()`, the shell's `sleep` and `top`, and a model
  prompt return soon after the disconnect. Any other command that
  `slm.shell_exec()` started runs to its own end first, for example up to
  60 s for `bench idle-wakes 60000`, and `slm.model_preload_wait()` waits for
  the model or its timeout.
- A session's task that was pinned to a CPU other than 0 with `slm.task_pin()`
  goes on for as long as it runs a loop that calls no function.
- Over SSH, a script that reads no input ends about 1 to 3 minutes late if the
  client left more input unread than the server's 8 KB buffer and the data
  waiting behind it can take. The server does not see the disconnect then,
  until a keepalive probe is answered with a reset. A `kill` of the
  session's task ends the script sooner, but the session keeps one of the four
  SSH places until `sshd stop` (#1802), which ends all other SSH sessions too.
- A client whose network disappears sends no disconnect. Over SSH, a script
  that prints nothing then goes on for about 12 minutes, until keepalive gives
  up ([`ssh.md`](ssh.md)). Over telnet it goes on for ever (#1801). An idle
  session, or one whose script prints nothing for hours, stays open as long as
  its client answers.

Work that should outlive the session has to run in a Lua task, started with
`slm.task_create()` from `lua-admin`. It belongs to no session, so it goes on
after the client disconnects, and `slm.sleep()` does not raise in it:

```
slmos> lua-admin -e "print(slm.task_create('uptime_pub', function() while true do slm.msg_publish('/lua/uptime', tostring(slm.uptime())) slm.sleep(10000) end end))"
```

This prints the task's id and publishes the uptime every 10 s until
`kill <id>` ends the task.

## Language environment

- **Libraries:** base, `table`, `string` and `math`. `coroutine`, `utf8`,
  `io`, `os`, `package` and `debug` are not opened.
- **`print`** is `slm.print`, which writes to the current shell session.
- **Numbers are 32-bit** (`LUA_32BITS=1`): integers wrap at 2^31 and floats
  are single precision. `slm.uptime_us()` goes negative after about 35
  minutes and `slm.uptime()` after about 24.8 days. Cumulative counters and
  `*_ns` totals are truncated in the same way. Subtracting two readings still
  gives the right interval while that interval is below 2^31.
- **Math functions** are series approximations in `kernel/src/lua_stubs.c`.
  The inverse trigonometric functions (`math.asin`, `math.acos`, `math.atan`)
  are stubs that return `0.0` and print one `[WARN]` line on first use. A
  script that needs them has to bring its own approximation.
- **Memory:** all Lua states share one 1 MB heap (`LUA_HEAP_SIZE` in
  `kernel/src/lua_stubs.c`), which is reset when the last state closes.
  Each block carries the tag of the state that owns it, and a kill frees a
  Lua task's blocks by tag, in one pass over the heap with interrupts masked.
  The heap holds at most 21845 blocks; `test_lua_heap_release_time` measures
  the pass on a heap split that far: about 0.15 ms on a Pi 5 (pi-5-2,
  2026-12-16), 0.4 to 2.1 ms in QEMU on a loaded host.
  There is no quota per state, so one session's script can use up the heap.
  Another session's `lua` or `lua-admin` then fails with an error such as
  `Failed to create Lua state: not enough memory`, and its shell goes on
  (#1696).
- **No language-model functions.** `slm prompt`, `slm load` and the other
  language-model commands have no binding; `slm.shell_exec("slm ...")` on the
  admin surface runs them, with the output going to the shell session. The
  `slm.model_*` functions below are for ONNX models.

## Bindings

The "Surface" column says which command has the function: "safe" functions
are in both `lua` and `lua-admin`, "admin" ones only in `lua-admin`.

### System

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.print(...)` | safe | Print to the current shell session |
| `slm.uptime()` | safe | Milliseconds since boot |
| `slm.uptime_us()` | safe | Microseconds since boot (see the 32-bit note above) |
| `slm.version()` | safe | `"SLM-OS <version>"` |
| `slm.mem_stats()` | safe | `{total_kb, free_kb, used_kb}` |
| `slm.vmm_stats()` | safe | `{l1_tables, l2_tables, blocks_mapped, bytes_mapped}`; `nil` on x86-64 |
| `slm.cpu_count()` | safe | Number of CPUs |
| `slm.cpu_id()` | safe | CPU the script is running on |
| `slm.cpu_info()` | safe | `{online_count, total_count, current_cpu, cpus = {{id, isolated, ticks, schedules}, ...}}` |
| `slm.ipc_stats()` | safe | `{queue_count, buffer_count, msgs_sent, msgs_recv}` |
| `slm.sleep(ms)` | safe | Sleep; dispatches pending message callbacks before and after. Raises `session closed` when the client is gone |
| `slm.yield()` | safe | Yield the CPU; dispatches pending message callbacks |
| `slm.shell_exec(cmd)` | admin | Run a shell command line; returns its status (-1 on failure, such as an `slm launch` whose KV cache doesn't fit) |

Constants, generated from `version.txt` and git at build time:

| Constant | Value |
|----------|-------|
| `slm.VERSION` | Semantic version, without the `"SLM-OS "` prefix |
| `slm.BUILD_STAMP` | UTC build time as 14 digits, `YYYYMMDDhhmmss` |
| `slm.BUILD_SHA` | Short git SHA, with `-dirty` when the tree had uncommitted changes |

### Session input

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.read_line()` | safe | Read one line from the session; `nil` when the session closed |
| `slm.try_getc()` | safe | One character without waiting, or `nil`; for live dashboards. Raises `session closed` when the client is gone and its input is read |
| `slm.term_size()` | safe | `{cols, rows, term}`; 80x24 when the client sent no window size |

### Tasks

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.tasks()` | safe | Array of `{id, name, state, cpu, priority}` |
| `slm.task_create(name, fn)` | admin | Run `fn` in a new kernel task; returns the task id (≥ 1) or `nil` |
| `slm.task_kill(id)` | admin | Kill a task; `true` when it was killed and its slot reclaimed |
| `slm.task_set_priority(id, prio)` | admin | Priority 0 (idle) to 7 (critical); returns a boolean |
| `slm.task_pin(id, cpu)` | admin | Pin to a CPU; a negative `cpu` clears the pin; returns a boolean |
| `slm.task_migrate(id, cpu)` | admin | Move a task that is not running; `false` if it runs, is pinned elsewhere or was between two run queues (retry) |

`task_create` copies `fn` as bytecode into a fresh state, so `fn` can't use
upvalues or globals of the creating script. The new task has the **safe**
surface only. The name is cut at 31 characters, the priority is NORMAL, and
at most 16 Lua tasks exist at once (`LUA_TASK_MAX_CTX`). The id is valid when
the call returns, but the task can already have finished on another CPU by
then. Task ids only grow and are not slot numbers.

`task_kill` uses the kernel's `task_kill()`, as the shell's `kill` does. A
blocked task is taken out of its wait and a queued one off its run queue; a
running one stops the next time it enters the scheduler. The call waits for
that for up to 1 s and returns `false` if the task is still running then. It
also refuses an unknown or finished id, the calling task, the idle tasks and a
task that holds a `pi_mutex`. A task inside an SLM prompt is asked to stop and
ends once the prompt has given back what it held, as for the shell's `kill`
(#1636). If the prompt has not stopped after 20 s (5 s for a session on
the CPU path), the task is killed by force and the call returns `true`; the
prompt's session then needs a reload (`slm close`, `slm launch`), as
[`shell.md`](shell.md) describes for `kill` (#1641).

A killed Lua task gives back its context slot, its Lua memory and its message
subscriptions (#1555), but none of its Lua code runs after the kill: `__gc`
finalizers and `__close` variables are dropped, not called. A script that has
something to finish has to let `fn` return. The kill can return just before
the release, when another CPU reclaims the task.

The release covers those three things only. A binding that was running when the
task was killed does not finish, so temporary pages it had allocated stay
allocated, and a lock other than a `pi_mutex` that it held stays held (#1500).

`task_pin` and `task_migrate` return `false` for a CPU that is not running
(#1692), and leave the task and its pin as they were. `task_pin` also returns
`false` for other bad arguments, and when the pin was recorded but the task
stayed between two run queues for 100 ms and was not moved
(`SCHED_AFFINITY_TRANSIT_US`).

### Components

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.component_count()` | safe | Number of registered components |
| `slm.component_list()` | safe | Array of `{name, version, type, priority, state, task_id, index}` |
| `slm.component_find(name)` | safe | Index or `nil` |
| `slm.component_run(name)` | admin | Start a built-in component; index or `nil` |
| `slm.component_hot_swap(old, new)` | admin | Stop a component, start another in its place and keep its subscriptions; index or `nil` |
| `slm.component_hot_swap_stateful(old, new)` | admin | The same with state transfer; `sensor_monitor` is the only component that exports state |

### Messages

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.msg_publish(topic, data)` | safe | Publish; returns the number of subscribers that took the message |
| `slm.msg_publish_priority(topic, data, prio)` | safe | The same with a priority, 0 (normal) to 255 |
| `slm.msg_subscribe(topic, fn)` | safe | Call `fn(topic, data)` for each message; returns a handle (≥ 1), or `nil` if none is free or in a finalizer that runs when the script has ended |
| `slm.msg_unsubscribe(handle)` | safe | `true`, or `false` if this script has no subscription with that handle |
| `slm.msg_drain()` | safe | Dispatch pending callbacks now |
| `slm.telemetry_publish(topic, data)` | safe | Alias of `msg_publish` |
| `slm.telemetry_subscribe(topic, fn)` | safe | Alias of `msg_subscribe` |
| `slm.telemetry_unsubscribe(handle)` | safe | Alias of `msg_unsubscribe` |

A topic is at most 15 characters and a payload at most 511 bytes. A topic that
ends in `*` subscribes to every topic with that prefix, for example
`"tel.*"`. Callbacks don't run concurrently with the script: they run inside
`msg_drain`, `yield`, `sleep`, `read_line` and `try_getc`. A callback error is
logged and the next message is handled. If the Lua heap is too full to pass a
message to a callback, that callback misses it, with the same log line. All Lua
states together can hold 32 subscriptions (`LUA_MSG_MAX_SUBS`).

A callback may call any of these functions, `yield` and `sleep` included. They
do their own work, but deliver nothing: no other callback of the same script
runs until the current one has returned (#1697). Messages that arrive meanwhile
wait and are delivered next, unless the callback runs longer than the 5 s that a
publisher waits for room in the mailbox: then its message is dropped and not
counted. It follows that:

- a callback must not wait for a message that another callback receives; that
  wait never ends;
- a message is acknowledged when its last callback has returned, so a callback
  that sleeps keeps the publisher waiting too;
- a callback that publishes to its own topic does not get that message, and the
  returned number does not count it: the mailbox still holds the current one.

`msg_publish` waits for every other subscriber: up to 5 s for room in its
mailbox and up to 5 s for its acknowledgement. It does not wait for a
subscription of its own script; that callback runs at the next dispatch point.
The router is described in
[`ipc.md`](ipc.md#topic-based-pubsub-message-router).

### Scheduler

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.sched_policy()` | safe | Name of the active policy, for example `"heuristic"` |
| `slm.sched_policy_list()` | safe | Array of `{name, active}` |
| `slm.sched_stats()` | safe | `{task_count, ready_count, context_switches, timer_ticks, policy}` |
| `slm.sched_set_policy(name)` | admin | Switch policy; `false` for an unknown name |
| `slm.ai_sched_stats()` | safe | `{policy, decisions, fallbacks, avg_latency_ns, histogram}` |
| `slm.ai_sched_decision(id)` | safe | Last AI decision for a task: `{core, priority_adj, preempt, raw}` |
| `slm.sched_decision_rate()` | safe | Live decision rate and latency; `nil` unless `ai_mlp`, `ai_ppo` or `ai_hailo` is active |
| `slm.sched_model_status(kind)` | admin | Status of one policy-model kind |
| `slm.sched_model_load(kind, path)` | admin | Stage a model blob from a file; returns a boolean |
| `slm.sched_model_activate(kind)` | admin | Make the staged blob active; returns a boolean |
| `slm.sched_model_rollback(kind)` | admin | Swap the active blob with the previous one; returns a boolean |
| `slm.sched_model_clear(kind)` | admin | Drop all three slots; returns a boolean |
| `slm.sched_aitrace_stats()` | safe | `{enabled, used, total, dropped, dump_size}` |
| `slm.sched_aitrace_start()` | admin | Start recording AI decisions |
| `slm.sched_aitrace_stop()` | admin | Stop recording |
| `slm.sched_aitrace_clear()` | admin | Empty the trace buffer |
| `slm.sched_aitrace_dump(path)` | admin | Write the trace to a file; bytes written or `nil` |

In a build without the AI scheduler (`AI_SCHED=OFF`) `ai_sched_stats` and
`ai_sched_decision` return `nil` and the five `sched_aitrace_*` functions
don't exist. The trace format is in
[`sched-trace-format.md`](sched-trace-format.md).

In `ai_sched_decision`, `priority_adj` is 0 lower, 1 keep, 2 raise, `preempt`
is 0 or 1 and `raw` is the packed action. The result is `nil` when the AI
policy has never placed the task.

Policy-model kinds are `"mlp"`, `"ppo"`, `"xgboost"`, `"config"`,
`"thresholds"` and `"rebalance"`. The status table is
`{kind, state, has_staged, has_active, has_rollback, staged?, active?, rollback?}`
with `state` one of `empty`, `staged`, `active`, `rolled_back`. `rollback`
keeps the displaced blob, so a second one undoes the first; it fails when
there is no previous blob or a reader still holds a slot.

### Eviction

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.eviction_policy()` | safe | Display name of the active policy, for example `"LRU"` |
| `slm.eviction_stats()` | safe | `{enabled, policy, weight_evictions, workspace_evictions, weight_allocated, weight_total, workspace_allocated, workspace_total, snapshot_candidates, expert_weights_bp}` |
| `slm.eviction_decision_rate()` | safe | Live decision rate and latency |
| `slm.eviction_set_policy(name)` | admin | Switch policy; returns a boolean |
| `slm.eviction_model_status(kind)` | admin | Status of one model kind, in the form of `sched_model_status` |
| `slm.eviction_model_load(kind, path)` | admin | Stage a blob from a file; returns a boolean |
| `slm.eviction_model_activate(kind)` | admin | Make the staged blob active; returns a boolean |
| `slm.eviction_model_rollback(kind)` | admin | Swap the active blob with the previous one; returns a boolean |
| `slm.eviction_model_clear(kind)` | admin | Drop all three slots; returns a boolean |

`eviction_set_policy` takes the names in `make_policy_by_name()` in
`runtime/src/mm/eviction/registry.rs`: `lru`, `lfu`, `arc`, `slm`, `xgboost`,
`mlp`, `cacheus`, `cacheus_all5` and `first_candidate`. Model kinds are
`"xgboost"`, `"mlp"` and `"cacheus_config"`. `expert_weights_bp` holds the
CACHEUS expert weights in basis points. In a kernel built with
`DISABLE_EVICTION=ON` these functions return `nil` or `false`.

### Models and inference

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.model_stats()` | safe | `{weights = {...}, workspace = {...}}`, each `{total_blocks, free_blocks, allocated_blocks, shared_blocks, peak_usage}` |
| `slm.model_list()` | safe | Array of `{index, name, format, params, weight_size, nodes}` |
| `slm.model_info(index)` | safe | `{index, name, format, params, weight_size, workspace_size, nodes, inputs, outputs}` or `nil` |
| `slm.model_find(name)` | safe | Index or -1 |
| `slm.model_engines()` | safe | Array of `{name, kind, state, summary}` for the engine registry |
| `slm.model_meta(name)` | safe | `{name, kind, size, sha256, uploaded_ts_ms}` from the model's `.meta` file, or `(nil, rc)` |
| `slm.infer_stats()` | safe | `{total, total_ns, min_ns, max_ns, last_ns, errors}` |
| `slm.inference_rate()` | safe | Live call rate and latency |
| `slm.infer_batch_status()` | safe | Batching counters, see below |
| `slm.model_load(path[, name])` | admin | Load an ONNX file; index, -2 if its weights are in a separate file (not supported), or -1; if the file was refused, a second value gives the reason (below). Without `name`, the file name without its extension; a `name` over 127 characters is a Lua error |
| `slm.model_load_mnist()` | admin | Load the built-in MNIST model; index or -1 |
| `slm.model_preload(name)` | admin | Load in a background task, as the shell's `model preload`: `"mnist"` or a path; 0 if it loads or is loaded, else -1 |
| `slm.model_preload_wait(name[, timeout_ms])` | admin | Wait (default 5000 ms); index, -1 nothing to wait for, -2 timeout, -3 load failed or was killed |
| `slm.model_launch(name)` | admin | Launch through the engine registry (`raw` and `mnist` engines); id or `(nil, rc)` |
| `slm.model_swap(index, path[, name])` | admin | Replace a loaded model; 0 or a negative code, see below. `name` as for `model_load` |
| `slm.model_pin(index)` | admin | Protect from eviction; 0 or -1 |
| `slm.model_unpin(index)` | admin | Allow eviction again; 0 or -1 |
| `slm.model_infer(index)` | admin | Run on an all-zero input; predicted class or -1 (a smoke test) |
| `slm.model_infer_bytes(index, bytes)` | admin | Run on fp32 input bytes; `(logits_bytes, argmax)` or `(nil, rc)` |
| `slm.model_infer_file(index, path)` | admin | The same with the input read from a file |
| `slm.model_bench(index[, iters])` | admin | Benchmark (default 10 runs), printed to the console; 0 or -1 |
| `slm.infer_batch_mode(mode)` | admin | `"on"` or `"off"` (default); returns the resulting mode as a boolean |
| `slm.infer_batch_config(t)` | admin | `t = {size=, timeout_us=}`; returns the applied values |
| `slm.infer_stress(n[, iters])` | admin | Run `n` (1..32) concurrent MNIST workers, 50 iterations each by default; returns a results table |

Up to 8 models can be loaded. `model_swap` keeps the slot, its pin and its
GPU setting. Inferences already running finish on the old weights. It returns
-1 for a bad argument or a read error, -2 for an empty slot, -3 when the
slot's backend can't swap, -4 when the new file can't be parsed or
allocated, and -5 when its weights are in a separate file.

When the loader refuses a file, `model_load` and `model_swap` (-4 and -5)
return the reason as a second value; it is nil in all other cases:

```lua
local idx, why = slm.model_load("/mnt/files/big.onnx")
if idx < 0 then print(why) end  -- weights take 3.1 MB, the limit is 2 MB per model
```

A model can have at most 2 MB of weights, and arithmetic operators take FP32 and
FP16 weights only ([`onnx-support.md`](onnx-support.md#limits)).

`model_infer_bytes` input is little-endian fp32, a multiple of 4 bytes and at
most 32 KB (3,136 bytes for MNIST). Decode the result with
`string.unpack("<f", logits, 1 + 4*i)`.

`infer_batch_config` accepts `size` 1..32 (default 8) and `timeout_us`
100..100000 (default 5000). A missing field or 0 keeps the current value, a
timeout of 1 to 99 is raised to 100, and any other value outside the range is
a Lua error. `infer_batch_status` returns `{enabled, batch_size, timeout_us,
queue_depth, total_submitted, completed, failed, batches_dispatched,
batches_full, batches_timeout, bypassed_deadline, singleton_dispatches}`.

`infer_stress` needs MNIST loaded. Its table has `{n_workers,
iters_per_worker, success, errors, wall_us, min_us, avg_us, max_us,
req_per_s, batches_dispatched, batches_full, batches_timeout,
bypassed_deadline, singleton_dispatches, partial_spawn}`.

### GPU

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.gpu_status()` | safe | `{available, name, device, compute_ready, unified_memory, memory_size}`; only `available` without a driver |
| `slm.gpu_use_get(consumer)` | safe | Whether a consumer may use the GPU; `nil` for an unknown name |
| `slm.gpu_use_status()` | safe | `{sched, eviction, inference, gpu_ready, last_change_ms = {...}}` |
| `slm.gpu_use_set(consumer, on)` | admin | `true`, or `(false, reason)` |
| `slm.gpu_set_mnist_input(bytes)` | admin | Set the input of the GPU MNIST pipeline; 0 or a negative code |
| `slm.gpu_set_mnist_input_fill(bits, n)` | admin | Fill that input with `n` copies of one fp32 bit pattern |
| `slm.gpu_run_mnist()` | admin | Run the pipeline; `(logits_bytes, argmax)` with 10 fp32 values, or `(nil, rc)` |

Consumers are `"sched"`, `"eviction"` and `"inference"`; all three are off at
boot. `true` from `gpu_use_set` means the setting was accepted, not that the
active policy has a GPU path
([`design/admin-telemetry-suite.md`](design/admin-telemetry-suite.md)).

### Telemetry

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.telemetry_stats()` | safe | `{eviction = {topic, published}, inference = {topic, published}, total_published}` |
| `slm.latency_histogram(consumer)` | safe | `{consumer, buckets, total, min_ns, max_ns, p50_ns, p90_ns, p99_ns}` or `nil` |

`buckets` maps the lower bound of each non-empty bucket, as a string in
nanoseconds, to its count. The three `*_rate` functions return
`p50_latency_ns`, `p90_latency_ns`, `p99_latency_ns`, `min_latency_ns`,
`max_latency_ns` and `avg_latency_ns` beside these fields:

| Function | Fields |
|----------|--------|
| `sched_decision_rate` | `policy, decisions_per_s, fallback_rate, total_decisions, total_fallbacks, total_ns` |
| `eviction_decision_rate` | The same without `policy` |
| `inference_rate` | `calls_per_s, errors_per_s, total_calls, total_errors, total_ns` |

The `tel.*` topics these numbers go with are listed in
[`design/admin-telemetry-suite.md`](design/admin-telemetry-suite.md).

### Network daemons

These functions exist only in builds with networking.

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.telnetd_status()` | safe | `{running, port, accepted, active, max}` |
| `slm.telnetd_sessions()` | safe | Array of `{id, peer_ip, peer_port, connected_at}` |
| `slm.telnetd_start([port])` | admin | Start the telnet shell (default port 2323); status code |
| `slm.telnetd_stop()` | admin | `true` if it was running |
| `slm.telnetd_kick(id)` | admin | Close a session; `true` if found |
| `slm.telemetryd_status()` | safe | `{running, port, active, opened, closed, max, samples_dequeued, samples_delivered, samples_dropped, accept_rejects}` |
| `slm.telemetryd_sessions()` | safe | Array of `{id, peer_ip, peer_port, connected_at, samples_sent, bytes_sent, drops, filter}` |
| `slm.telemetryd_start([port])` | admin | Start the telemetry feed (default port 2325); status code |
| `slm.telemetryd_stop()` | admin | `true` if it was running |
| `slm.telemetryd_kick(id)` | admin | Close a session; `true` if found |
| `slm.http_get(url, dest[, sha256])` | admin | Download to a file, optionally checking the hash; result table, or `nil` and a message |

`peer_ip` is an integer in network byte order. The `http_get` table has
`{status, bytes_received, content_length, httpc_result, lwip_err,
hash_checked, hash_verified, sha256, dest}`. A `content_length` of
`0xFFFFFFFF` means that the server gave none; only the hash then shows that
the file is complete ([`networking.md`](networking.md#http)).

### Hailo NPU

The Hailo work is shelved, and inference on the NPU does not complete
([`hailo.md`](hailo.md)). The table exists on
the admin surface of every ARM64 build; on x86-64 `slm.hailo` is `nil`.
Without the hardware, `status` reports `available = false`, `load` and `infer`
return `nil`, and `unload` returns `false`.

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.hailo.status()` | admin | `{available}`, plus `{name, slots_in_use, slots_max}` when present |
| `slm.hailo.load(path)` | admin | Load a HEF file (at most 64 MB); handle (≥ 0) or `nil` |
| `slm.hailo.infer(handle, bytes)` | admin | Run on an input tensor of the model's exact size; output bytes or `nil` |
| `slm.hailo.unload(handle)` | admin | Release the slot; returns a boolean. A slot stays taken until this call or a restart, also when the script has ended (#1786) |

### Camera capture

`slm.camera` is on both surfaces; its sensor settings, and running inference
on a captured frame (`slm.model_infer_bytes`), need `lua-admin`. The only lab
board with a camera is jetson-nano-1.

Backends recognised:

| Name | Status | Notes |
|------|--------|-------|
| `"mock"` | Always reachable when the kernel is built with `MOCK_CAMERA_FRAME=ON` (default). | Returns a baked-in 1640×1232 RAW10 RGGB frame produced from a single MNIST test digit at build time. Used for QEMU CI coverage. |
| `"imx219-0"` | Jetson Orin Nano builds only (`-2` elsewhere). | The IMX219 on the dev kit's camera connector: one fresh 1640×1232 T_R16 capture per `open` / `capture` call through the RCE (PRs #813, #814). Hardware details: [`jetson-camera.md`](jetson-camera.md). |
| `"imx219-1"` | Not implemented. | Reserved for the second connector; `open()` returns `(nil, -1)`. |

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.camera.open(name)` | safe | Capture one frame from `name` and return a handle table `{name, capture, close}`, or `(nil, rc)` on failure with the `camera_open` code: `-1` unknown name, `-2` backend not built, `-3` capture failed, `slm.camera.ERR_NOT_POWERED` (`-4`) the camera's I2C controller (cam_i2c) is not powered, so the capture was refused before any sensor I2C or RCE access. The returned table is method-callable (`cam:capture()`, `cam:close()`). |
| `slm.camera.capture(arg)` | safe | Procedural form. `arg` is the camera name (string) OR a handle table whose `.name` field is read — so `cam:capture()` works through Lua's `a:b()` sugar. Captures a fresh frame and returns `(frame_id, width, height, bayer)`, or `(nil, rc)` with the same codes as `open` (`-1` also for a bad argument). `frame_id` names the captured buffer for `preprocess_mnist`; only `0` is valid. `bayer` is `0` for RGGB. |
| `slm.camera.close(arg)` | safe | Procedural form. Returns `true`. Neither backend owns per-handle state; the IMX219 capture session stays open (see `imx219_session_reset`). |
| `slm.camera.preprocess_mnist(frame_id, width, height, bayer [, name [, invert [, center_crop [, normalize_mode]]]])` | safe | Decode a frame of `name` (default `"mock"`) into 3,136 bytes of fp32 in `[0, 1]` suitable for `slm.model_infer_bytes`. For `"imx219-0"` it captures a fresh frame. Pipeline: centred crop (1232×1232, or 616×616 with `center_crop`) → green-channel-only Bayer extract → box-average to 28×28 → integer-only IEEE 754 normalise, inverted with `invert`. `invert` and `center_crop` default to the backend's recommendation (mock: off; imx219: on, PR #827). `normalize_mode` is one of the `NORMALIZE_*` / `FLATFIELD_*` constants (default `NORMALIZE_NONE`); the flat-field modes need a stored reference and `center_crop` (PR #836). Returns the bytes string on success; `(nil, rc<0)` on error: `-1` bad `frame_id`, `-2` the frame could not be produced, `-3` `(w, h, bayer)` don't match the frame. |
| `slm.camera.flatfield_capture([name])` | safe | Capture one frame (default `"imx219-0"`; `"mock"` seeds a uniform reference for testing) and store its 28×28 per-block green sums as the flat-field reference. Returns `0`, a `camera_open` code, or a `camera_flatfield_capture` code. |
| `slm.camera.flatfield_clear()` / `slm.camera.flatfield_valid()` | safe | Drop the stored reference / `true` if one is stored. |
| `slm.camera.flatfield_get(i, j)` / `slm.camera.flatfield_anchor(mode)` | safe | One cell of the reference, or the anchor scalar of a `FLATFIELD_*` mode; `nil` out of range or with no reference. |
| `slm.camera.bayer_stats([name])` | safe | Per-Bayer-channel statistics of the last frame `name` (default `"imx219-0"`) produced, without capturing again (#1235). Returns a table keyed `R`, `Gr`, `Gb`, `B`, each `{count, mean_milli, var_milli, min, max, hist = {16 bins}, zeros, zero_rows, zero_row_min, zero_row_max, zero_col_min, zero_col_max}` over the 10-bit samples (mean and variance in thousandths; the kernel Lua is 32-bit; zero ranges are `-1` with no zero sample), or `(nil, rc)`. |
| `slm.camera.imx219_capture_status()` | safe | The RCE `capture_status` of the last capture request, successful or not (#1235): `{status, err_data, notify_bits, frame_id, sof_ts, eof_ts, sof_eof_ns, sof_us31, flags, src_stream, vc}`. `err_data`, `notify_bits`, `sof_ts`, `eof_ts` and `flags` are `"0x..."` strings. `nil` when the last request got no status (always off Jetson). |

Constants: `NORMALIZE_NONE`, `FLATFIELD_CENTER`, `FLATFIELD_MAX`,
`FLATFIELD_MID_EDGE`, `FLATFIELD_DIM` (28), `ERR_NOT_POWERED` (`-4`) and
`IMX219_ERR_NOT_POWERED` (`-6`).

Admin-only additions (`lua-admin`):

| Function | Surface | Description |
|----------|---------|-------------|
| `slm.camera.imx219_set_gain(analog, digital)` / `slm.camera.imx219_get_gain()` | admin | Analog gain 0..255, digital gain 0..0xFFFF (sensor cap 0x0FFF); PR #827. |
| `slm.camera.imx219_set_exposure(lines)` / `slm.camera.imx219_get_exposure()` | admin | Coarse exposure in lines, 0..0xFFFF. |
| `slm.camera.imx219_session_reset()` | admin | Close the capture session, clear a wedged cam_i2c state and mark the bus unpowered, so the next capture brings the controller up again (the cam_i2c cold run); this also recovers a controller that faulted mid-session. It also stops waiting for replies the camera firmware still owes to requests that timed out (#1874), whether or not a session was open; for a capture, only once the firmware confirms that its VI channel is halted. Each close leaks one RCE VI channel until power-cycle (the pool holds about 35). Returns `true` if a session was open. |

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

Frame bytes are not exposed to Lua because the 1640×1232 RAW10 frame is
2.5 MB — well above the Lua heap cap. `preprocess_mnist` therefore reads
the bytes through the kernel-side `frame_id`.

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

## Example: subscriptions

```lua
local h = slm.msg_subscribe("tel.*", function(topic, data)
    slm.print(topic, data)
end)
for i = 1, 5 do slm.sleep(1000) end   -- callbacks run around each sleep
slm.msg_unsubscribe(h)
```

The scripts written to `/mnt/files/` at boot, which show most of the
bindings, are described in [`demo.md`](demo.md).

## Implementation

Lua is a separate static library because it needs floating point, while the
kernel is built without it (`-mgeneral-regs-only` on ARM64, `-mno-sse` on
x86-64).

| Part | Path |
|------|------|
| Interpreter | `kernel/lib/lua/src/` |
| Bindings, states, script loading, REPL | `kernel/src/lua_slm.c` |
| Shell commands | `kernel/src/lua_shell.c` |
| C library functions and the Lua heap | `kernel/src/lua_stubs.c` |
| `setjmp` / `longjmp` for error recovery | `kernel/arch/arm64/setjmp.S`, `kernel/arch/x86_64/setjmp.S` |
| Build options (`LUA_32BITS`, `LUA_USE_C89`, `LUAI_MAXSTACK=15000`) | `CMakeLists.txt`, target `lua` |
| Tests (ARM64 test kernels) | `kernel/tests/test_lua.c` |

Implicit function declarations are errors in this library. On Jetson the heap
is above 2 GB, and a call without a prototype truncated a returned pointer
(#1199).

To add a binding, write the C function in `kernel/src/lua_slm.c` and register
it in `slm_lib_safe` if concurrent sessions can call it safely, or in
`slm_lib_admin` if it changes global state. Add it to the tables above and to
the [fact sheet](fact-sheets/lua.md).

## Limitations

- `dofile` and `loadfile` from the base library always fail: `fopen()` is a
  stub. `lua <file>` is the only way to run a file.
- Lua can't read or write files directly. `slm.shell_exec` with the `cat` and
  `write` commands is the workaround on the admin surface.
- Scripts can't define a component; they can run and replace the built-in ones.
- A camera frame is too large for the Lua heap, so frame bytes stay in the
  kernel and scripts see only derived data.

*Last updated: 23 December 2026*
