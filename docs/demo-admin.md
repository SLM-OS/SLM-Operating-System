# Admin & Telemetry Suite — Demo Runbook

**Status:** 2026-12-17 (text checked against the code; the sample output blocks are illustrative, not a recorded run)
**Spec:** [docs/design/admin-telemetry-suite.md](design/admin-telemetry-suite.md)
**Milestones:** M1 #413 · M2 #415 · M3 #416 · M4 #417 · M5 #418 · M6 #419

End-to-end walkthrough of the admin & telemetry suite. Walks through
each TUI page, then runs the canonical "upload + launch + watch"
demo from a clean boot.

This document substitutes for screenshots. The page layouts, labels
and fixed strings below are what the code prints; the **numbers in the
sample blocks are illustrative** (counts, rates and latencies depend on
the board, the build and the load) and come from no recorded run. A
label or fixed string that differs from what the kernel prints is a
regression to file; a different number is not.

## Prerequisites

* SLM-OS built with `make kernel PLATFORM=JETSON_ORIN_NANO`
  and deployed UEFI-direct to a Jetson (`scripts/jetson-uefi-deploy.sh`
  from SD Linux, or the `/deploy-and-test` skill; ADR 0018,
  [`lab-operations.md`](lab-operations.md)).
  The AI scheduler, networking, DHCP-at-boot, telnetd autostart, and
  GA10B firmware embedding are all default-ON for `JETSON_ORIN_NANO`. The only
  prerequisite outside the build itself is having the firmware blobs
  staged at `$HOME/jetson-ga10b-firmware/`. Run
  `scripts/tools/fetch-ga10b-firmware.sh` once after a fresh clone —
  it copies the 17-file GA10B nvgpu firmware set (`REQUIRED_FILES` in the script) from
  `/lib/firmware/nvidia/ga10b/` on a running Jetson into the build
  host's `$HOME` (the script defaults match the CMake auto-detect
  path). The firmware is NVIDIA-proprietary and not in the repo.
  Equivalent QEMU build works for everything except the GPU consumer
  toggle's success path (no Jetson GA10B in QEMU).
* Telnet reachable: `nc <JETSON_IP> 2323`. A UEFI-direct Jetson has two
  interfaces, `eth0` (onboard RJ45) and `usb0` (USB Ethernet), each with
  its own DHCP address; use the one labctl lists or the one `ifconfig`
  shows. The shell prompt appears immediately.
* `/mnt/files` is mounted (LittleFS, on the SD card on a Pi 5,
  #1551; on the other platforms a RAM disk, whose files are lost at reboot).
  `demo_init` populates `/mnt/files/admin.lua` at boot — the `admin`
  shell command depends on this.

## 1. Tour: `admin` TUI

`admin` enters the seven-page Lua TUI from spec §11. It uses the
safe-table `slm.*` bindings only — every mutation lives behind
`lua-admin` so a casual telnet observer can't accidentally swap
the scheduler policy. Refresh is 1 Hz; key handling is non-blocking
via `slm.try_getc()`.

```
slmos> admin
```

The screen clears, the header bar shows `1 Overview  2 Tasks  3 Sched
4 Eviction  5 Models  6 Telemetry  7 REPL`, and page 1 (Overview)
renders.

### 1.1 Overview (key 1)

Single-screen system snapshot. Surfaces the consumers' default
state plus rolling telemetry totals.

```
+------------------------------------------------------------------+
| SLM-OS Admin  uptime 12s  f9                                     |
| 1 Overview  2 Tasks  3 Sched  4 Eviction  5 Models  6 Telemetry  7 REPL |
+------------------------------------------------------------------+

System overview
  cpu_count        6
  memory           4128 KB used / 6803456 KB total
  sched policy     ai_mlp
  eviction policy  cacheus
  GPU ready        ON
  GPU consumers    sched=off  eviction=off  inference=off
  telemetry        7 events published (eviction=4, inference=3)

+------------------------------------------------------------------+
| q quit  r refresh  1-7 page                                                |
```

`GPU consumers` reflects the M2 toggle state; `telemetry` is the
M4 cumulative publish counter. The frame lines follow the terminal
width (`cols` in `scripts/admin.lua`); the footer text is a fixed
78-character string (an 80-column frame), so on a narrower terminal it overhangs the frame as
drawn here.

### 1.2 Tasks (key 2)

Live task list. Reads `slm.tasks()` per refresh.

```
Tasks
  id   name                 state      cpu
  1    main                 ready      0
  2    shell                running    0
  3    net_pump             ready      0
  ...
```

`kill <id>` from another shell (or `slm.task_kill(id)` in `lua-admin`) removes a row on the next refresh
without restarting the TUI.

### 1.3 Sched (key 3)

AI scheduler decision rate, percentile latencies, totals. Returns
nil + a friendly message when the active policy is `heuristic`
(no per-policy stats).

```
Scheduler
  policy           ai_mlp
  decisions/s      842
  fallbacks/s      0
  p50 / p90 / p99    12 us /   18 us /   47 us
  total decisions  10287   total fallbacks 4
  total ns         128456000
```

Wait 1 s (one refresh tick) under load and the rate moves;
percentiles stabilise as the histogram fills.

### 1.4 Eviction (key 4)

Same shape, scoped to `select_victim`. Counts come from the M3
Rust→C FFI hook in `runtime/src/mm/eviction/registry.rs`.

```
Eviction
  decisions/s      0
  fallbacks/s      0
  p50 / p90 / p99      -    /     -    /     -
  total decisions  0   total fallbacks 0
```

A bare run with no allocator pressure shows zeros. To exercise:
`bench eviction` from another shell, then re-open the page.

### 1.5 Models (key 5)

Engine registry + global inference rate. The registry
(`kernel/src/model_engine.c`) has READY engines for `raw` and `mnist`
and lists `hailo` and `ggml` as NOSYS. That is the `model` registry
only: GGUF language models run through the separate `slm` path
(`slm load`, `slm launch`; [`tutorials/slm-models.md`](tutorials/slm-models.md),
ADR 0003), and the Hailo work is [shelved](hailo.md), not pending.

```
Model engines
  name     state     summary
  raw      READY     load-and-report; never instantiated
  mnist    READY     built-in MNIST graph (rust_model_load_builtin_mnist)
  hailo    NOSYS     Hailo-8 HEF runtime (M5 stub — needs PR for HEF launch)
  ggml     NOSYS     generic ggml runtime (M5 stub — separate spec)

Inference
  calls/s          3
  errors/s         0
  p50 / p99         189 us /  412 us
  total calls      27   errors 0
```

### 1.6 Telemetry (key 6)

Cumulative counters for the two event-driven topics + a one-line
subscriber hint.

```
Telemetry feed
  tel.evi      published 4
  tel.inf      published 3
  total            7

  Subscribe pattern from another shell:
    lua -e 'slm.telemetry_subscribe("tel.*", function(t,d) print(t,d) end)'
```

A subscriber to `tel.*` also receives topics that have no counter on
this page:

| Topic | When it is published |
|---|---|
| `tel.evi` | per eviction decision or re-fault |
| `tel.inf` | per inference call from the shell (`model infer`, `model infer-file`) or a Lua `slm.model_infer*` binding |
| `tel.cpu`, `tel.stl`, `tel.mem` | once a second from `net_poll`: CPU load, work-stealing deltas, memory pressure |
| `tel.aix` | per AI scheduler decision, only while an AI policy (`ai_mlp` / `ai_ppo` / `ai_hailo`) is active |

The counters count publishes whether or not anyone subscribed. Every
`tel.*` publisher uses `msg_router_publish_nowait`, which does not wait
for an acknowledgement, so a slow subscriber can miss samples.

### 1.7 REPL (key 7)

A launching pad rather than an embedded REPL.

```
REPL
  Press 'q' to leave the TUI and run `lua` from the shell prompt.
  Inline expressions are easier to test from a shell session than
  inside this TUI's input loop, so the M6 REPL page is intentionally
  a launching pad rather than an embedded REPL.
```

## 2. Runbook: upload → launch → watch

End-to-end demo. Uses two telnet sessions: session A drives the
upload + launch; session B watches the live telemetry feed.

### 2.1 Session B — start a subscriber

```
slmos> lua -e 'local h = slm.telemetry_subscribe("tel.*", function(t,d) print(t,d) end); print("subscribed handle="..h); while true do slm.sleep(1000) end'
subscribed handle=1
```

The subscriber blocks. As `tel.*` events arrive, they print
`<topic>  <key=value payload>`.

### 2.2 Session A — push a model, write its sidecar

For M5 the upload + sidecar are two separate operations (spec §14.9 —
the unified `model upload` flow lands when M6's host helper drives it).

```
slmos> # Push the blob via the existing xput protocol. For demos a
slmos> # 1-byte placeholder is fine because the `mnist` engine ignores
slmos> # the on-disk blob and uses its built-in graph.
slmos> xput begin /mnt/files/models/mnist.blob 1
XPUT ok begin path=/mnt/files/models/mnist.blob size=1
slmos> xput chunk 0 00
slmos> xput finish
slmos> write /mnt/files/models/mnist.meta "kind=mnist
size=1
"
```

`xput chunk` and `xput finish` each answer with an `XPUT ok ...` line
that carries the FNV-1a checksum of the data so far. The checksum is only
printed, for the sender to compare; nothing is added to the file.

### 2.3 Session A — verify the sidecar parses

```
slmos> model meta mnist
Meta for 'mnist':
  name           mnist
  kind           mnist
  size           1 bytes
```

Same parser path the M5 unit tests pin at the bucket-edge cases.

### 2.4 Session A — launch and observe

```
slmos> model launch mnist
model launch mnist: ok (task_id=0)
```

For `mnist`, `task_id` is the model's slot. The launch loads the model and
runs no inference, so it prints nothing in session B. An inference call
does (`model infer` takes the slot or the model's name):

```
slmos> model infer 0
```

Session B then prints one line per call:

```
tel.inf  dt=187234 ok=1
```

If the engine instead returns `MODEL_LAUNCH_ERR_NOSYS` for hailo /
ggml, that's expected per spec §10.2 — those engines are stubs in M5.

### 2.5 Watch the rate climb

Open `admin` in a third session and switch to page 5 (Models). The
`Inference total calls` count increments on each `model infer` from the
shell and each `slm.model_infer*` call from Lua; `model launch` does not
raise it. The `calls/s` number reflects the EWMA from M3.

## 3. Operating notes

### 3.1 Stale subscriptions

The telemetry publishers do not wait for subscribers
(`msg_router_publish_nowait`), so a wedged subscriber loses samples and
stalls nothing. The blocking `msg_router_publish`, which other topics can
use, waits up to `ACK_TIMEOUT_SECS` (5 s) for a subscriber that does not
acknowledge. To drop a subscription, in order of preference:

* `slm.telemetry_unsubscribe(handle)` from the script that subscribed.
* End the script: closing its Lua state drops its subscriptions, and so
  does killing the task that runs it (`kill <id>` from another
  session).
* Reboot.

### 3.2 GPU consumer toggles

Three toggles, layered:

```
gpu use inference on|off          # master — controls all GPU inference dispatch
model use-gpu <name|idx> on|off   # per-model override (default ON at load)
gpu use sched on|off              # WIRED — ai_mlp policy on GA10B (PR-3)
gpu use eviction on|off           # WIRED — mlp policy on GA10B (PR-6, #965)
gpu use status                    # tabular view of all three flags
```

**inference** is wired through the MNIST GA10B fastpath
(`engine::mnist_gpu_fastpath_eligible`); flipping it ON on Jetson
with the cold channel's MNIST pipeline up (`nvgpu cold`) routes the
model through the GPU. **sched** is wired through `slm_gpu_run_sched_inference`
(PR-3 of `docs/design/gpu-policy-models.md`): when ON, the active
`ai_mlp` policy's `ai_mlp_forward_logits` runs on GA10B for every
`assign_cpu` decision instead of CPU NEON, falling back to CPU
on the 50 ms rate limit or a dispatch error. The GPU pipeline holds
the built-in weights, so an activated runtime model keeps every
decision on the CPU. Requires the sched-MLP pipeline that the GA10B
cold bring-up builds at boot (`nvgpu cold check` tests it, #1092).
**eviction** is wired through the `mlp` eviction policy (PR-6, #965):
with `mlp` active, `gpu use inference on` (the master flag) and
`EVICTION_MODELS=ON`, each `select_victim` tries one batched GA10B
dispatch through the eviction Q-net pipeline the cold bring-up builds
(`nvgpu cold check` tests it, #1092), with a CPU fallback;
`eviction stats` counts the attempts. With no GPU-backed eviction policy
active the flip is still accepted, with the warning
`scaffold only — active eviction policy has no GPU backend (install mlp
to engage GPU dispatch)` (`kernel/src/gpu_consumer.c`). The scheduler
toggle does the same with its own `scaffold only` note when the active
policy has no GPU backend.

When the GPU isn't available at all (`slm_gpu_available() == 0`,
e.g. QEMU or non-Jetson builds), every `enable=true` short-circuits
to `GPU_CONSUMER_ERR_NODEV` (-2) with reason `"GPU not available on this build"`.

### 3.3 What's not in this demo

* Per-task GPU dispatch — global toggle only (spec §14.1).
* Per-model `slm.inference_rate()` breakdown — single global
  series (spec §14.3 follow-up).
* Long-form telemetry topics + JSON sample payloads (spec §14.6).
* Shell-blocking `telemetry subscribe <pattern>` — Lua-side
  subscription is the workflow (spec §14.7).
* 1 Hz aggregates of the eviction and inference counters — the M1/M3
  latency hist + rate already give that view (spec §14.8). The 1 Hz
  `tel.cpu`, `tel.stl` and `tel.mem` topics do exist (§1.6).
* `model upload <name>` as a single shell command — operators stage
  via `xput` + `write` (spec §14.9).
* Ref-checked `model unload <name>` — the existing
  `model unload <name|idx>` already refuses pinned models (spec §14.10).

## 4. Verifying the runbook

Re-run this document from a clean boot any time the demo is presented.
If a label or fixed string above has drifted from what the kernel emits,
file a regression — the runbook is intentionally pinned to specific
strings so drift is visible without comparing screenshots.

---

*Last updated: 17 December 2026 (D2 batch 11c: telemetry page, `tel.inf` sources, launch without inference and non-blocking publishes checked against the code; 8 December, batch 5: eviction GPU toggle wired, sample numbers labelled illustrative, `slm` path pointer, two Jetson NICs)*
