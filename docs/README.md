# SLM-OS Documentation

An index by reader. Each path is ordered: read top to bottom.

**Where numbers live.** Measured results are in [`results.md`](results.md),
each linked to its raw data. The documentation is being refreshed in batches
(plan: [`archive/structural/docs-refresh-0.md`](archive/structural/docs-refresh-0.md)),
so a page not yet refreshed may quote an older figure; where it disagrees with
`results.md`, `results.md` is current. Everything under [`archive/`](archive/)
is history, kept for the record, and may contradict the current system.

## New reader: what is this, does it work, how good is it (about 15 minutes)

1. [`../README.md`](../README.md): what SLM-OS is, headline results and limits.
2. [`results.md`](results.md): every measured figure, against Linux where a
   comparison exists, with its caveats.
3. [`architecture.md`](architecture.md): the parts and how they connect.
4. [`fact-sheets/README.md`](fact-sheets/README.md): what runs on which
   platform, and why the gaps exist.
5. [`adr/README.md`](adr/README.md): the architecture decisions and their
   reasons.
6. One research page: [`design/slm-gpu-program.md`](design/slm-gpu-program.md)
   (the GPU forward pass), [`eviction.md`](eviction.md) or
   [`scheduler.md`](scheduler.md) (learned policies).

## Developer: build, run, change, test

1. [`setup.md`](setup.md): toolchains and host packages.
2. [`building.md`](building.md): build targets and options.
3. [`getting-started.md`](getting-started.md): running and debugging in QEMU.
4. [`testing.md`](testing.md) and [`lockdep.md`](lockdep.md): the test suites,
   host checks and lock checking.
5. [`code-review-standards.md`](code-review-standards.md): what review looks
   for.
6. Subsystem references:
   - boot and platform: [`boot-sequence.md`](boot-sequence.md),
     [`platform-abstraction.md`](platform-abstraction.md),
     [`memory-map.md`](memory-map.md), [`mmu.md`](mmu.md),
     [`pi5-baremetal-status.md`](pi5-baremetal-status.md);
   - scheduling: [`scheduler.md`](scheduler.md), [`smp.md`](smp.md),
     [`perf/context-switch.md`](perf/context-switch.md) (cost ledger);
   - services: [`ipc.md`](ipc.md), [`filesystem.md`](filesystem.md),
     [`shell.md`](shell.md), [`lua.md`](lua.md), [`ffi.md`](ffi.md),
     [`networking.md`](networking.md), [`security.md`](security.md);
   - models and GPU: [`design/slm-gpu-program.md`](design/slm-gpu-program.md),
     [`design/slm-integration.md`](design/slm-integration.md),
     [`model-memory.md`](model-memory.md), [`onnx-support.md`](onnx-support.md),
     [`gpu.md`](gpu.md); shelved: [`hailo.md`](hailo.md);
   - APIs: [`api/`](api/), including
     [`api/onnx-engine.md`](api/onnx-engine.md) (ONNX loader and engine).
7. Tutorials:
   - running a language model, in order:
     [`tutorials/slm-models.md`](tutorials/slm-models.md) (fetch, verify and
     load a GGUF), [`tutorials/slm-prompt.md`](tutorials/slm-prompt.md)
     (prompts, telemetry, GPU checks),
     [`tutorials/slm-component.md`](tutorials/slm-component.md) (the model as
     a message-bus service);
   - ONNX models: [`tutorials/models.md`](tutorials/models.md);
   - components: [`tutorials/component.md`](tutorials/component.md);
   - host upload tools: [`deploy/slm-put.md`](deploy/slm-put.md),
     [`deploy/slm-modelctl.md`](deploy/slm-modelctl.md) (policy blobs).
8. Design notes and contracts: [`design/`](design/README.md),
   [`contracts/`](contracts/README.md); decisions: [`adr/`](adr/README.md).

Conventions for contributors are in the project
[`CLAUDE.md`](../CLAUDE.md), [`kernel/CLAUDE.md`](../kernel/CLAUDE.md) and
[`runtime/CLAUDE.md`](../runtime/CLAUDE.md).

## Lab operator: boards, deploy, recover

1. [`lab-operations.md`](lab-operations.md): the lab rules, board policy,
   labctl MCP tools, claims, power and serial.
2. [`deploy/README.md`](deploy/README.md), then the guide for the board:
   [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md),
   [`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md),
   [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md),
   [`deploy/x86-64-sdwire.md`](deploy/x86-64-sdwire.md).
3. [`jetson-boot.md`](jetson-boot.md): Jetson boot chain and console;
   [`jetson-bringup.md`](jetson-bringup.md): the EFI hand-off, per-block cold
   bring-ups and their failure messages.
4. [`troubleshooting.md`](troubleshooting.md).
5. [`demo.md`](demo.md): demo scripts.

## Researcher: claims and evidence

1. [`results.md`](results.md): the claims, with method and caveats.
2. [`archive/structural/docs-refresh-1.md`](archive/structural/docs-refresh-1.md):
   the full benchmark campaign behind `results.md`, including its dissent
   section; raw data in [`evidence/bench-2026-12/`](evidence/bench-2026-12/).
3. Learned policies: [`eviction.md`](eviction.md),
   [`scheduler.md`](scheduler.md),
   [`fact-sheets/ai-eviction.md`](fact-sheets/ai-eviction.md),
   [`fact-sheets/ai-scheduler.md`](fact-sheets/ai-scheduler.md),
   [`design/gpu-policy-models.md`](design/gpu-policy-models.md).
4. GPU inference: [`design/slm-gpu-program.md`](design/slm-gpu-program.md),
   [`adr/0001-llama-cpp-reference-bar.md`](adr/0001-llama-cpp-reference-bar.md),
   [`adr/0003-slm-gpu-graph.md`](adr/0003-slm-gpu-graph.md),
   [`adr/0005-dod6-decode-bandwidth.md`](adr/0005-dod6-decode-bandwidth.md).
5. Other evidence: [`evidence/`](evidence/).

*Last updated: 8 December 2026*
