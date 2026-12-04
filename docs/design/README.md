# SLM-OS Design Specs

Engineering proposals and design specs for forward-looking work.

**Not** fact sheets — fact sheets describe what the codebase does *today*
across platforms and live in [`../fact-sheets/`](../fact-sheets/). These
documents describe what we *intend to build*, the rationale, and the
trade-offs being weighed. Many will move into permanent capability
coverage (a fact sheet) once shipped; some will be archived if the
proposal is dropped.

If a doc you want to add answers "does X work on platform Y?", it
belongs in `../fact-sheets/`. If it answers "how should we approach
building X?" or "here is the proposed shape of feature Y", it belongs
here.

## Current design specs

| Doc | Subject |
|---|---|
| [admin-telemetry-suite.md](admin-telemetry-suite.md) | Operator-facing admin + telemetry surface for live SLM-OS shells (per-consumer enable/disable, hot-swap of policies, streaming telemetry feed). |
| [gpu-per-op-dispatch.md](gpu-per-op-dispatch.md) | Replace name-based whole-graph GPU eligibility with graph-aware per-op dispatch. |
| [gpu-policy-models.md](gpu-policy-models.md) | Wire AI-scheduler and page-eviction policy models to the same GA10B compute-dispatch path used by the MNIST inference engine. |
| [gpu-slm-handoff.md](../archive/plans/gpu-slm-handoff.md) (archived) | Historical (kexec path removed in ADR 0018): pre-kexec SLM model staging + bare-metal pushbuffer dispatch for the SLM integration milestones (M6.A → M6.D). |
| [slm-gpu-program.md](slm-gpu-program.md) | How the whole-forward GPU program (ADR 0003) is built and checked, with its hardware measurements. |
| [slm-integration.md](slm-integration.md) | Full design for end-to-end Qwen2.5-1.5B Q4_K_M inference on Jetson Orin Nano: target SLM rationale, runtime stack, memory plan, GPU integration paths, CLI surface, telemetry plan. |

## See also

- [`../fact-sheets/`](../fact-sheets/) — descriptive per-capability cross-platform coverage.
- [`../contracts/`](../contracts/) — stable interface contracts (formats, layouts).
- [`../archive/plans/`](../archive/plans/) — multi-phase plans of record (archived) (delivery milestones, not capability docs).
