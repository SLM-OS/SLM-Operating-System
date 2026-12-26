# SLM-OS Future Work

Open work, grouped by area. Every item is an open GitHub issue; the issue is
the place to read its state and discuss it. Items in the `Backlog` milestone
are committed work (☐🎫); items in `Icebox` are ideas with no timeline (⏸️🎫).
This page lists the larger directions only: bugs and small follow-ups are in
the issue tracker (`gh issue list --milestone Backlog`).

What already works, per platform, is in
[`fact-sheets/README.md`](fact-sheets/README.md); measured results are in
[`results.md`](results.md). The roadmap kept from the capstone (April 2026),
which still lists several items that have shipped since, is archived at
[`archive/plans/future-work-2026-04.md`](archive/plans/future-work-2026-04.md).

---

## Language models and GPU inference

- ☐🎫 Measure the SLM CPU forward pass on several CPUs on the boards (speed, energy, heat, `slm threads wait spin` against `wfe`) and set the default `--threads` from it. pi-5-1 is measured with a 27 W supply and the Pi 5 default is 3 ([evidence](evidence/cpu-par-1170/pi-5-1-27w/README.md)); on pi-5-2 one to four threads are compared with llama.cpp under an active cooler ([evidence](evidence/pi5-cpu-cooler/README.md)). Open: the Jetson default — #1170
- ☐🎫 Faster first token on the Pi 5's CPU: 1401, 919, 785 and 773 ms with one to four threads against llama.cpp's 847, 438, 300 and 237 ms (SmolLM2-135M, 64-token prompt, [`results.md`](results.md#smollm2-135m-on-the-pi-5-against-llamacpp)); why it falls less with more threads is not known — #1849
- ☐🎫 Faster prefill just past a multiple of 64 prompt tokens: SLM-OS's first token is ahead of llama.cpp CUDA's at all 22 prompt lengths measured on Qwen and at 19 of 22 on Llama (two boots per side), and behind on Llama at 66 and 80 tokens, 44 against 41.4 ms at 66 ([`results.md`](results.md#first-token-at-other-prompt-lengths)). What is left: the prompt matmuls compute whole groups of 64 rows, so 66 rows cost nearly what 128 do, on both models; kernels that skip the unused rows were not tried ([breakdown](evidence/ttft-1744/program/LOG.md#where-llamas-48-ms-at-66-tokens-go)) — #1166
- ☐🎫 Demand-paged weights during live inference — #980
- ⏸️🎫 Multi-block model memory allocator, lifting the single-block weight size limit — #550
- ☐🎫 Gemma 4 E2B Q4_0 on the Jetson — #183
- ⏸️🎫 Quantization formats beyond those supported today — #667
- ☐🎫 Real SM and DRAM counters for `slm stats --gpu` — #1172
- ☐🎫 GPU dispatch completion by interrupt instead of a CPU poll — #838, #573
- ☐🎫 MNIST fully connected layer on the tensor-core tier in the cold pipeline — #1315
- ☐🎫 CPU ONNX engine latency: MNIST is about 12 times slower than single-threaded ONNX Runtime on the Jetson ([`results.md`](results.md), "Other models, the CPU path and the Pi 5") — #1357
- ⏸️🎫 x86-64 SIMD (AVX2/FMA) inference kernels — #847

## Learned policies

- ☐🎫 Load policy model weights at run time instead of compiling them in (ADR 0016) — #1253
- ☐🎫 Act on the AI scheduler's preempt bit — #1077
- ⏸️🎫 Evaluate making the XGBoost eviction policy the default — #953
- ☐🎫 Schedule-aware eviction rule (not learned) in the kernel, validated on the boards — #1857

## x86-64

- ☐🎫 Linux-free boot and GPU bring-up (epic) — #1364
- ☐🎫 SEC2 priv-lock blocks the GSP booter under VFIO — #185
- ⏸️🎫 RDPMC performance counters — #870

## Isolation and security

- ☐🎫 User/kernel privilege separation: the kernel out of the user tables, processes and handles (ADR 0019) — #29. Checked user copies and PAN are in (#1673, stage 1 part (a))
- ⏸️🎫 Component sandboxing: per-component address spaces and capabilities — #30
- ☐🎫 Replace the GPL wolfSSH and wolfCrypt with an MIT/BSD-compatible SSH and crypto stack — #1258
- ⏸️🎫 Secure boot chain on Jetson — #31
- ⏸️🎫 Encrypted model storage — #32
- ⏸️🎫 Signed manifests and HTTPS for runtime model fetches — #382, #383
- ⏸️🎫 Full user, authentication and access control — #923

## Components and the system around them

- ☐🎫 Development SDK and tooling (component template, profiler integration) — #40
- ☐🎫 REST API for remote component management — #43
- ⏸️🎫 Component marketplace: registry, signing, distribution — #41
- ⏸️🎫 Distributed operation across several boards — #42

## Scheduling and real time

- ☐🎫 Lock discipline after real preemption (epic: lockdep-lite, Rust guards, lock-section audit) — #1365
- ☐🎫 Real-time guarantees: rate-monotonic scheduling, priority ceiling, WCET — #34
- ☐🎫 Priority inheritance through more than one mutex — #1121

## Power and hardware

- ⏸️🎫 Power management beyond the Jetson [clock governor](jetson-bringup.md#clock-governor-39): core power gating, thermal policy — #39
- ☐🎫 Fan control on the Pi 5: an active cooler runs at full speed all the time, about 1 W — #1859
- ⏸️🎫 Selectable Jetson power mode after a UEFI-direct boot — #1316
- ☐🎫 Power telemetry from the Jetson INA3221 and the Pi 5 PMIC — #1465 (no milestone yet)
- ☐🎫 xHCI interrupt-driven completions — #1337
- ⏸️🎫 USB networking beyond the current one-tier CDC-ECM path — #384, #387

## Build, test and documentation

- ☐🎫 Test coverage tracking in CI — #45
- ☐🎫 Host test targets and scripts that neither `make test` nor CI runs — #1470
- ☐🎫 Derive the CI build matrix's per-platform defaults from the build files — #1257
- ☐🎫 Docs refresh D3: networking and lock docs — #1419
- ☐🎫 Code comments that cite moved or missing docs — #1404

---

*Last updated: 25 December 2026*
