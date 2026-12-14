# SLM-OS Design Documents

How larger SLM-OS subsystems are designed: the structure, the reasoning and
the trade-offs, with the engineering measurements behind them. Each entry
states whether it describes something built or a proposal.

Fact sheets ([`../fact-sheets/`](../fact-sheets/)) answer "does X work on
platform Y today?". Decisions are recorded as ADRs ([`../adr/`](../adr/README.md)).
Current measured figures are in [`../results.md`](../results.md). A design
document answers "how is X built, and why this way?".

| Doc | Status | Subject |
|---|---|---|
| [slm-gpu-program.md](slm-gpu-program.md) | built | How the whole-forward-pass GPU program ([ADR 0003](../adr/0003-slm-gpu-graph.md)) is built, checked and recovered, with its engineering measurements. |
| [slm-integration.md](slm-integration.md) | built | Generative language models on SLM-OS: runtime stack, memory, shell surface, forward paths, numerics against llama.cpp, telemetry. |
| [gpu-policy-models.md](gpu-policy-models.md) | built (spec text from the first, kexec-path implementation; its timings are kept as history, none re-measured on the cold channel) | The scheduler MLP and eviction network on the GA10B GPU. |
| [gpu-weights-pool.md](gpu-weights-pool.md) | built; page not yet revised (May 2026 spec text, partly future tense; edit scheduled in batch 7b) | GPU-VA weights pool used by the per-op hybrid path. |
| [admin-telemetry-suite.md](admin-telemetry-suite.md) | largely built; page not yet revised (April 2026 spec text; rewrite scheduled in batch 7b) | Per-consumer GPU toggles, telemetry feed and the Lua admin interface. |

Archived design documents (superseded or abandoned):

- [gpu-per-op-dispatch.md](../archive/plans/gpu-per-op-dispatch.md): a plan
  to run ONNX models operator by operator on the GPU, never started (not the
  language-model per-op hybrid path, which is built).
- [slm-integration-original-design.md](../archive/plans/slm-integration-original-design.md):
  the original May 2026 SLM integration spec (GPU paths A/B/C, tier budgets).
- [gpu-slm-handoff.md](../archive/plans/gpu-slm-handoff.md): SLM model staging
  over the kexec hand-off, removed with ADR 0018.

## See also

- [`../gpu.md`](../gpu.md): how SLM-OS drives the Jetson GPU.
- [`../contracts/`](../contracts/): stable interface contracts.
- [`../archive/plans/`](../archive/plans/): archived multi-phase plans.

*Last updated: 7 December 2026*
