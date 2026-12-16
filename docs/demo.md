# Industrial IoT Demo

## Overview

The SLM-OS industrial IoT demo exercises the major runtime subsystems in a
single scripted sequence: component lifecycle management, publish/subscribe
message routing, threshold-based anomaly detection, and live hot-swap of a
running component. The scenario simulates an industrial sensor pipeline where
readings flow through a monitoring component that raises alerts when values
exceed a configured threshold. Mid-stream, the monitoring component is
replaced with a new instance while preserving message subscriptions,
demonstrating zero-downtime upgrades.

Eleven Lua scripts are embedded in the kernel and written to `/mnt/files`
at every boot (`kernel/src/demo_scripts.S`, `kernel/src/demo_init.c`).
The repo file under `scripts/` is the source of each:

| File | Purpose |
|------|---------|
| `demo.lua` | Linear Industrial IoT walkthrough (this page) |
| `demo_menu.lua` | Interactive menu over the core features |
| `demo_auto.lua` | Five-section scripted demo with Enter-to-advance pauses |
| `multiproc_demo.lua` | Multi-task concurrency and IPC dashboard |
| `demo_hailo.lua` | Hailo-8L probe and HEF load; inference does not complete (see below) |
| `admin.lua` | The admin TUI behind the `admin` shell command ([`demo-admin.md`](demo-admin.md)) |
| `demo_imx219_mnist.lua` | One camera frame through MNIST preprocessing and inference (Jetson) |
| `camera_heatmap.lua` | The 28x28 tensor the model receives, as an ASCII heatmap |
| `camera_sweep.lua` | Gain/exposure grid with pixel range and MNIST result per setting |
| `camera_flatfield.lua` | Flat-field reference and per-mode normalisation sweep |
| `camera_metrics.lua` | Capture-path metrics as `key=value` rows (#1235) |

All use the same Lua bindings (`slm.*`).

### How scripts get embedded

Every file listed above is embedded into the kernel ELF at
link time via `.incbin` in `kernel/src/demo_scripts.S`. The repo files are
the single source of truth — there is no C-string mirror to keep in sync.
`demo_init.c` references the `_start`/`_end` symbols produced by the
assembler and writes each blob to `/mnt/files` at boot.

Embedding is gated on the `EMBED_DEMO_SCRIPTS` CMake option (default `ON`).
Pass `EMBED_DEMO_SCRIPTS=OFF` to leave the scripts out of the kernel image.
The Lua interpreter and all `slm.*` bindings remain fully functional in
either mode; scripts can still be written to the filesystem at runtime
(`write /mnt/files/foo.lua ...`).

## Prerequisites

- SLM-OS built for the target (`make kernel`, `make kernel PLATFORM=RASPI5`,
  `make kernel PLATFORM=JETSON_ORIN_NANO`) and booted to the `slmos>`
  prompt: `make run` on QEMU, or on a lab board the `/deploy-and-test`
  skill ([`lab-operations.md`](lab-operations.md))
- Serial console or telnet access to the shell

No external files or model weights are required. The demo script is written
to the LittleFS filesystem at `/mnt/files/demo.lua` during kernel
initialization.

## Running the Demo

The demo scripts start components, kill tasks and run shell commands, which
only the admin Lua library offers, so they run under `lua-admin`; under plain
`lua` they stop at the first such call with `attempt to call a nil value`
(#1483). `make check-lua-admin-usage` (in `make test`) keeps the scripts' usage
lines, the help text and these docs in step with the bindings each script
calls. The Hailo demo needs no admin binding and runs under `lua`.

### Linear walkthrough

```
slmos> lua-admin /mnt/files/demo.lua
```

Runs the industrial IoT scenario end to end. Each section includes brief
pauses (`sleep`) for readability on a serial console.

### Interactive menu (recommended for live demonstrations)

```
slmos> lua-admin /mnt/files/demo_menu.lua
```

A menu of fourteen entries (keys 1-9, h, t, p, s, q; `scripts/demo_menu.lua`) — one per core feature plus an all-in-one
"full tour" that drives every subsystem in sequence. Each menu item prints a
short explanation then exercises the relevant `slm.*` bindings against the
live kernel, so the actual structured data shows (not formatted
shell output) flowing through Lua.

| Key | Option |
|-----|--------|
| 1 | System overview — version, memory, IPC, VMM, model pools |
| 2 | SMP — per-core ticks / schedules / isolation + pinned worker demo + `bench smp` |
| 3 | Scheduling — policy list, stats, AI scheduler stats |
| 4 | Switch scheduler policy at runtime |
| 5 | Eviction — current policy + pool stats + CACHEUS expert weights |
| 6 | Switch eviction policy at runtime |
| 7 | Inference — load MNIST, infer, bench, stats, GPU status |
| 8 | List loaded models |
| 9 | Components & hot-swap (sensor_monitor + `/sensors/data`) |
| h | Hailo NPU (AI HAT+): delegates to `demo_hailo.lua` (probe and load only, see below) |
| t | Full system tour |
| p | Active tasks |
| s | Run an arbitrary shell command |
| q | Quit |

### Multi-process reference demo

```
slmos> lua-admin /mnt/files/multiproc_demo.lua
```

A separate scenario focused on multi-task concurrency — spawns the
`listener`, `sensor_monitor`, and `counter` built-in components, includes
a live IPC pub/sub dashboard, and includes a pinned SMP-worker option
that keeps three Lua tasks per secondary CPU alive for several seconds,
long enough for `top` or a second telnet session to show the current
task and non-zero per-CPU ready counts (`bench smp` dispatches too
quickly to see).

### Hailo NPU demo (frozen: probe and load only)

```
slmos> lua /mnt/files/demo_hailo.lua [hef-path] [iterations]
```

The Hailo path is frozen ([ADR 0017](adr/0017-hailo-path.md)). On a
Pi 5 with the AI HAT+ the script's first two steps work:
`slm.hailo.status()` reports the backend, and `slm.hailo.load(path)`
stages a HEF and runs the firmware context-switch sequence. Inference
does not complete: the firmware never consumes the input, so
`slm.hailo.infer` and the benchmark and report steps after it produce no
NPU output ([`hailo-inference-wedge.md`](hailo-inference-wedge.md)). Do
not run it in a demonstration expecting results. On builds without the
backend (QEMU, Jetson, x86-64, a Pi 5 without the HAT) the script prints
`available=false` and exits.

### Camera demos (Jetson UEFI-direct)

The IMX219 camera works after a UEFI-direct Jetson boot (#1235). Run the
camera scripts from the admin Lua context:

```
slmos> lua-admin /mnt/files/demo_imx219_mnist.lua
slmos> lua-admin /mnt/files/camera_heatmap.lua
slmos> lua-admin /mnt/files/camera_sweep.lua
```

`demo_imx219_mnist.lua` captures one frame, reduces it to a 28x28 input
and runs the built-in MNIST model on it. The camera is not aimed at a
drawn digit by default, so the predicted class only shows that every
stage ran. Pass `mock` as the camera name to run the same pipeline on an
embedded synthetic frame on any platform. Measured timings and the other
camera checks are in [`jetson-bringup.md`](jetson-bringup.md), "IMX219
camera".

### Language-model demo

Loading a GGUF model and prompting it (`slm load`, `slm launch`,
`slm prompt`) is covered in [`tutorials/slm-models.md`](tutorials/slm-models.md)
and [`tutorials/slm-prompt.md`](tutorials/slm-prompt.md); on Jetson the
model is read from the ESP at boot and runs as one GPU program.

## Demo Walkthrough

### System Overview

The script begins by querying kernel state through Lua API bindings:

- **Version** -- `slm.version()` returns the SLM-OS version string
- **CPUs** -- `slm.cpu_count()` reports the number of online cores
- **Scheduler** -- `slm.sched_policy()` returns the active scheduling policy (`heuristic`, or with `AI_SCHED=ON` one of `ai_mlp`, `ai_ppo`, `ai_xgb`)
- **Memory** -- `slm.mem_stats()` returns free and total kernel heap in KB

This section confirms the kernel is operational and provides context for the
hardware platform.

### Starting Sensor Monitor

The demo calls `slm.component_run("sensor_monitor")` to launch the built-in
sensor monitor component. This component:

1. Registers itself with the component runtime
2. Subscribes to the `/sensors/data` message topic via `msg_router_subscribe`
3. Enters a receive loop, parsing each message as an integer sensor value

The component runs as a separate kernel task. Two `yield()` calls allow it to
initialize and register its subscription before the demo continues. The script
then reports the number of active components via `slm.component_count()`.

### Sensor Data Stream

The script publishes a series of simulated sensor readings to `/sensors/data`
using `slm.msg_publish()`:

**Normal readings** (23, 31, 18, 42, 29; `scripts/demo.lua`) -- all below
the threshold of 50. The sensor monitor logs each as normal and takes no
further action.

**Anomalous readings** (78, 95, 62) -- above the threshold. For each, the sensor
monitor:
- Logs an alert message (`ALERT: value=78`, etc.)
- Publishes an alert to `/alerts/thresh` via `msg_router_publish`; the
  script subscribes to that topic and prints each alert as
  `[alert-consumer] received: ALERT: value=78`, and its closing summary
  counts them (`Alerts seen: 4`, the three anomalies plus the reading of 88
  after the hot swap). The topic was `/alerts/threshold` until #1397: 17
  bytes, over the router's 15-byte limit, so every alert was refused and the
  summary read `Alerts seen: 0`.

Each `msg_publish` call returns the number of subscribers that received the
message (expected: 1). Between readings, `yield()` and `sleep(300)` give the
sensor monitor time to process.

### Live Hot-Swap

`slm.component_hot_swap("sensor_monitor", "sensor_monitor")` replaces the
running sensor monitor instance with a fresh one. The hot-swap operation:

1. Marks the old component instance as terminating
2. Starts the new instance
3. Transfers existing message subscriptions from the old instance to the new one
4. Returns the new component index on success

The old instance's receive loop exits on its next timeout check. The new
instance inherits the `/sensors/data` subscription without any messages being
lost during the transition window.

### Verification

After hot-swap, the demo publishes one more reading (value 88, above
threshold) to confirm the new instance is receiving messages and generating
alerts. The subscriber count returned by `msg_publish` confirms delivery.

### AI Model Inference

The demo loads the built-in MNIST ONNX model (26 KB, embedded in the kernel
binary) via `slm.model_load_mnist()`. It then runs inference with
`slm.model_infer()`, producing a digit classification result. With zero input,
the MNIST model predicts class 5, matching the ONNX Runtime reference output.

### AI Scheduler

The demo displays the current scheduling policy. When built with
`AI_SCHED=ON`, the AI MLP and PPO policies are available and can be activated
via `sched policy ai_mlp` from the shell.

The demo concludes with a summary of the subsystems exercised: component
lifecycle, pub/sub messaging, anomaly detection, hot-swap, ONNX inference,
AI scheduling, and multi-core operation.

## Expected Output

Running `/mnt/files/demo.lua` prints, in order:

1. A boxed banner introducing the demo.
2. **System Overview** — version, CPU count + current CPU, scheduler
   policy, RAM usage, weight / workspace pool blocks, uptime.
3. **Sensor Monitoring Pipeline** — `sensor_monitor` start confirmation
   and active-component count.
4. **Sensor Data Stream** — five normal readings, each delivered to one
   subscriber; three anomaly readings, each triggering an `ALERT` line
   from the monitor and an `[alert-consumer] received: ALERT: value=N`
   line from the stub subscriber registered at demo start.
5. **Live Component Hot-Swap** — transition message, index of the new
   instance, one verification reading (value `88`) delivered to exactly
   one subscriber.
6. **On-Device Model Inference** — MNIST load confirmation and a
   predicted class.
7. **Final System Status** — task / component counts, memory consumed
   during the demo, total alerts seen, elapsed demo time.
8. Closing banner listing demonstrated subsystems.

`[sensor_monitor]` lines interleave with script output because the
component runs as a separate kernel task and writes directly to UART;
this is expected.

Values that differ by platform / build config — CPU count, memory sizes,
inference latency, and exact alert ordering under hot-swap — are not
reproducible verbatim, so no literal transcript is shown here.

## Platform Notes

### QEMU (ARM64 and x86-64)

The demo runs identically on QEMU. The primary difference is the reported CPU
count: QEMU defaults to fewer virtual CPUs (typically 4) depending on the
`-smp` argument passed at launch. Memory totals also differ based on the
configured RAM size.

### Raspberry Pi 5 and Jetson

The script uses only components, message routing, hot-swap and the CPU
MNIST model, which every platform has. No hardware run of it is recorded
with a build and date; the last recorded Jetson attempt was on the kexec
path that ADR 0018 removed (blocked then by #9, a property of that path).
Run it with `/deploy-and-test <board> --cmd "lua-admin /mnt/files/demo.lua"`.

## Known Issues

### Garbled output during hot-swap

Output from the old and new `sensor_monitor` instances may interleave
briefly during the hot-swap transition. The UART lock serializes each
print call (see `kernel/CLAUDE.md` §"UART Lock"), so lines from the two
instances can alternate. The interleaving is cosmetic and does not
indicate a functional error.

---

## Troubleshooting

### Demo script not found

```
lua: cannot open demo.lua
```

The embedded demo is at `/mnt/files/demo.lua`, not a relative path. Use the full path:

```
slmos> lua-admin /mnt/files/demo.lua
```

If the file is missing, the LittleFS filesystem may not have mounted. Check boot output for `Mounted LittleFS at /mnt/files`. A reboot restores the file: `demo_init()` compares it at every boot and writes it when it is missing or different.

### Demo hangs after "Starting Sensor Monitor"

The sensor monitor uses a 30-second hardware counter timeout. If the demo appears stuck, wait up to 30 seconds. If it still does not progress, the timer hardware may not be running. Verify with:

```
slmos> bench irq
```

If it reports `Result: timed out (partial result)` or `measured nothing`, the timer interrupt is not being delivered.

### Component already running

If the `demo_menu.lua` components option (9) is invoked within 30 seconds
of a prior run, the prior `sensor_monitor` instance is still alive and
the kernel logs `Component 'sensor_monitor' is already running`. The
menu detects this via `slm.component_find` and reuses the prior
instance for the rest of the scenario; nothing needs doing.
For a fully clean run, either wait for the prior instance's 30-second
inactivity timeout or reboot.

---

*Last updated: 8 December 2026 (D2 batch 5: eleven embedded scripts, `slmos>` prompt, Hailo frozen, camera and SLM pointers, unmeasured timings removed)*
