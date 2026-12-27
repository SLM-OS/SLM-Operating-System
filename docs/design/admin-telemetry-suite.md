# Admin and Telemetry Suite

What was built so that a running SLM-OS can be observed and steered from a
shell: per-consumer GPU switches, decision-rate and latency figures, a live
telemetry feed with a network bridge, a model-launch registry, and a Lua
screen that shows it all.

**Status:** built (milestones M1 to M6, #413, #415 to #419, April 2026). This
page describes the code as it is. It replaced the design specification, whose
text is in git history before December 2026; code comments that cite "spec §N"
refer to it, and the section numbers are kept. What was specified and not
built is in §14. A hands-on walkthrough is [`../demo-admin.md`](../demo-admin.md).

---

## 1. What it provides

| Need | Where |
|---|---|
| Turn GPU use on or off for scheduling, eviction or inference | `gpu use`, §9 |
| Rates and latency percentiles per consumer | §6.2, §8 |
| A live event feed, in the kernel and over TCP | §7 |
| Launch a model by name | `model launch`, §10 |
| One screen for all of it | `admin`, §11 |

## 2. Limits by design

- There is one scheduler policy and one set of GPU switches for the whole
  system, not one per task or tenant.
- Nothing is authenticated. The telnet shell and the telemetry feed trust the
  network they are on ([`../security.md`](../security.md)).
- Telemetry is not stored. A sample nobody receives is lost.
- The suite doesn't bring up the GPU. It uses the GPU if the boot did
  ([`../gpu.md`](../gpu.md)).

## 3. Code

| Part | Path |
|---|---|
| GPU switches | `kernel/include/gpu_consumer.h`, `kernel/src/gpu_consumer.c` |
| Latency histogram, rate | `kernel/include/latency_hist.h`, `kernel/include/rate_ewma.h` |
| Event recording and publishing | `kernel/include/admin_telemetry.h`, `kernel/src/admin_telemetry.c` |
| TCP feed | `kernel/include/tcp_telemetry_server.h`, `kernel/src/tcp_telemetry_server.c` |
| Engine registry | `kernel/include/model_engine.h`, `kernel/src/model_engine.c` |
| Lua functions | `kernel/src/lua_slm.c` |
| Screen | `scripts/admin.lua` |
| Message bus | `runtime/src/msg_router.rs` |

## 4. How it fits together

```
 scheduler (AI policies)   eviction registry   model_infer (Lua, shell)   net_poll, 1 Hz
        │                        │                       │                     │
        ├── histogram + rate ────┴───────────────────────┘                     │
        │        └─► slm.*_rate(), slm.latency_histogram(), admin screen       │
        │                                                                      │
        └── msg_router_publish_nowait("tel.…") ◄───────────────────────────────┘
                 ├─► Lua callbacks (slm.telemetry_subscribe)
                 └─► telemetryd ─► TCP clients
```

Two surfaces come from each decision: a running histogram and rate that can be
read at any time, and an event that goes out only to whoever is subscribed.

## 5. Shell commands

| Command | Function |
|---|---|
| `gpu use [status]`, `gpu use <sched\|eviction\|inference> on\|off` | The switches of §9 |
| `gpu tier [status\|auto\|hmma\|simt\|fp32\|cpu]` | Preferred GPU kernel for the MNIST inference path (#664) |
| `telemetry [stats\|list-topics]` | Publish counts of `tel.evi` and `tel.inf` (the other four topics aren't listed) |
| `telemetry server [start [port]\|stop\|status\|sessions\|kick <id>]` | The TCP feed of §7.4 |
| `sched stats [gpu-reset]`, `eviction stats [gpu-reset]` | Policy counters, GPU dispatch counts and times |
| `sched policy <name>`, `eviction policy <name>` | Switch policy. There is no backend option: the GPU switch and the policy decide |
| `model launch <name>`, `model engines`, `model meta <name>` | §10 |
| `model use-gpu <name\|idx> on\|off` | Per-model GPU switch, below the `inference` switch |
| `admin` | §11 |

## 6. Lua functions

Full table with the safe and admin surfaces: [`../lua.md`](../lua.md#bindings).

### 6.1 GPU switches

`slm.gpu_use_set(consumer, on)` (admin), `slm.gpu_use_get(consumer)` and
`slm.gpu_use_status()`. `gpu_use_set` returns `true`, or `false` and a reason.
A warning on success (§9.1) is shown by the shell command but not returned to
Lua.

### 6.2 Rates and latencies

| Function | Covers | Returns `nil` |
|---|---|---|
| `slm.sched_decision_rate()` | `ai_mlp`, `ai_ppo`, `ai_hailo` | for any other active policy |
| `slm.eviction_decision_rate()` | all eviction decisions | |
| `slm.inference_rate()` | all recorded inferences as one series, not per model | |
| `slm.latency_histogram(consumer)` | `"sched"`, `"eviction"` or `"inference"` | when there is no data source |

"Recorded inferences" are the ones started by `slm.model_infer*` and by the
shell's `model infer` and `model infer-file`. Scheduler and eviction models,
batched requests, `model bench` and language models are not counted.

### 6.3 Policies

`slm.sched_policy_list()`, `slm.sched_set_policy(name)` and
`slm.eviction_set_policy(name)`.

### 6.4 Models

`slm.model_engines()`, `slm.model_meta(name)` and, on the admin surface,
`slm.model_launch(name)` (§10).

### 6.5 Telemetry

`slm.telemetry_publish`, `_subscribe` and `_unsubscribe` are aliases of the
`slm.msg_*` functions, so payloads are strings. `slm.telemetry_stats()`
returns the publish counts of `tel.evi` and `tel.inf`. `slm.telemetryd_*`
controls the TCP feed.

## 7. Telemetry feed

### 7.1 Topics

Every topic starts with `tel.`, so `tel.*` matches them all. A payload is one
line of ASCII `key=value` pairs, under 64 bytes.

| Topic | When | Payload |
|---|---|---|
| `tel.evi` | each eviction decision | `dt=<ns> fb=0` |
| | an evicted block was needed again | `fb=1` (no `dt`) |
| `tel.inf` | each recorded inference (§6.2) | `dt=<ns> ok=<0\|1>` |
| `tel.aix` | each `ai_mlp`, `ai_ppo` or `ai_hailo` decision | `p=<m\|p\|h> c=<core> pa=<0..2> pe=<0\|1> dt=<ns> fb=0` |
| | the same, when it fell back to the heuristic | `p=<m\|p\|h> dt=<ns> fb=1` |
| `tel.cpu` | 1 Hz | `c0=<load%> c1=<load%> ...` |
| `tel.stl` | 1 Hz | `att=<n> ok=<n> stl=<n> emp=<n> fll=<n>`: work-stealing counters since the last sample, all CPUs |
| `tel.mem` | 1 Hz | `fp=<n> tp=<n> wev=<n> xev=<n>`: free and total pages, and weight and workspace evictions since the last sample |

In `tel.aix`, `pa` is 0 lower, 1 keep, 2 raise, and `pe` is the policy's
preempt bit. `p=?` would mark an unknown policy id. `ai_xgb` and the heuristic
publish nothing. The rate is that of scheduling decisions, so it can be high.

The 1 Hz topics come from `admin_telemetry_periodic_pump()`, which
`net_poll()` calls; they need a build with networking. The first call only
records a baseline.

### 7.2 Delivery

All of these use `msg_router_publish_nowait()`: a publisher never waits. Each
subscription holds one unread message, so a subscriber that is behind misses
samples. The scheduler publishes from its own path, where waiting would stop
the kernel.

### 7.3 Counters

The published counts in `telemetry stats` and `slm.telemetry_stats()` count
publish attempts, whether or not anyone was subscribed. Delivery is counted
per TCP session (`telemetry server sessions`).

### 7.4 Network feed (`telemetryd`)

`telemetryd` sends the feed to TCP clients, so a host program can read it
without a shell session. Default port **2325**, up to 4 clients, plain text,
one line per sample:

```
# SLM-OS telemetryd v1
# subscribe with: SUB <pattern>
# default filter: tel.*
tel.cpu seq=1 ts=120000 c0=42 c1=99 c2=18 c3=7
tel.mem seq=3 ts=120000 fp=10240 tp=12000 wev=0 xev=0
tel.aix seq=4 ts=120010 p=m c=2 pa=1 pe=0 dt=8421 fb=0
```

A sample line is `<topic> seq=<n> ts=<ms> <payload>`. Lines that start with
`#` are comments.

A client may send, one per line:

- `SUB <pattern>` sets this client's filter (at most 15 characters, `*` at the
  end matches a prefix);
- `BYE` closes the connection;
- anything else is answered with `# unknown: ...`.

**Design.** One router subscription on `tel.*` (component slot 49) serves all
clients. `tcp_telemetry_server_poll()`, called from `net_poll()`, moves
messages into a 4 KB ring per client. When a ring is full the oldest whole
lines are dropped, so a client never sees a partial line and a slow client
affects only itself.

**Control.** `telemetry server ...` in the shell, `slm.telemetryd_*` in Lua.
It doesn't start at boot unless the kernel is built with
`NET_TELEMETRYD_AUTOSTART=ON`. `telemetry server start` needs the network to
be up.

**Security.** No authentication and no encryption: anyone who can reach the
port can read the feed.

## 8. Latency and rate measurement

### 8.1 Histogram

`struct latency_hist` has 32 buckets that double in width. Bucket *i* covers
2^(i+5) to 2^(i+6) ns, so the first is 32 to 64 ns. A percentile is the middle
of the bucket it falls in, so p50, p90 and p99 are approximations; minimum,
maximum and sum are exact. Nothing decays: the figures cover the time since
boot or the last reset.

### 8.2 Rate

`struct rate_ewma` is a smoothed events-per-second figure in Q16.16 fixed
point, because the scheduler can't use floating point. Each event blends in
the rate given by the time since the previous one (weight 0.25 by default).
After 5 s without an event the rate reads 0.

### 8.3 Where it is recorded

| Consumer | Site |
|---|---|
| Scheduler | `ai_assign_cpu_common()` in `kernel/sched/ai/sched_ai.c` |
| Eviction | `select_victim()` in `runtime/src/mm/eviction/registry.rs`, through `admin_telemetry_record_eviction_decision()` |
| Inference | the Lua `model_infer*` functions and the shell's `model infer`, through `admin_telemetry_record_inference()` |

## 9. GPU consumer switches

### 9.1 State

`gpu_consumer_set()` flips one of three flags: `sched`, `eviction`,
`inference`. All are off at boot. Switching off always succeeds. Switching on
is refused only when there is no GPU driver (`GPU_CONSUMER_ERR_NODEV`, "GPU not
available on this build").

On success a note can come back:

- **"scaffold only"**: the active policy has no GPU path, so the flag has no
  effect until a policy that has one is active;
- **"perf note"**: the policy has one. The note gives its cost and limits.

Switching `inference` on also resets the GPU dispatch breaker, which stops
dispatching after repeated failures and otherwise tries the GPU again only
once per back-off (10 s, doubling to 10 minutes; [`gpu.md`](../gpu.md)
"Errors and recovery").

### 9.2 What each switch does

| Switch | Uses the GPU when on | Otherwise |
|---|---|---|
| `sched` | `ai_mlp` with its built-in model, at most one dispatch per 50 ms | a runtime-loaded model, or any other policy, runs on the CPU |
| `eviction` | the `mlp` policy, alone or as a CACHEUS expert; also needs `inference` on | other policies run on the CPU |
| `inference` | the MNIST pipeline (`mnist_gpu_fastpath_eligible()` in `runtime/src/inference/engine.rs`) | other ONNX models run on the CPU |

Every GPU path falls back to the CPU on a failure. The counts are in
`sched stats` and `eviction stats`. The models and their measurements are in
[`gpu-policy-models.md`](gpu-policy-models.md). Language models don't use these
switches; they are controlled by `slm launch --gpu`
([`slm-integration.md`](slm-integration.md)).

### 9.3 Declaring a GPU path

A scheduler policy sets `has_gpu_backend` in `struct sched_policy_ops`; today
only `ai_mlp` does. An eviction policy overrides
`EvictionPolicy::has_gpu_backend()`; `mlp` and `cacheus` do. The flag only
selects the note in §9.1. The policy's own code checks the switch and does the
dispatch.

## 10. Model launch

### 10.1 Files

A launchable model is `/mnt/files/models/<name>.meta`, a text file of
`key=value` lines, at most 4 KB:

| Key | Required | Meaning |
|---|---|---|
| `name` | yes | Model name |
| `kind` | yes | `raw`, `mnist`, `hailo` or `ggml` |
| `size`, `sha256`, `uploaded_ts_ms` | no | Informational. The hash is **not** checked at launch |

The model data is uploaded separately with `xput` or `http get`, and the
`.meta` file is written with `write` ([`../shell.md`](../shell.md)).
Where `/mnt/files` is a RAM disk (everywhere but the Pi 5), both are lost at
reboot ([`../filesystem.md`](../filesystem.md#what-survives-a-reboot)).

### 10.2 Engines

`model launch <name>` reads the file and calls the engine for its kind.

| Kind | State | Launch |
|---|---|---|
| `raw` | ready | Reports the file and runs nothing |
| `mnist` | ready | Loads the built-in MNIST model; the returned id is the model slot |
| `hailo`, `ggml` | stub | Fails with `MODEL_LAUNCH_ERR_NOSYS` |

Errors are -1 no metadata, -2 malformed, -3 unknown kind, -4 engine is a stub,
-5 engine failed.

**This is not how language models run.** GGUF models use `slm load` and
`slm launch` ([`slm-integration.md`](slm-integration.md)).

### 10.3 Unload

`model unload <name|idx>` refuses a pinned model. It doesn't check whether a
task still uses the model.

## 11. Admin screen

### 11.1 Start

`admin` runs `/mnt/files/admin.lua` on the safe Lua surface. The script is
`scripts/admin.lua`, embedded by `kernel/src/demo_scripts.S` and written at
boot by `demo_init()`. It needs `EMBED_DEMO_SCRIPTS` (on by default).

### 11.2 Pages

| Key | Page | Shows |
|---|---|---|
| 1 | Overview | Memory, active policies, GPU switches, publish counts |
| 2 | Tasks | Task list |
| 3 | Sched | Policies, decision rate, latency |
| 4 | Eviction | Policy, decision rate, latency |
| 5 | Models | Model engines, inference rate and latency |
| 6 | Telemetry | Publish counts of `tel.evi`, `tel.inf` and the total |
| 7 | REPL | A pointer to `lua` and `lua-admin` |

`r` redraws; `q` or Ctrl-C leaves. The screen is read-only: it changes
nothing. Use `lua-admin` or the shell commands for that. Key handling over
telnet can seem unresponsive (#423).

### 11.3 Refresh

The whole page is redrawn once a second, and keys are polled every 100 ms.

## 12. Milestones

| Milestone | Issue |
|---|---|
| M1 histogram, rate, scheduler site | #413 |
| M2 GPU switches | #415 |
| M3 eviction and inference sites | #416 |
| M4 telemetry feed | #417 |
| M5 engine registry | #418 |
| M6 admin screen | #419 |

The 1 Hz topics and `telemetryd` followed in #565 and #571.

## 13. Tests

Kernel tests under `kernel/tests/` cover the switches
(`test_gpu_consumer.c`), and the histogram, rate, publishers, TCP server,
engine registry and Lua functions; `make test` runs them.

## 14. Not built, and why

The numbers match the former "Open questions" list.

1. **GPU switch per task:** the switches are global.
2. **Authentication** for the admin surface: out of scope for a lab tool. It is
   needed before any use outside one.
3. **Inference figures per model:** one global series instead.
4. **Storing telemetry:** a client of `telemetryd` can do it.
5. **`ggml` engine:** stays a stub. Language models got their own runtime.
6. **Long topic names and structured payloads:** the router limits a topic to
   15 characters, hence `tel.<name>` and `key=value` text.
7. **`telemetry subscribe` in the shell:** use Lua instead, for example
   `slm.telemetry_subscribe("tel.*", fn)` with a `slm.sleep()` loop, or
   `telemetryd`.
8. **Percentile topics at 1 Hz:** `slm.latency_histogram()` gives the same
   figures on request. `tel.cpu`, `tel.stl` and `tel.mem` cover the planned
   heartbeat.
9. **`model upload`:** upload and metadata stay two steps (§10.1).
10. **`model unload` that refuses a model in use:** only pinning is checked.
11. **More than one `tel.*` subscriber at 1 Hz:** the three samples are
    published back to back into one-message mailboxes. The pump empties
    `telemetryd`'s mailbox between them, but not a Lua subscriber's, which may
    see only the last one (`tel.mem`). A general fix needs a dispatch hook for
    every subscriber or mailboxes that hold several messages.

## 15. See also

- [`../demo-admin.md`](../demo-admin.md): walkthrough
- [`../lua.md`](../lua.md): function reference
- [`../ipc.md`](../ipc.md#topic-based-pubsub-message-router): message router
- [`../fact-sheets/ai-scheduler.md`](../fact-sheets/ai-scheduler.md),
  [`../fact-sheets/ai-eviction.md`](../fact-sheets/ai-eviction.md): the policies

---

*Last updated: 15 December 2026*
