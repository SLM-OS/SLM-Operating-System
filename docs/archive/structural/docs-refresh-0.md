# Documentation refresh, phase D0: audit and plan (2026-12-06)

PR #1406, branch `docs-refresh/d0`, base `a0f8ef54` (origin/main, 2026-12-06). Read-only audit; this file
is the only change. No code, script, skill, ADR body or CLAUDE.md rule was edited, and no lab
board was used.

**Why this exists.** The owner went looking for Qwen GPU-inference performance on Jetson and
found nothing. The numbers exist, but only inside ADRs (0001, 0003, 0005, 0018), one design
doc and the archived gauntlet notes. The figure most of them quote (49.5 tok/s) predates GQA on
tensor cores; the design doc also gives 53.0 tok/s after that change, without a sha or date;
P6 measured 53.56 to 53.79 tok/s on the production image on 2026-12-04, with clocks recorded,
in an archived table. Ollama has never been measured.
D0 audits every document against main and produces: per-doc verdicts with evidence, a target
structure, the D1 measurement list, the D2 rewrite batches and issues for contradictions where
the code may be the wrong side.

## Contents

1. Summary
2. Scope and method
3. Verdict table (all 122 documents)
4. The ten most harmful stale claims
5. README.md (D2 batch 1)
6. Target structure for docs/
7. D1 measurement list
8. D2 batch plan
9. Code-side contradictions: issues filed
10. Cross-cutting findings
11. Blind critic
12. Appendix A: per-document records

## 1. Summary

| Verdict | Docs |
|---|---|
| keep (possibly with small fact fixes) | 40 |
| rewrite (including 3 splits) | 53 |
| merge into another doc | 12 |
| archive | 7 |
| deferred to an in-flight owner | 10 |
| **total** | **122** |

The deferred ten are the networking follow-up's eight (networking.md, ssh.md, testing.md,
the three files under docs/testing/, fact-sheets/networking.md, fact-sheets/testing.md) and the
#1365 lock gauntlet's two (scheduler.md, smp.md). Three more docs carry a D0 verdict but are
handed to the same owners because they overlap those docs: net-driver-checklist.md (keep) and
net-dma-coherence.md (archive) to the networking follow-up, fact-sheets/smp.md (rewrite) to
#1365. So 13 docs are handed off in all. Their records are complete in Appendix A, so each owner
gets the findings. Lock-related sections inside other docs are marked deferred in their records
too. The networking follow-up has no tracking issue (the open networking tracker, #386, covers
xHCI robustness only); the assignment of networking.md, ssh.md, testing.md and docs/testing/ to
it is the project owner's.

Headline findings:

- **The headline result is missing from every page a reader would open.** README.md and
  architecture.md state no inference number and no comparison with Linux. The comparison with
  llama.cpp CUDA exists only in ADR 0001/0005 and `docs/design/slm-gpu-program.md`, mostly at the
  pre-#1167 figure (49.5 tok/s vs 43.0); the design doc's post-#1167 53.0 tok/s has no sha or
  date. The current production-image figure (53.56-53.79 tok/s, P6 cell (c), clocks recorded) is
  only in `docs/archive/structural/sunset-3/P6/tables.md` (ADR 0018 cites the K4 range). TTFT has
  been measured only on 63 to 64-token prompts.
- **Three status pages contradict the GPU program.** fact-sheets/gpu-inference.md,
  fact-sheets/slm-integration.md and fact-sheets/README.md say RoPE, SwiGLU and the LM head
  still run on the CPU; the GPU program runs the whole forward pass.
- **The Linux comparison table in benchmarks.md rests on benches that do not measure what they
  are named after**: `bench context` never switches tasks, `bench irq` involves no interrupt,
  `bench ipc` is one task talking to itself (#1394). "177x faster than Linux" is unsupported.
- **Status text from before the kexec sunset, EL2 and coherency changes is still current
  text.** Pi 5 and Jetson are called cooperative-only in eight docs (pi5-baremetal-status,
  fact-sheets/README, fact-sheets/ai-scheduler, jetson-cbb-report, getting-started, benchmarks,
  testing, fact-sheets/testing). The Jetson console is UARTA on the 40-pin header in four
  (boot-sequence, memory-map, platform-abstraction, uart-hardware) plus lab-operations. The
  incoherent-cache (NC) design appears in five (mmu, net-dma-coherence, net-driver-checklist,
  tutorials/performance, pi5-baremetal-status).
- **Lab-safety and security text.** One deploy doc recommends an EEPROM firmware that breaks the
  Pi 5 console; three docs publish lab credentials; security.md says the SSH daemon is on by
  default (it is off) and does not mention the unauthenticated telnet server that is.
- **12 issues filed** (#1394 to #1405) for code that may be wrong where the doc looks like the
  spec. Two are memory-safety or correctness: the ONNX loader overruns its weight block for
  models over 2 MB (#1395), and `smp_notify_cpu` cannot wake the default WFI idle loop (#1396).
  Both come from reading the code and were not reproduced (no builds or lab in D0); the issues
  say so.

## 2. Scope and method

In scope: every file under `docs/` except `docs/archive/`, ADR bodies (`docs/adr/00*.md`, used
as evidence), `docs/evidence/` and `docs/perf/context-switch.md`; plus README.md and the three
CLAUDE.md files (audit only; no rewrite of their rule sections is proposed). That is 118 files
under docs/ plus 4 = 122, every one with a record in Appendix A (checked by script: 0 missing).

Not audited, though reader-facing and outside docs/: `LICENSES.md`, `deploy/pi5/README.md`,
`tools/tfa-patches/README.md`, `bench/475/README.md` and the `host-tools/*/README.md` files.
Batches 0, 1 and 5 depend on the first three (licence statement, Pi 5 card contents, armstub
and BL31 provenance): each of those batches reads them first.

Method. Eleven area auditors (sub-agents) read their docs in full and checked claims against
the code at `a0f8ef54`, merged ADRs and git history, under one brief: every stale claim needs
`doc:line` for the claim and `code:line`, `ADR:line` or a commit for the truth; anything
without evidence went to "unverified suspicions". Code-side contradictions were re-verified by
the plan author before filing (section 9). The blind critic in section 11 re-checked a sample.

Areas: A onboarding; B1 performance and small fact sheets; B2a GPU and design; B2b models and
SLM runtime; C1 kernel core; C2 kernel services; D1a Jetson hardware investigations; D1b deploy,
lab and demos; D2 Pi 5 and Hailo; E eviction and scheduler research; F in-flight networking and
testing, plus the CLAUDE.md files.

Archive rule applied: archive only what describes a removed or abandoned system (kexec on
Jetson, the December 2025 design, abandoned plans). The seven archive verdicts and their grounds
(jetson-tcu.md was an eighth until critic round 1 showed it still describes the live console
path; it is now a split):

| Doc | Ground |
|---|---|
| design/gpu-per-op-dispatch.md | abandoned plan: never started; its blocker (#258) closed; GPU work went to the GPU program |
| net-dma-coherence.md | built on the incoherent-cache model removed by ADR 0007 and on NICs never built (GENET, EQOS); #203 and #25 closed |
| jetson-camera-imx219-plan.md | plan whose approach was abandoned (direct NVCSI/VI MMIO, RCE inherited from kexec); the camera shipped through RCE only. Status numbers move to the new camera reference first |
| jetson-camera-nvcsi-driver-notes.md | dead end: NVCSI is RTCPU-exclusive on T234 |
| jetson-camera-vi-driver-notes.md | dead end: direct VI programming; facts move to the camera reference |
| hailo-dma-content-diff-plan.md | executed plan for the abandoned Hailo inference investigation (#682/#1001 closed not planned, ADR 0017) |
| pi5-ai-hat-plan.md | abandoned plan (same) |

The Hailo docs that describe code still built by default (`CMakeLists.txt:880-898`) stay as
reference. Two more docs are archive candidates on their merits but sit with in-flight owners
(docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md) or are partial archives inside a kept doc
(the kexec History of jetson-pcie-investigation.md, lines 278-918; eviction.md lines 775-891).


## 3. Verdict table

Batch = D2 batch in section 8 (`net` and `lock` = handed to the in-flight owner). Size and
reasons are in each record in Appendix A.

| Doc | Lines | Last touched | Area | Verdict | Batch | Verdict detail (abridged) |
|---|---|---|---|---|---|---|
| `README.md` | 161 | 2026-12-04 | A | rewrite | 1 | rewrite (M). Add a results paragraph with provenance, what-runs-where table, policy thesis, correct x86 status, correct CI wording, full... |
| `docs/architecture.md` | 549 | 2026-12-04 | A | keep | 1 | keep, with small edits (S): fix RTL8168 lines, userelf line ref, provenance header, add results paragraph. Lock/lifecycle sections deferr... |
| `docs/getting-started.md` | 396 | 2026-12-04 | A | rewrite | 4 | rewrite (M). Replace Pi 5 section with a link to docs/deploy/pi5-sdcard.md, fix scheduler/x86 claims, drop size table or regenerate it wi... |
| `docs/setup.md` | 393 | 2026-12-04 | A | rewrite | 4 | rewrite (S-M). Keep sections 1-6; move Hailo section to docs/hailo-toolchain.md with a frozen banner; replace the Jetson layout section w... |
| `docs/building.md` | 758 | 2026-12-04 | A | rewrite | 4 | rewrite (L). Make it the single build/config reference (merge build-config parts of getting-started into it), drop Windows/Google Drive,... |
| `docs/troubleshooting.md` | 476 | 2026-12-04 | A | rewrite | 4 | rewrite (M). Drop Windows and nonexistent-API advice, fix sizes from config.h, add the Jetson EL3/C8/labctl symptoms. |
| `docs/components.md` | 377 | 2026-05-16 | A | merge | 4 | merge into a single component doc with component-development.md and tutorials/component.md (M). Keep components.md as the reference (API,... |
| `docs/component-development.md` | 258 | 2026-11-07 | A | merge | 4 | merge into tutorials/component.md (S); the two are near-duplicates. |
| `docs/component-isolation.md` | 156 | 2026-11-05 | A | keep | 7a | keep, update (S). |
| `docs/code-review-standards.md` | 50 | 2026-11-05 | A | keep | 4 | keep. |
| `docs/future-work.md` | 256 | 2026-12-04 | A | rewrite | 4 | rewrite (M): reduce to open items each with an issue number, move shipped items out, archive the effort/priority snapshot (or move it to... |
| `docs/security.md` | 312 | 2026-12-04 | A | keep | 7b | keep, update (S). Coordinate SSH sections with the networking follow-up (deferred owner for ssh.md/networking.md). |
| `docs/fact-sheets/README.md` | 67 | 2026-12-04 | A | keep | 1 | keep, update (S). It is the right index; the three H rows need fixing first. |
| `docs/adr/README.md` | 71 | 2026-12-04 | A | keep | 4 | keep (S edit for :4-6). |
| `docs/design/README.md` | 32 | 2026-12-04 | A | keep | 2 | keep, update (S). |
| `docs/deploy/README.md` | 108 | 2026-12-04 | A | keep | 5 | keep (S). |
| `docs/contracts/README.md` | 30 | 2026-05-08 | A | keep | 4 | keep. |
| `docs/reference/README.md` | 36 | 2026-05-08 | A | merge | 4 | merge into getting-started.md "Reference Cache" and delete the directory, or keep as-is (S). It is the only file in docs/reference/. |
| `docs/tutorials/component.md` | 384 | 2026-11-07 | A | keep | 4 | keep as the merged component how-to (absorb component-development.md) (S-M). |
| `docs/performance.md` | 141 | 2026-12-04 | B1 | merge | 2 | merge into benchmarks.md (or make benchmarks.md the single results doc and this a one-page summary that links to it). Two docs with confl... |
| `docs/benchmarks.md` | 989 | 2026-12-04 | B1 | rewrite | 2 | rewrite (L). Split into a results doc with every number carrying provenance and the AI-policy material moved to scheduler.md and eviction... |
| `docs/cross-platform-inference-bench.md` | 202 | 2026-12-04 | B1 | merge | 2 | merge into benchmarks.md (MNIST and kernel-throughput section), with x86-64 and Pi 5 rows captured or the platforms dropped. Size S-M. |
| `docs/tutorials/performance.md` | 301 | 2026-12-04 | B1 | rewrite | 2 | rewrite (M). Keep the structure; fix sizes and build defaults against `config.h`, `Makefile` and `Cargo.toml`; replace the results table... |
| `docs/fact-sheets/boot.md` | 66 | 2026-12-04 | B1 | keep | 2 | keep (fix the boot-time row with conditions and P6 figures). Size S. |
| `docs/fact-sheets/components.md` | 55 | 2026-12-04 | B1 | keep | 4 | keep (S fix). |
| `docs/fact-sheets/ipc.md` | 62 | 2026-11-07 | B1 | keep | 7b | keep, with the lock and coherency rows marked "deferred (#1365)". Size S. |
| `docs/fact-sheets/lua.md` | 43 | 2026-05-08 | B1 | keep | 7b | keep (S: regenerate the binding lists from `lua_slm.c`). |
| `docs/fact-sheets/memory.md` | 53 | 2026-12-04 | B1 | keep | 7a | keep (S fix; lock row deferred #1365). |
| `docs/fact-sheets/shell.md` | 60 | 2026-12-04 | B1 | keep | 7b | keep (S; the UART-lock row deferred to #1365; network rows deferred to networking owner). |
| `docs/fact-sheets/storage.md` | 47 | 2026-05-16 | B1 | keep | 7b | keep (S-M fix; add a Jetson model-delivery row). |
| `docs/fact-sheets/gpu-inference.md` | 49 | 2026-12-04 | B2a | rewrite | 2 | rewrite (S-M, about 1.5 h). Reasons: the Skipped section contradicts the matrix, the link is dead, the headline LLM number is missing, an... |
| `docs/design/slm-gpu-program.md` | 262 | 2026-12-05 | B2a | keep | 2 | keep, edit (S-M, about 1-2 h). Label the pre-#1167 table, fix the "until a reboot" line, merge the two concurrency sections, and add a cu... |
| `docs/design/slm-integration.md` | 694 | 2026-12-04 | B2a | rewrite | 2 | rewrite (L, about 4 h). Split it into a current "SLM on SLM-OS" reference (CLI, memory, paths, measured numbers) and move the original de... |
| `docs/design/gpu-per-op-dispatch.md` | 255 | 2026-12-04 | B2a | archive | 2 | archive (abandoned plan). It was never filed or started, its blocker is gone, and GPU work went to the GPU program and the cold pipelines... |
| `docs/design/gpu-policy-models.md` | 356 | 2026-12-04 | B2a | keep | 6 | keep, edit (S, under 1 h). Close PR-6, fix the paths and line refs, and move the kexec-era timings into a "history" paragraph. |
| `docs/design/gpu-weights-pool.md` | 458 | 2026-12-04 | B2a | keep | 7b | keep, edit (S, under 1 h). Fix the layer count, add a status column to W1-W8, add an index entry. Optionally condense the kexec sections. |
| `docs/design/admin-telemetry-suite.md` | 502 | 2026-12-04 | B2a | rewrite | 7b | rewrite (M, about 2 h). Turn it into an "as built" reference (or merge into docs/demo-admin.md plus fact-sheets/lua.md), keep the deferra... |
| `docs/gpu.md` | 392 | 2026-12-04 | B2a | rewrite | 2 | rewrite (M, about 2-3 h). Keep the HAL API reference (it matches kernel/gpu/gpu.h:39-56 exactly), replace the Jetson "Future" and GSP sec... |
| `docs/gpu-compute.md` | 251 | 2026-12-04 | B2a | merge | 2 | merge into docs/gpu.md (M, as part of the gpu.md rewrite). The body contradicts its own header. |
| `docs/nvidia-gsp.md` | 480 | 2026-11-11 | B2a | keep | 8 | keep, edit (S, under 1 h). Fix the implementations table, the Jetson conclusion and the "discrete" qualifier. Audience: researcher/histor... |
| `docs/x86-64-gpu-inference-status.md` | 1194 | 2026-11-04 | B2a | rewrite | 8 | rewrite (M, about 2 h). Keep §1/§2/§5/§6 as the x86 reference; replace §0/§4.1 with "Jetson done by another path"; move the session diary... |
| `docs/api/inference.md` | 655 | 2026-04-27 | B2b | rewrite | 3 | rewrite (M) — core engine signatures are still right (run_inference, EngineError, BumpAllocator, InferenceEngine fields all match engine.... |
| `docs/api/model-loader.md` | 479 | 2026-04-08 | B2b | rewrite | 3 | rewrite (M) — merge with api/inference.md into one ONNX engine reference. |
| `docs/api/runtime.md` | 384 | 2026-05-05 | B2b | rewrite | 7b | rewrite (L) — needs an SLM section and fixed component/msg_router signatures; consider generating the function list from slm_ffi.h. |
| `docs/model-memory.md` | 348 | 2026-11-06 | B2b | rewrite | 3 | rewrite (M) — split: keep the allocator design (updated structs, eviction hook), drop the Phase-5 loader appendix (it duplicates api/mode... |
| `docs/onnx-support.md` | 205 | 2026-11-03 | B2b | rewrite | 3 | rewrite (S-M) — keep as the canonical ONNX page; fold tutorials/models.md's reference tables into it. |
| `docs/tutorials/models.md` | 296 | 2026-04-27 | B2b | rewrite | 3 | rewrite (S) — keep as the task-oriented tutorial, drop duplicated reference tables, fix the load path. |
| `docs/tutorials/slm-models.md` | 221 | 2026-12-06 | B2b | rewrite | 3 | rewrite (M) — lead with ADR 0002 boot delivery; keep xload as the host fallback; fix pools/vocab/sizes. |
| `docs/tutorials/slm-prompt.md` | 244 | 2026-12-04 | B2b | rewrite | 3 | rewrite (S) — the verb/telemetry/sampler sections are current and good; fix the prerequisites, the example banner, and the runner paragra... |
| `docs/tutorials/slm-component.md` | 275 | 2026-12-04 | B2b | keep | 3 | keep (S edit: fix row 25, label example numbers). |
| `docs/deploy/slm-modelctl.md` | 189 | 2026-05-08 | B2b | keep | 3 | keep (S: add missing flags, rename note, labctl-CLI caveat). Last validation dates (pi-5-2) are undated — note April 2026 (script last ch... |
| `docs/deploy/slm-put.md` | 129 | 2026-05-08 | B2b | keep | 3 | keep (S). |
| `docs/contracts/runtime-blob-formats.md` | 430 | 2026-05-15 | B2b | keep | 3 | keep (S: add provenance for the 9 MB / 450 K figures). |
| `docs/fact-sheets/slm-integration.md` | 42 | 2026-11-07 | B2b | rewrite | 2 | rewrite (S) — update rows 11, 21, 22, 27, add a measured-performance row citing ADR 0003/0005. |
| `docs/boot-sequence.md` | 510 | 2026-12-04 | C1 | rewrite | 7a | rewrite (M) — keep the EL/QEMU tutorial material only if trimmed; restructure into a per-platform "how SLM-OS boots" doc (QEMU, Pi 5, Jet... |
| `docs/memory-map.md` | 416 | 2026-12-04 | C1 | rewrite | 7a | rewrite (M) — keep the #1207 free-list rules section (accurate: `BLOCK_FREE_HEAD` pmm.c:63, `free_list_add` checks pmm.c:308-322); replac... |
| `docs/mmu.md` | 638 | 2026-11-02 | C1 | rewrite | 7a | rewrite (M) — keep the TLB/#1070 section and the attribute tables; replace the VA-layout, TTBR and enable-sequence material with the real... |
| `docs/platform-abstraction.md` | 655 | 2026-12-04 | C1 | rewrite | 7a | rewrite (M) — the DTB section (:181-308) is current and valuable; the per-platform tables, QEMU-vs-Jetson section and Pi 5 notes are stal... |
| `docs/uart-hardware.md` | 440 | 2026-12-04 | C1 | rewrite | 7a | rewrite (S-M) — register references are fine; every driver/file/behaviour statement for Pi 5 and Jetson must be redone from uart_rp1.c /... |
| `docs/pmu-bringup.md` | 124 | 2026-05-15 | C1 | keep | 7a | keep (S edit) — update the "after #871/#872 lands" wording, mark the Jetson verification as kexec-era and re-run `pmu probe` on a UEFI-di... |
| `docs/api/kernel.md` | 849 | 2026-04-26 | C1 | keep | 7a | keep with S-M edit (accurate for ~95% of entries; fix the listed items, add the user-VMM and PMM additions); scheduler/policy/lock subsec... |
| `docs/api/syscalls.md` | 356 | 2026-11-05 | C1 | rewrite | 7a | rewrite (M) — table, stubs, frame size, EL and fault sections all need redoing; descriptions of syscalls 0-6 can be kept with small fixes. |
| `docs/ipc.md` | 461 | 2026-11-04 | C2 | rewrite | 7b | rewrite (M, 1-2 h) — priority section is wrong end to end; router section is current and can stay. |
| `docs/vfs.md` | 366 | 2026-11-07 | C2 | merge | 7b | merge into docs/filesystem.md (S-M) — one storage doc (VFS + LittleFS + /boot/models) removes the triplicated mount/shell sections. |
| `docs/filesystem.md` | 533 | 2026-04-26 | C2 | rewrite | 7b | rewrite (M) and absorb vfs.md — storage doc with a per-platform table (Pi 5/QEMU persistent, Jetson/x86 RAM). |
| `docs/ffi.md` | 787 | 2026-12-05 | C2 | rewrite | 7b | rewrite (L, >3 h if the catalog is kept by hand; M if the catalog is replaced by header pointers plus conventions). |
| `docs/lua.md` | 472 | 2026-12-04 | C2 | rewrite | 7b | rewrite (M) — tables are mostly right; Limitations/Future sections contradict the tables and the binding list is ~35 entries short. |
| `docs/shell.md` | 1030 | 2026-12-04 | C2 | rewrite | 7b | rewrite (L) — generate the command list from the tables (or add a host check that every registered name appears), add the `slm`, SSH, tra... |
| `docs/contracts/device-file-contract.md` | 78 | 2026-05-08 | C2 | keep | 7b | keep (S edit: add the platform table and `/boot/models`). |
| `docs/net-dma-coherence.md` | 282 | 2026-12-04 | C2 | archive | net | archive. Ground under the archive rule: it is built on the incoherent-cache model that ADR 0007 removed and on NICs that were never built... |
| `docs/net-driver-checklist.md` | 187 | 2026-11-11 | C2 | keep | net | keep (S-M edit: driver names, op count, test count/limit, IRQ reason, archive targets, Jetson guard rules). Deferral note: networking doc... |
| `docs/sched-trace-format.md` | 189 | 2026-11-11 | C2 | keep | 6 | keep (S: fix the scheduler.md link, mark Lua admin requirement, attach provenance or drop the 42 µs figure). |
| `docs/jetson-camera-imx219-driver-notes.md` | 867 | 2026-12-04 | D1a | rewrite | 8 | rewrite (M) into `docs/jetson-camera.md`, the single camera reference. Fix the LICENSE claim, pull in the RCE/VI wire-format essentials a... |
| `docs/jetson-camera-imx219-plan.md` | 1082 | 2026-12-04 | D1a | archive | 8 | archive (to docs/archive/plans/). Ground under the archive rule: the plan's approach was abandoned (direct NVCSI/VI MMIO, RCE inherited f... |
| `docs/jetson-camera-nvcsi-driver-notes.md` | 454 | 2026-12-04 | D1a | archive | 8 | archive (docs/archive/investigations/). In the reference, keep one paragraph: "NVCSI is RTCPU-exclusive on T234; direct MMIO reads all-on... |
| `docs/jetson-camera-vi-driver-notes.md` | 576 | 2026-12-04 | D1a | archive | 8 | archive. Move TL;DR items 1-5 (doc:83-112) into `docs/jetson-camera.md` as the "why everything goes through RCE" paragraph. |
| `docs/jetson-camera-rtcpu-ivc-driver-notes.md` | 1188 | 2026-12-04 | D1a | rewrite | 8 | split. Move "IVC ring transport" gotchas 1-2, region placement, notify path, the CH_SETUP / VI request layouts, memoryinfo ring, chansel... |
| `docs/jetson-camera-tegra-gpio-notes.md` | 300 | 2026-12-04 | D1a | merge | 8 | merge into `docs/jetson-camera.md` (one "GPIO and pinmux" subsection: PH.06, PCC.03, polarity, register addresses). Archive the rest. S. |
| `docs/jetson-cbb-report.md` | 534 | 2026-12-04 | D1a | rewrite | 8 | rewrite (M). Keep a ~100-line current doc: what CBB is; reachable vs blocked table (UARTA, OP-TEE carveout, fuses, QSPI, INA3221 if confi... |
| `docs/jetson-pcie-investigation.md` | 918 | 2026-12-04 | D1a | rewrite | 8 | split. Rename lines 1-276 to `docs/jetson-pcie-c8.md` (or keep the name) as the C8 bring-up reference; small edit (S). Move the History (... |
| `docs/jetson-tcu.md` | 267 | 2026-12-04 | D1a | rewrite | 8 | split (revised after critic round 1: it still describes the live console path and is cited by `docs/jetson-boot.md:134,272`). Move the HS... |
| `docs/jetson-boot.md` | 285 | 2026-12-04 | D1b | keep | 5 | keep (S edit): fix the boot time, QEMU RAM, add the 45 s rule; consider trimming the duplicated deploy recipe to a pointer. |
| `docs/deploy/jetson-uefi-direct.md` | 1274 | 2026-12-05 | D1b | rewrite | 5 | rewrite (L). Content is accurate but the file mixes four audiences in 1274 lines. Split: (a) deploy/lab-operator guide (setup, provisioni... |
| `docs/deploy/pi5-sdcard.md` | 300 | 2026-05-16 | D1b | rewrite | 5 | rewrite (M): fix tryboot file names, prompt, EEPROM wording; add armstub provisioning; drop board names. |
| `docs/deploy/pi5-sdwire.md` | 186 | 2026-11-02 | D1b | rewrite | 5 | rewrite (S): MCP-only recipes, correct firmware version, reconcile boot time and dual-boot-card stance with the skill. |
| `docs/deploy/x86-64-ssd.md` | 180 | 2026-11-02 | D1b | keep | 5 | keep (S): rename, fix cmake path, MCP-only recipes, add x86-hw-validate. |
| `docs/lab-operations.md` | 491 | 2026-12-05 | D1b | rewrite | 5 | rewrite (M): MCP-first, remove internal contradictions and the dead Jetson header-UART material, add #1329 and the serialization/claim ru... |
| `docs/demo.md` | 331 | 2026-12-04 | D1b | rewrite | 5 | rewrite (M): fix prompt, script list, readings; mark the Hailo demo as load/probe only (frozen, inference wedges); add camera and SLM dem... |
| `docs/demo-admin.md` | 335 | 2026-12-04 | D1b | keep | 5 | keep (S): fix the eviction toggle text, status date, label sample numbers as illustrative, point to the `slm` path. |
| `docs/hailo-inference-wedge.md` | 538 | 2026-11-14 | D2 | keep | 9 | keep (canonical closed-result record; plain English, no second person). Small edits: state the GitHub close reason and the ADR 0017 freez... |
| `docs/hailo-protocol-architecture.md` | 197 | 2026-11-14 | D2 | merge | 9 | merge into hailo-inference-wedge.md. The ruled-out table and capture procedure are already covered by wedge §3-§4 and the Artifacts list.... |
| `docs/hailo-lifecycle.md` | 957 | 2026-11-14 | D2 | keep | 9 | keep, with a short refresh (it is the only code-level map of a subsystem that still builds by default). Fix Phase 4 (CONFIG_STREAM/WRITE_... |
| `docs/hailo-re-corpus-format.md` | 271 | 2026-11-14 | D2 | merge | 9 | merge into host-tools/hailo-re-driver/README.md (the spec belongs beside its only consumers), or archive with a pointer from the wedge do... |
| `docs/hailo-re-replay-step.md` | 83 | 2026-11-14 | D2 | merge | 9 | merge into host-tools/hailo-re-driver/README.md together with the corpus format (both describe one frozen RE pipeline). S. |
| `docs/hailo-dma-content-diff-plan.md` | 207 | 2026-11-14 | D2 | archive | 9 | archive (executed plan for an abandoned investigation; the result lives in the wedge doc §3.4, which links here at :225 and :531: repoint... |
| `docs/hailo-toolchain.md` | 234 | 2026-11-14 | D2 | keep | 9 | keep, with edits (reference for build flags and scripts that still exist and still build). Fix the false auto-load claim, add the inferen... |
| `docs/pi5-ai-hat-plan.md` | 1656 | 2026-11-14 | D2 | archive | 9 | archive (abandoned plan with a running log; the result is in the wedge doc, the decision in ADR 0017). Repoint the inbound links: `hailo-... |
| `docs/pi5-pcie1-registers.md` | 482 | 2026-05-08 | D2 | rewrite | 9 | rewrite (or fold the still-correct register tables, §1–§4, into hailo-lifecycle.md Phase 1 and drop §5–§7). The PCIe driver is shared cod... |
| `docs/pi5-baremetal-status.md` | 435 | 2026-11-16 | D2 | rewrite | 9 | rewrite (current Pi 5 status page: EL2/VHE, hardware preemption, coherency, networking, open issues; move the April history, UART RX fix... |
| `docs/pi5-dual-boot-setup.md` | 386 | 2026-11-02 | D2 | rewrite | 5 | rewrite (keep the procedure, which is the only record of how to build the card; fix MCP tool names, second person, board-specific state,... |
| `docs/eviction.md` | 1208 | 2026-12-04 | E | rewrite | 6 | rewrite (M-L, ~3-4 h). The reference parts (policies, CACHEUS, allocator integration, e2e harness, contracts) are accurate; the latency s... |
| `docs/eviction-extended-features.md` | 74 | 2026-04-16 | E | merge | 6 | merge into docs/eviction.md (S, <1 h): one short "Feature vector: wired vs placeholder slots, candidate extensions" subsection; the rest... |
| `docs/eviction-online-retraining.md` | 139 | 2026-04-22 | E | rewrite | 6 | rewrite small (S) as a "status of the online-learning plan" note (Phase 3 done via runtime blobs, Phases 1/2/4 not started), or merge int... |
| `docs/eviction-xgboost-graduation.md` | 281 | 2026-12-04 | E | rewrite | 6 | rewrite (S-M, ~1 h): remove "until Phase 2 lands" text, fix line refs, drop second person, update #961 status. Keep as a separate procedu... |
| `docs/fact-sheets/ai-eviction.md` | 36 | 2026-05-09 | E | rewrite | 6 | rewrite (S, <1 h). Three H errors in a 36-line sheet. |
| `docs/fact-sheets/ai-scheduler.md` | 80 | 2026-11-06 | E | rewrite | 6 | rewrite (S-M, ~1 h). |
| `docs/fact-sheets/smp.md` | 40 | 2026-11-11 | E | rewrite | lock | rewrite small (S). Sheet is mostly accurate after #1193. |
| `docs/fact-sheets/preemption.md` | 88 | 2026-12-04 | E | keep | 7a | keep (trivial fixes, S). |
| `docs/work-stealing-bench.md` | 225 | 2026-12-04 | E | rewrite | 6 | rewrite (M, 1-2 h): every result predates #777/#1047/#1193 and the Jetson row is kexec; needs a re-capture section and the default-build... |
| `docs/scheduler.md` | 1443 | 2026-11-16 | E | deferred | lock | deferred (#1365 lock gauntlet); underneath that, rewrite, L (>3 h). Move the #1263 measurement narrative to an evidence/archive doc. |
| `docs/smp.md` | 719 | 2026-11-16 | E | deferred | lock | deferred (#1365 lock gauntlet); underneath that, rewrite, M-L (~3 h). Not an archive candidate, because it describes a live system. |
| `docs/networking.md` | 1889 | 2026-12-06 | F | deferred | net | deferred (networking follow-up). When it is picked up: rewrite the top (status, diagram, driver table, ENABLE_NETWORKING default, Jetson... |
| `docs/ssh.md` | 213 | 2026-12-06 | F | deferred | net | deferred (networking follow-up). Mostly accurate; needs a status line that separates kexec-era from UEFI-direct validation, the NET_SSHD-... |
| `docs/testing.md` | 1545 | 2026-12-06 | F | deferred | net | deferred (networking follow-up). The top half (:1-537: framework, known failures, network requirement, filter, fault dumps, PMM checks) i... |
| `docs/testing/test-pc-linux-vfio-setup.md` | 304 | 2026-11-02 | F | deferred | net | deferred (networking follow-up). Keep as a lab-operator guide (it is still the linked VFIO reference from docs/deploy/x86-64-ssd.md:164,... |
| `docs/testing/test-pc-vfio-postinstall.sh` | 71 | 2026-04-14 | F | deferred | net | deferred (networking follow-up). Keep beside the guide (it is not documentation, just a script stored under docs/). Consider moving it to... |
| `docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md` | 262 | 2026-12-04 | F | deferred | net | deferred (networking follow-up). On its merits it should be archived (historical): it is a dated dead-end log whose recommendations were... |
| `docs/fact-sheets/networking.md` | 133 | 2026-12-04 | F | deferred | net | deferred (networking follow-up). Fix the SSH rows, the x86-64 HW column and the Jetson host-key cell; replace the duplicated RJ45 table w... |
| `docs/fact-sheets/testing.md` | 63 | 2026-12-04 | F | deferred | net | deferred (networking follow-up). Needs a near-complete refresh of the matrix rows (CI, hardware harness, preemption, counts). Size S. |
| `CLAUDE.md` | 481 | 2026-12-04 | F | keep | 10 | keep, fix facts (four small edits: attribute 941.5/940.6 to SLM-OS with Linux 941.4/931.5 beside it, date/re-measure the preemption figur... |
| `kernel/CLAUDE.md` | 927 | 2026-12-04 | F | keep | 10 | keep, fix facts (context.S path, PMM order table, the April status paragraph, footer). Size S. |
| `runtime/CLAUDE.md` | 559 | 2026-11-11 | F | keep | 10 | keep, fix facts (heap sizes, BUILD_TYPE default, crate tree/module table, stack size, #141 wording, footer). Size S. |

Counts: keep 40, rewrite 53, merge 12, archive 7, deferred 10; total 122.


## 4. The ten most harmful stale claims

Ranked by how badly they mislead a reader about what works, how to deploy, or a headline number.
Full evidence is in each doc's record in Appendix A.

1. **The headline inference number is stale and hidden.** Current docs quote decode 49.5 tok/s
   against llama.cpp's 43.0 (`docs/design/slm-gpu-program.md:117-127`,
   `docs/design/slm-integration.md:479-484`). Those runs predate GQA on tensor cores (#1167,
   PR #1178, d2bc4a46). The design doc does add "53.0 tok/s" after #1167
   (`docs/design/slm-gpu-program.md:72-73`) without a sha, date or clocks. The current
   production-image figure is 53.559 to 53.785 tok/s on p1 to p3, mean 53.726 (I arm,
   `docs/archive/structural/sunset-3/P6/tables.md:109-116`, jetson-nano-2, image I-jetson-prod
   cae637f7, NDIV 135, EMC 3199 MHz, GPC 1020 MHz, 2026-12-04; the B arm of the same cell spans
   53.394 to 53.811), and it is in no current doc. README.md and architecture.md state no
   inference figure at all.
2. **"The full Qwen forward pass is not on the GPU."** `docs/fact-sheets/gpu-inference.md:35`
   ("RoPE, SwiGLU, LM-head are scoped..."), `docs/fact-sheets/slm-integration.md:21-22`
   ("partial — RoPE, SwiGLU, LM-head still CPU"), `docs/fact-sheets/README.md:50` ("partial
   GPU"), `docs/design/slm-integration.md:74,77,640`. Truth: the GPU program emits every op
   (`runtime/src/slm/gpu_program.rs:637-708`; ADR 0003). The gpu-inference fact sheet also links
   `docs/design/gpu-qmd-per-dispatch.md` (:35, :47), which does not exist.
3. **The kernel-latency figures and the Linux ratios measure the wrong thing.** "Context switch
   77 ns", "177x faster", "IPC 263x faster" (`docs/benchmarks.md:954-955`,
   `docs/performance.md:15-50`). `bench context` re-picks itself without switching
   (`kernel/src/shell_sys.c:935-943`, `kernel/sched/sched.c:1140-1143,2766`); `bench irq` times
   `yield()` (`shell_sys.c:979-1021`); `bench ipc` is send-then-receive in one task
   (`shell_sys.c:1025-1055`). Filed as #1394.
4. **"Why SLM-OS is faster" describes another OS** (`docs/benchmarks.md:969-974`): "all code
   runs in kernel mode (EL1)" (Pi 5 and Jetson run at EL2 + VHE, ADR 0009), "8-priority
   cooperative" (hardware-timer preemption is the default, `Makefile:83,96-97`), "no syscall
   overhead" (10 EL0 syscalls, `kernel/include/syscall.h:22-32`), "zero-copy message queues"
   (`kernel/ipc/ipc.c:363` copies).
5. **Pi 5 and Jetson called cooperative-only, timer IRQs blocked.**
   `docs/pi5-baremetal-status.md:4,10`, `docs/fact-sheets/README.md:38`,
   `docs/fact-sheets/ai-scheduler.md:27`, `docs/jetson-cbb-report.md:166,219`,
   `docs/getting-started.md:9`, `docs/testing.md:695-697`. Truth: `SECONDARY_PREEMPT ?= ON` for
   RASPI5 (`Makefile:96-97`), `JETSON_HW_TICK ?= ON` (`Makefile:83`), CMake defaults
   (`CMakeLists.txt:370-381`). pi5-baremetal-status.md also has Pi 5 dropping to EL1
   (`:13,352`), against ADR 0009.
6. **The Jetson console is given as UARTA on the 40-pin header** (11 places:
   `docs/boot-sequence.md:484`, `docs/memory-map.md:107,144`,
   `docs/platform-abstraction.md:59,545,560,588`, `docs/uart-hardware.md:23,142,147,412`; and the
   40-pin UART1 pinout in `docs/lab-operations.md:476-484`). Truth: UARTC `0x0C280000` over the
   TCU; UARTA is blocked by the CBB (`kernel/include/platform.h:93-103`). The CP2102 adapter
   requirement in `docs/lab-operations.md:297-299` is about the TCU path and is *unverified*,
   not stale: batch 5 reads the Jetson serial device from labctl before touching any
   "USB-C debug port" or adapter text.
7. **GPU docs say bare-metal GPU compute is impossible.** `docs/gpu.md:46-49,232-242` and
   `docs/gpu-compute.md:238-246`: compute needs GSP firmware, Linux or TensorRT; Jetson
   inference is CPU-only. Truth: SLM-OS powers GA10B from cold (`kernel/gpu/nvidia/ga10b_cold.c`,
   #1088) and runs the GPU program. gpu.md also gives 68 GB/s for memory bandwidth (`:229`);
   the Super board at EMC 3199 MHz has 102.37 GB/s (ADR 0005).
8. **A deploy doc recommends firmware that breaks the Pi 5 console.**
   `docs/deploy/pi5-sdwire.md:178` says SLM-OS was validated on "March 2025 firmware"; only the
   September 2024 EEPROM works, and any after January 2025 breaks the RP1 UART
   (`docs/pi5-baremetal-status.md:422-426`). The same deploy set never installs the
   `armstub8-2712.bin` that `deploy/pi5/config.txt` requires.
9. **README.md's status and process lines are wrong or incomplete.** "X86_64: Full feature
   parity with ARM64" (`README.md:16`) is false: no SSH (`CMakeLists.txt:2223`), GPU dispatch
   blocked (#185). "GitHub Actions is **not** the CI pipeline" (`README.md:84`) is incomplete:
   `.github/workflows/build-matrix.yml` runs on every PR to main and nightly (`:15-20`), but as a
   report-only build matrix that runs no tests and never fails (`:1-4`); the test CI is the local
   `/ci`. Section 5 has the full README audit.
10. **SSH and telnet defaults are misstated in the security docs.** `docs/security.md:150-152`
    says `NET_SSHD` defaults ON for Pi 5 and Jetson, and `docs/fact-sheets/networking.md:25,120`
    puts sshd on the lab images; `NET_SSHD` is OFF everywhere (`CMakeLists.txt:531`; only
    `NET_SSHD_AUTOSTART` differs, `:549-556`). security.md never mentions that the unauthenticated
    telnet server autostarts on Pi 5 and Jetson (`CMakeLists.txt:472-494`). The SSH host key is
    said to persist; on Jetson it does not (#1400).

Close behind: the Jetson boot-time figures 55.6 to 56.6 s (`docs/deploy/jetson-uefi-direct.md:526,750`,
`docs/jetson-boot.md:216`) predate the 2026-12-01 caches-on stub copy (90bb8063, about 21 s
faster; P6 measured 38.4 s); the Jetson weight pool given as 2048 MB in four docs (1024 MB,
`kernel/include/config.h:140-142`); mmu.md's high-half TTBR1 kernel that was never built
(already #1135); `docs/demo.md:113-134` presenting Hailo inference as working (ADR 0017: frozen,
inference never completes).

## 5. README.md (D2 batch 1)

README.md is the first page an employer or collaborator sees. It is rewritten in D2 batch 1,
together with the headline results page (`docs/results.md`) and the architecture overview,
as soon as D1's numbers exist. Until then no number goes into it.

### 5.1 What README.md says today, checked against main

| # | README.md claim (line) | Verdict | Evidence |
|---|---|---|---|
| R1 | "A bare-metal operating system for running Small Language Model inference on edge hardware. Written in C and Rust, targets ARM64 and x86-64, runs on QEMU, Raspberry Pi 5, NVIDIA Jetson Orin Nano, and bare-metal x86-64." (:3-5) | true, undersold | Four platforms in `CMakeLists.txt:52`; x86-64 boots on the test PC (`docs/deploy/x86-64-ssd.md`). Says nothing about why it is notable. |
| R2 | "CS capstone project, Sonoma State University" (:7) | true, dated | The capstone is complete and its milestone closed (CLAUDE.md "Issue Tracking"). Keep as origin, not as status. |
| R3 | QEMU ARM64 "Primary development target" (:15) | true | `PLATFORM ?= QEMU_VIRT` (`Makefile:16`). |
| R4 | x86-64 "Full feature parity with ARM64" (:16) | **false** | No SSH on x86-64 (`CMakeLists.txt:2223`), GPU dispatch blocked at Booter Load (#185, `docs/fact-sheets/gpu-inference.md`), AI scheduler off by default there (CLAUDE.md build notes). |
| R5 | Pi 5 "Boots to interactive shell over UART" (:17) | true, misleading by omission | Pi 5 also has hardware-timer preemption by default (`Makefile:96-97`), Ethernet (`kernel/drivers/macb.c`), persistent LittleFS on the SD card (`kernel/src/main.c:576-600`). |
| R6 | Jetson "Boots UEFI-direct at NS EL2 + VHE (ADR 0018)" (:18) | true, undersold | Omits GPU inference, the camera, the RJ45 NIC: the platform's main results. |
| R7 | `make kernel`, `make run`, `make test` (:29-31) | true | `Makefile` targets exist (`make test` recipe at `Makefile:1784`). |
| R8 | "All three commands accept `PLATFORM=<target>`" (:34) | unverified | `make test` runs QEMU for X86_64 and ARM64; what it does for RASPI5 and JETSON_ORIN_NANO was not confirmed in D0. D2 must check before restating it. |
| R9 | SSH "built in with `make kernel NET_SSHD=ON` and auto-starts on Pi 5 and Jetson lab images" (:39-41) | **misleading** | `NET_SSHD` is OFF by default (`CMakeLists.txt:531`); autostart defaults ON for those platforms only when it is built (`:549-556`). Default lab images have no sshd and no `adduser` (`.claude/skills/deploy-and-test/SKILL.md:39`). |
| R10 | `adduser root <password>`, `sshd status`, port 2222 (:45-52) | true | `kernel/net/ssh/sshd.h:21` (`SSHD_DEFAULT_PORT 2222`); commands in `kernel/src/net_shell.c:1121-1127`. |
| R11 | "KEX is curve25519-sha256, cipher is AES-256-GCM, host key is Ed25519" (:55-56) | true | `kernel/lib/wolfcrypt/user_settings.h:96-120`. |
| R12 | Host key "persisted under `/mnt/files/etc/ssh/host_ed25519_key`" (:56) | **false on Jetson** | RAM-backed LittleFS on Jetson; the key regenerates every boot (#1400). |
| R13 | "### SSH into your bare-metal OS", "from your workstation" (:37, :49) | style | Second person (CLAUDE.md "Avoid Second Person"). |
| R14 | Repository layout (:66-76) | **incomplete** | Omits `bench/`, `deploy/`, `models/`, `user/` (EL0 programs), `tools/` (TF-A patches), `.github/`; "scripts/ Demo scripts (Lua) and lab helpers" omits the CUDA kernels (`scripts/cuda/`) and the host checks (`scripts/check-*.py`). |
| R15 | "GitHub Actions is **not** the CI pipeline for this project" (:84) | **incomplete** | `.github/workflows/build-matrix.yml:15-20` runs on pull requests to main, nightly, and by hand (#1251), as a report-only build matrix: it builds, runs no tests and never fails (`:1-4`). The test CI is the local `/ci`. README should say both. |
| R16 | `/ci` runs `.claude/commands/ci.md` with the listed steps (:91-93) | true | `.claude/commands/ci.md:1`. |
| R17 | `/slmos-review`, defined in `.claude/skills/slmos-review/SKILL.md` (:102-110) | true | File exists. |
| R18 | "docs/eviction.md — page eviction (CACHEUS ensemble)" (:131) | misleading | CACHEUS is one of eight registered policies (lru, lfu, arc, slm, xgboost, mlp, cacheus, cacheus_all5; `runtime/src/mm/eviction/registry.rs:120-127`); the default is `lru` (`Makefile:138`). |
| R19 | "Delivery narrative: docs/archive/plans/capstone-feature-status.md" (:149) | stale by design | Points the status reader at an archived document. |
| R20 | "License: See repository root." (:156) | incomplete | `LICENSE` is MIT, but a `NET_SSHD=ON` build links GPL-licensed wolfSSH and wolfCrypt (#1258); `LICENSES.md` does not list them yet. A reader deciding whether to reuse the code needs both facts. |
| R21 | (absent) results, comparison with Linux, learned kernel policies, verification story | **missing** | The facts exist (ADR 0001/0005/0018, P6, eviction and scheduler docs) but README links none of them. |

### 5.2 Proposed structure

Written for a technical reader who decides in two minutes whether this is serious work. Every
sentence is measured or cited; nothing planned is stated as done; planned work sits under a
labelled roadmap.

1. **Title and one-paragraph summary.** What SLM-OS is and why it is notable, in four claims,
   each with its number and a link:
   - a bare-metal operating system written from scratch for small language models on edge
     hardware (C, Rust and assembly; authored lines vs vendored lines, D1 item X2);
   - GPU inference on Jetson that beats Linux on the same board: Qwen2.5-1.5B decode against
     llama.cpp CUDA and Ollama under JetPack, same GGUF, same prompts, temperature 0, matched
     clocks (D1 items Q1, L1, L3). The README says "beats" only for the metrics where D1 shows it
     does, and names any metric where it does not (TTFT at long prompts is unmeasured today);
   - learned kernel policies compiled into the kernel (scheduler: `ai_mlp`, `ai_ppo`, `ai_xgb`
     beside the `heuristic` baseline; page eviction: `mlp`, `xgboost` and the CACHEUS ensemble
     beside lru/lfu/arc) with their measured results (D1 items R1 to R6), including where they
     lose to the classical policy. The README must name the build that carries trained models:
     default builds ship synthetic scheduler weights (`AI_WEIGHTS ?= synthetic`, `Makefile:36`)
     and no eviction models (`EVICTION_MODELS ?= OFF`, `Makefile:137`), so "compiled into the
     kernel" is true only of `AI_WEIGHTS=real EVICTION_MODELS=ON` images;
   - four platforms: QEMU ARM64, x86-64 (QEMU and a bare-metal PC), Raspberry Pi 5, Jetson Orin
     Nano.
2. **Headline results** (table, five to seven rows, each with board, build and a link to its
   provenance in `docs/results.md`): Qwen decode and TTFT against llama.cpp and Ollama; output
   agreement; one eviction result; one scheduler result; boot time; Ethernet throughput against
   Linux.
3. **What runs where** (compact matrix, 4 platforms by about 8 capabilities: boot, preemption,
   SMP, networking, persistent storage, CPU inference, GPU inference, camera, learned policies),
   linking to `docs/fact-sheets/README.md` for the full matrix.
4. **Architecture at a glance**: a small diagram (boot and platform layer; C kernel: scheduler,
   memory, IPC, drivers, shell and Lua; Rust runtime: ONNX engine, GGUF/SLM runtime, policies;
   GA10B driver and GPU program) and three sentences, linking to `docs/architecture.md`.
5. **How it is built and verified**: the QEMU test suite (generated test count, D1 item O1) and
   CI (the local `/ci` sweep, which builds and runs the test suites, plus a report-only GitHub
   build matrix that builds every platform on each PR and nightly); the hardware lab (two Jetson Orin Nano
   boards, two Pi 5 boards, an x86-64 PC, driven through labctl, with `boot_test` reliability
   runs); golden parity with llama.cpp (`slm gpu golden`, `slm gpu opcheck`, `slm outcheck`);
   the blind-critic gauntlets (the structural review chain and the kexec sunset parity runs under
   `docs/archive/structural/`).
6. **Quick start**: build and run in QEMU (three commands, as today), then pointers to the
   per-board deploy guides.
7. **Where to go next**: the reader paths from section 6 (new reader, developer, lab operator,
   researcher), one line each.
8. **Roadmap** (labelled as planned): open items with issue numbers only (for example #185
   x86-64 GPU, #29 user/kernel separation, #1258 SSH licence).
9. **Licence**: MIT, with the wolfSSH/wolfCrypt GPL note for `NET_SSHD=ON` builds until #1258
   lands; link to `LICENSES.md`.

Moves out of README: the SSH walkthrough (to docs/ssh.md, which is in the networking
follow-up), the code-review and issue-tracking sections (one line each under "How it is built
and verified").

### 5.3 Numbers README.md needs that no other doc does

| ID | Number | Method |
|---|---|---|
| X1 | One summary line per platform for the "what runs where" matrix (tests passing on that board at the D1 sha) | from O1, filtered per platform |
| X2 | Authored vs vendored source lines by language (C, Rust, assembly, CUDA, Lua) at the D1 sha | `tokei` or `cloc` over the tree, excluding vendored lwIP, wolfSSL/wolfSSH, Lua, LittleFS, nanopb and generated weights, with the exclusion list stated |
| X3 | Count of learned policies with trained models in an `AI_WEIGHTS=real EVICTION_MODELS=ON` Jetson and Pi 5 kernel, and the bytes their models add to the image (default builds carry synthetic weights and eviction stubs: X3 states which build it describes) | `nm --size-sort` on the built ELF, or the build's weight-blob sizes, per policy |

Everything else README.md states comes from the measurement list in section 7.

## 6. Target structure for docs/

### 6.1 Principles

- One page per question. Results in one place (`docs/results.md` headline, `docs/benchmarks.md`
  methods and full tables); every number carries board, build or image sha, clocks, date and
  method, or links to an evidence file that does.
- Reader paths over folders. The flat layout stays: about 70 distinct `docs/*.md` paths are
  cited from code comments, so moving files breaks those citations (11 already dangle, #1404).
  New files are added where needed; a renamed or archived doc that is cited from code keeps a
  three-line stub at its old path ("moved to ...") until #1404 repoints the comments.
- Current text describes the system as it is; history moves to `docs/archive/` with a pointer.
  An investigation that ended in a working driver becomes a reference doc plus an archived log.
- Status matrices (fact sheets) say only what the code and the last measurement show, with the
  date.

### 6.2 New files

| File | Purpose | Built from |
|---|---|---|
| `docs/results.md` | **Headline results page**, linked from the top of README.md: performance against Linux (Qwen on Jetson GPU vs llama.cpp CUDA and Ollama; Ethernet; boot time; MNIST vs ONNX Runtime), what runs where (one table), and the key research results (learned eviction and scheduling, with the honest weaknesses: OOD behaviour, noise floor). Each row: value, comparison, board, build, clocks, date, method, evidence link. | D1 output; ADR 0001/0005; `docs/design/slm-gpu-program.md`; benchmarks.md; eviction.md |
| `docs/README.md` | Docs index by reader (6.3) | new |
| `docs/jetson-camera.md` | Single camera driver reference | rewrite of jetson-camera-imx219-driver-notes.md plus the RCE/IVC facts of the RTCPU notes, the VI TL;DR and the GPIO notes |
| `docs/jetson-bringup.md` | Jetson UEFI-direct bring-up reference (stub relocation, cold bring-ups, EMC, C8, XUSB) | split out of `docs/deploy/jetson-uefi-direct.md`, which stays as the operator guide (cited 14 times from code) |
| `docs/jetson-pcie-c8.md` (or keep the name) | C8 / RJ45 bring-up reference | lines 1-276 of jetson-pcie-investigation.md |

### 6.3 Reader paths

**New reader (what is this, does it work, how good is it); 15 minutes:**
README.md → `docs/results.md` → `docs/architecture.md` → `docs/fact-sheets/README.md` (what
runs where) → `docs/adr/README.md` (the decisions) → one research page of interest
(`docs/design/slm-gpu-program.md`, `docs/eviction.md`, `docs/scheduler.md`).

**Developer (build, run, change, test):**
`docs/setup.md` → `docs/building.md` (single build and option reference) →
`docs/getting-started.md` (run and debug in QEMU) → `docs/testing.md` →
`docs/code-review-standards.md` → subsystem references: `docs/boot-sequence.md`,
`docs/platform-abstraction.md` (the platform matrix), `docs/memory-map.md`, `docs/mmu.md`,
`docs/scheduler.md`, `docs/smp.md`, `docs/ipc.md`, `docs/filesystem.md`, `docs/shell.md`,
`docs/lua.md`, `docs/ffi.md`, `docs/api/*` → tutorials (`docs/tutorials/component.md`,
`slm-component.md`, `models.md`, `slm-models.md`, `slm-prompt.md`) → design docs and ADRs.

**Lab operator (boards, deploy, recover):**
`docs/lab-operations.md` (MCP-first: tools per task, claims, serialization, power-state
etiquette, the Jetson 45-second power rule) → `docs/deploy/README.md` →
`docs/deploy/jetson-uefi-direct.md` / `docs/deploy/pi5-sdcard.md` / `docs/deploy/x86-64-ssd.md`
→ `docs/jetson-boot.md` (troubleshooting) → `docs/troubleshooting.md` → `docs/demo.md`.

**Researcher (claims and evidence):**
`docs/results.md` → `docs/benchmarks.md` (methods, full tables, Linux comparison method) →
`docs/eviction.md`, `docs/scheduler.md`, `docs/fact-sheets/ai-*.md` →
`docs/design/slm-gpu-program.md`, `docs/design/gpu-policy-models.md` → `docs/evidence/`.

### 6.4 Consolidations

- performance.md and cross-platform-inference-bench.md merge into benchmarks.md (two pages
  titled "SLM-OS Performance Benchmarks" disagree on Pi 5 figures today).
- gpu-compute.md merges into gpu.md; components.md and component-development.md into
  tutorials/component.md; vfs.md into filesystem.md; eviction-extended-features.md into
  eviction.md; api/inference.md and api/model-loader.md into one ONNX engine reference;
  hailo-protocol-architecture.md into hailo-inference-wedge.md; hailo-re-corpus-format.md and
  hailo-re-replay-step.md into `host-tools/hailo-re-driver/README.md` (a non-docs file: that
  batch needs the owner's agreement); reference/README.md into getting-started.md.
- The per-platform tables in boot-sequence.md, memory-map.md and uart-hardware.md converge on
  one platform matrix in platform-abstraction.md.
- design/slm-integration.md splits into a current "SLM on SLM-OS" reference and an archived
  original-design appendix (paths A/B/C, tier budgets, the 8-12 tok/s CPU estimate).



## 7. D1 measurement list

Every number the target docs (section 6) will state. "Existing" means a figure with valid
provenance (board, build or image sha, clocks, date, method) measured on the current boot path;
"re-measure" means a figure exists but its provenance is partial, it predates a change that
invalidates it (kexec boot, pre-#1167 kernels, pre-#777 Pi 5 build), or the bench behind it is
wrong (#1394); "needed" means no figure exists.

### 7.1 Common conditions

- **Jetson, SLM-OS:** jetson-nano-2 (Super), UEFI-direct, production image built at the D1 sha
  with CUDA 12.0 shaders (the pinned toolkit, ADR 0005). Record `cpu` (NDIV per CPU; expect 135
  = 1728 MHz), `clocks` (EMC 3199 MHz, 0 `emc hold` drops) and `slm gpu` (GPC 1020 MHz) before
  and after every block, as P6 cell (g) did, plus `thermal` (BPMP temperatures, fan PWM) so a
  throttled run can be recognised.
- **Jetson, Linux:** the same board's SD Linux (JetPack 6 / L4T R36, Linux 5.15.148-tegra),
  `nvpmodel` MAXN_SUPER + `jetson_clocks` (GPU 1020 MHz, EMC 3199 MHz, CPU 1728 MHz: the row
  ADR 0001 matches to SLM-OS's clocks). Record `nvpmodel -q`, `jetson_clocks --show`, GPU
  `cur_freq` per run, `tegrastats` for the run (`bench/475/run-llama.sh` already does this).
  `tegrastats` temperatures and fan state recorded. Same calendar window as the SLM-OS runs.
- **Model identity:** `qwen2.5-1.5b-instruct-q4_k_m.gguf`, full sha256 recorded (prefix
  `6a1a2eb6...e9407e` in `bench/475/README.md`; pinning in `scripts/fetch-slm.sh` is #1398).
- **Prompts:** `bench/475/prompts/p1-p3` (pre-rendered ChatML, exactly 64 tokens) plus new
  512- and 2048-token prompts rendered the same way, stored beside them. Temperature 0 (greedy),
  256 generated tokens, fixed seed, `--ignore-eos`-equivalent "fixed" runs for speed and
  "natural" runs for text, three runs per prompt (the ADR 0001 shape).
- **Pi 5:** pi-5-2 (its card holds SLM-OS on p1 and Pi OS on p2/p3), EEPROM 2024-09-23, the D1
  sha, `arm_freq` recorded. Pi OS's network did not come up on 2026-11-30
  (`docs/evidence/nic-25/PROGRESS.md:98`): repairing that is a D1 prerequisite for any Pi 5 Linux
  row. pi-5-1 has no Ethernet carrier under SLM-OS (#1393).
- **Learned-policy builds:** every R row states its build flags. Default images carry
  synthetic scheduler weights (`AI_WEIGHTS ?= synthetic`, `Makefile:36`) and no eviction models
  (`EVICTION_MODELS ?= OFF`, `Makefile:137`); research rows use `AI_WEIGHTS=real
  EVICTION_MODELS=ON` unless they say otherwise.
- **Prerequisite code fixes:** the `bench context/irq/ipc/shared` verbs measure the wrong thing
  (#1394). Rows that use them (K1-K4) wait for that fix or use a new harness; D1 does not
  re-state their old figures.

### 7.2 Qwen2.5-1.5B on the Jetson GPU (SLM-OS)

| ID | Number | Method | Compared against | Status |
|---|---|---|---|---|
| Q1 | Decode tok/s, p1-p3, 64-token prompt, 256 tokens | `slm reset 0`; `slm prompt 0 --raw --max 256`; `slm gpu profile 0` | L1, L3 | **Existing:** 53.559-53.785 tok/s, mean 53.726 (P6 cell (c) I arm, `docs/archive/structural/sunset-3/P6/tables.md:109-116`, jetson-nano-2, image I-jetson-prod cae637f7, tree 6ccbc328, NDIV 135, EMC 3199, GPC 1020, 2026-12-04; the B arm spans 53.394-53.811). Re-measure in the D1 set so all Linux comparisons share one window. |
| Q2 | TTFT and 64-row prefill ms, 64-token prompt | same run, `[slm] ttft=` line and `slm gpu profile` | L1 prefill 74 ms / 135 ms (ADR 0001) | **Existing (TTFT):** 71 / 70 / 70 ms for p1 / p2 / p3 on the I arm (six runs in `~/slmos-ref/derivatives/sunset-3/P6/c/integ-01.txt` and `integ-02.txt`, image I-jetson-prod cae637f7, clocks as Q1); the B-arm files (`bench-01.txt`, `bench-02.txt`, B-jetson-prod) show the same values. D1 should copy them into `docs/evidence/`. **Re-measure (prefill ms):** 67.8 ms (`docs/design/slm-gpu-program.md:73-75`) has no sha or date. |
| Q3 | TTFT and prefill ms at 512 and 2048-token prompts | as Q2, new prompts, `--ctx 4096` | L2, L3 | **Needed.** Nothing measures TTFT beyond 64 tokens. |
| Q4 | Decode tok/s at context position 512 and 2048 (decode after a long prompt; and a 1900-token generation at `--ctx 2048`) | as Q1 with long prompts and `--max` | L2 | **Re-measure:** 51.8 vs 37.8 tok/s at `--ctx 2048` (`slm-gpu-program.md:75-77`) is pre-current and partial. |
| Q5 | Decode DRAM bandwidth, % of 102.37 GB/s | `slm stats --gpu` after Q1 | llama.cpp's fraction for the same bytes (ADR 0005 method) | **Re-measure:** 47.8-48.1 % (ADR 0005) is pre-#1167. |
| Q6 | Output agreement: (a) `slm outcheck` GPU program vs SLM-OS CPU path, 16 greedy tokens; (b) first divergence from llama.cpp and Ollama text on p1-p3 and the long prompts; (c) `slm gpu opcheck 0` max error; (d) `slm gpu golden` on the tiny model | shell verbs; text diff on the natural runs | L4 | **Re-measure:** outcheck PASS on a 12-token prompt over 16 greedy steps, "first difference at step -1" (P6 cell (c) raw capture); divergence points (`slm-gpu-program.md:134-139`) are from 78105b51, before #1167 changed p2. |
| Q7 | Decode and TTFT on the SLM-OS CPU path (`--gpu cpu`), 64-token prompt, 256 tokens (the doc's shape) | `slm launch` with the CPU backend | Q1 (GPU speedup), L6 | **Re-measure:** 0.400 tok/s, TTFT 155.8 s (`docs/deploy/jetson-uefi-direct.md`) has no board, sha or NDIV. |
| Q8 | Model delivery and load: ESP read (NVMe), `slm load /boot/models/...` ms | boot log + `slm load` output | — | **Re-measure:** NVMe 780 ms / SD 68 s (CLAUDE.md) and 346 ms (ADR 0002) lack sha and EMC state. |
| Q9 | Peak memory per session at `--ctx 512` and `--ctx 4096` (weights, KV, GPU arena) | `slm stats` | L1 RSS | **Needed.** |
| Q10 | Board power during decode | external meter on the barrel input, or INA3221 if reachable from SLM-OS | L5 (17.4 W for llama.cpp, ADR 0001) | **Needed.** Optional: drop if no method exists on SLM-OS. |

### 7.3 Linux on the same board (llama.cpp CUDA and Ollama)

| ID | Number | Method | Status |
|---|---|---|---|
| L1 | llama.cpp CUDA decode tok/s, prefill ms, TTFT, p1-p3 | `bench/475/run-llama.sh` (`-ngl 99 -t 4 -c 4096 -b 64 --temp 0 --seed 1`), warm kernel cache, at ca89968a (the ADR 0001 bar) and at one current release, both recorded | **Re-measure (64-token, ca89968a):** decode 43.0 tok/s, prefill 74 ms at MAXN_SUPER + jetson_clocks; 39.1 / 135 ms at 25W (ADR 0001; `bench/475/llama-results-ca89968a.tgz`). The figures are complete except for the date, which is not recorded, so under this section's definition they are not "existing"; re-run in the D1 window. |
| L2 | llama.cpp at 512 and 2048-token prompts: TTFT, prefill, decode at those positions | same runner, new prompts | **Needed.** |
| L3 | Ollama decode tok/s, prompt-eval ms, TTFT, at 64/512/2048 tokens | Ollama's JetPack build; model created from the same GGUF (`FROM ./qwen2.5-1.5b-instruct-q4_k_m.gguf`), `raw: true` so the pre-rendered prompt is used unchanged, `temperature 0`, `seed 1`, `num_ctx 4096`, `num_predict 256`, all layers on the GPU (check `ollama ps`); read `eval_count`/`eval_duration`, `prompt_eval_duration` and wall-clock TTFT from the streaming API; Ollama version and its bundled llama.cpp commit recorded | **Needed.** Never measured. |
| L4 | Greedy text from L1 and L3 for each prompt (input to Q6b) | natural runs saved | **Re-measure** for llama.cpp (p1-p3 text exists in the ca89968a tarball); **needed** for Ollama. |
| L5 | Board power during L1 and L3 decode | `tegrastats` VDD_IN | **Re-measure** for llama.cpp (17.4 W at MAXN, ADR 0001, undated); **needed** for Ollama. |
| L6 | llama.cpp CPU-only on the Jetson, p1-p3: `-ngl 0 -t 1` (the counterpart of Q7, whose CPU path is single-threaded, `docs/deploy/jetson-uefi-direct.md:348`) and `-ngl 0 -t 6` | same runner | **Needed.** |
| L7 | llama.cpp and Ollama peak RSS and GPU memory (counterpart of Q9) | `/usr/bin/time -v`, `tegrastats` RAM | **Needed.** |
| L8 | llama.cpp decode DRAM bandwidth fraction (counterpart of Q5) | ADR 0005 method: bytes per token from the GGUF tensor sizes x tok/s, against 102.37 GB/s | **Re-measure** (derived from L1, which is undated and is re-run). |

Headline rule for README.md and `docs/results.md`: a comparison is stated per metric (decode,
TTFT at each prompt length) with both values and the ratio; "beats Linux" is used only for the
metrics where it holds.

### 7.4 Other models

| ID | Number | Status |
|---|---|---|
| M1 | SmolLM2-135M-Instruct Q4_K_M (sha256 prefix `8030f04528538d47`, already staged on jetson-nano-1's ESP for P6 cell (d)): decode and TTFT on SLM-OS (GPU program and CPU path) and on llama.cpp/Ollama, p1-p3 re-tokenized | **Needed.** First confirm the GPU program builds for it (head dim 64 takes the `slm_gqa_w8` path, `slm-gpu-program.md:39-40`). |
| M2 | Llama-3.2-1B-Instruct Q4_K_M (registered in `scripts/fetch-slm.sh`, named in `docs/tutorials/slm-models.md`) | **Needed, or drop it from the docs.** Never shown running. |
| M3 | MNIST: CPU latency per platform (`model bench mnist 200`), Jetson GPU fastpath latency, `bench infer-stress` throughput, against ONNX Runtime (single- and multi-thread) on Linux | **Existing:** Jetson CPU 2.058 ms (P6 cell (g), complete). **Re-measure:** Pi 5 0.483 ms (no sha); ONNX Runtime 0.117 ms (no clocks or thread count). **Needed:** GPU fastpath, x86-64, ORT single-thread. |

### 7.5 Pi 5 CPU inference

| ID | Number | Status |
|---|---|---|
| P1 | Whether Qwen2.5-1.5B (and M1) loads and runs on Pi 5; if so decode tok/s and TTFT on p1-p3 | **Needed.** The fact sheets mark SLM on Pi 5 ✅ with no evidence; Pi 5 has no UEFI model delivery, so the path (SD FAT, `slm xload`) must be established first. If it does not run, the docs say so. |
| P2 | llama.cpp CPU (`-t 4`) on Pi OS, same GGUF and prompts (and Ollama CPU if installed) | **Needed;** blocked on the Pi OS network repair on pi-5-2 (or an offline copy onto p3). |
| P3 | MNIST on Pi 5 vs ONNX Runtime on Pi OS | see M3. |

### 7.6 Boot time

| ID | Number | Status |
|---|---|---|
| B1 | Jetson power-on → `slmos>`, median and spread of ≥10 `boot_test` runs, per board, with and without models on the ESP | **Existing (nano-2):** median 38.4 s, 20/20 (P6 cell (b), image I-jetson-prod cae637f7, 2026-12-04; `tables.md:79-86`). **Needed:** jetson-nano-1; with/without models; banner → `slmos>` split (P6 cell (g) row g10: not available without per-line timestamps). |
| B2 | JetPack Linux power-on → login prompt on the same board, same capture method | **Re-measure:** 20.8 s (7.3 s kernel + 13.5 s userspace, `docs/benchmarks.md:956`) has no method or provenance and excludes firmware. |
| B3 | Pi 5 power-on → `slmos>`, ≥10 runs | **Re-measure:** 8.5 s, ~5 s, ~15 s and 15.2 s (P6) disagree across docs; record EEPROM and card. Pi OS boot on the same board: **needed**. |
| B4 | x86-64 test PC power-on → `slmos>` | **Re-measure** ("about 15 s", no provenance) or drop. |

### 7.7 Network throughput

| ID | Number | Status |
|---|---|---|
| N1 | Jetson eth0 (RTL8168H on PCIe C8) iperf3 TCP rx/tx, median Mbit/s | **Existing:** 941.3 / 940.5 (P6 cell (c), NET_SSHD image, nano-2, 2026-12-04). Linux reference 941.4 / 931.5 (`docs/evidence/nic-25/`) is **partial** (no clocks): **re-measure** Linux in the D1 window. CLAUDE.md attributes 941.5/940.6 ambiguously (audit F). |
| N2 | eth0 UDP and 1 GiB `bulk` transfer, SLM-OS vs Linux | **Re-measure** (nic-25 evidence, partial). |
| N3 | Jetson usb0 iperf3 rx/tx | **Existing:** 311.7 / 326.5 (P6 cell (c) I arm, `tables.md:127`; B arm 312.9 / 326.4). Linux comparison: **needed** or dropped. |
| N4 | Linux whole-system CPU % during N1 | **Needed** (promised in `docs/networking.md`). |
| N5 | Pi 5 MACB iperf3 | **Needed;** blocked on #1393 (pi-5-1) or done on pi-5-2. |
| N6 | Ping RTT eth0 / usb0 on UEFI-direct | **Needed** (only kexec-era figures). |

### 7.8 Kernel benches and Linux comparison (after #1394)

| ID | Number | Status |
|---|---|---|
| K1 | Context switch between two equal-priority tasks, `switch_to` count verified; Jetson and Pi 5 | **Needed.** Every existing figure (77 ns, 1,600 ns, 1,858 ns, the ledger) is a non-switching `schedule()` call (#1394). |
| K2 | Timer-tick delivery latency (programmed deadline → handler entry) | **Needed** (#1394). |
| K3 | Two-task IPC round trip, same CPU and cross-CPU; msg_router publish → receive | **Needed** (#1394). |
| K4 | Linux equivalents on the same board: lmbench-style `lat_ctx`, pipe and Unix-socket round trips, with a script stored in the repo | **Re-measure:** the existing 13.6 µs / 23.7 µs have no script, clock or nvpmodel record. |
| K5 | Cross-CPU wake latency (task queued to an idle CPU → first instruction) | **Needed** (#1396). |
| K6 | Kernel image size per platform at the D1 sha, against the JetPack and Pi OS kernel `Image` sizes | **Re-measure** (trivial: build output); Linux sizes **needed**. |
| K7 | `bench shared` throughput after the #1394 byte-count fix | **Needed.** |
| K8 | Compute benches cited in benchmarks.md: `bench matmul`, quantised matmul, `bench conv` (#1354 unit), `bench gpu` | **Re-measure** with sha and clocks, or drop the rows from the docs. |

### 7.9 Learned-policy results cited by the research claims

| ID | Number | Status |
|---|---|---|
| R1 | Eviction `select_victim` latency per policy (lru, lfu, arc, slm, mlp, xgboost 16-tree, cacheus) with `EVICTION_MODELS=ON`, Pi 5 and Jetson, Release build | **Re-measure:** the tables in `docs/eviction.md:348-378` measured the old 200-tree model on the kexec boot; the 16-tree figure (about 270-300 ns) is only in commit messages (77ae4a68, 2b0b5124). |
| R2 | Eviction quality: end-to-end fault-rate matrix per policy and workload | **Re-measure** with a sha (ML rows are in prose only). |
| R3 | GPU eviction per-decision dispatch latency and GPU-served ratio on the cold channel | **Needed:** only the kexec 0.25 ms exists (#1358). |
| R4 | Scheduler per-decision latency: heuristic, `ai_mlp` CPU, `ai_mlp` GPU, `ai_ppo`, `ai_xgb` (`AI_SCHED=ON AI_WEIGHTS=real`) | **Existing (synthetic weights only):** `ai_mlp` on GA10B 0.154 ms avg over 77 passes (2026-12-04, nano-2, cae637f7, the default `AI_WEIGHTS=synthetic` image, clocks recorded; `docs/fact-sheets/gpu-inference.md`). Latency is weight-independent for a fixed architecture, but the row is re-run on the `AI_WEIGHTS=real` image to be sure. **Re-measure:** CPU 41.9 µs / ~2 µs (no provenance). |
| R5 | Scheduling quality: DL-miss % per policy, `bench sched-policy --workload` | **Re-measure:** the Jetson UEFI-direct matrix (`docs/benchmarks.md:402-409`) used synthetic weights (`:409`), so it says nothing about the trained policies; re-measure with `AI_WEIGHTS=real`, enough runs to clear the noise floor, on Jetson and Pi 5. |
| R6 | XGBoost bit-equality: `bench xgb-equiv` (scheduler) and `bench xgb-equiv-evict` | **Re-measure:** the recorded 23/1000 predates the #920 fix (443f6129: 1000/1000 in the commit only). |
| R7 | Work-stealing speedup (burst and `--sustain`), Jetson and Pi 5, `WORK_STEALING=ON` | **Re-measure** (kexec / pre-#777 figures; #1358). |
| R8 | Noise floor: run-to-run spread (min, median, max, n) for every R row, so `docs/results.md` can say which differences are real | **Needed** (the sched-quality noise floor is known to dominate on Pi 5, not quantified in a doc). |
| R9 | Out-of-distribution behaviour: each learned policy on a workload outside its training set (for example eviction `mlp`/`xgboost` on a scan or loop trace, scheduler `ai_mlp` on `cpu-bound`) against the classical policy, with each model's training distribution (trace set or workload mix) stated beside the row | **Needed.** `docs/results.md` promises the weaknesses; only prose exists. |

### 7.10 Verification and other

| ID | Number | Status |
|---|---|---|
| O1 | Test count and pass/fail per platform (QEMU ARM64, QEMU x86-64, Pi 5, Jetson) at the D1 sha, with `make test` wall time | **Needed:** the docs say 393, 434, "600+" and 620+; the tree has about 3,170 `RUN_TEST` sites. |
| O2 | `boot_test` reliability on the D1 image, ≥10 boots, Jetson and Pi 5 | **Existing** for the P6 images (nano-2 20/20, Pi 5 10/10); re-run on the D1 image. |
| O3 | Camera: open, capture, preprocess, inference ms; achieved frame rate | **Re-measure** with date and clocks (sha and board exist); frame rate per #1402. |
| O4 | PMU probe on UEFI-direct Jetson | **Re-measure** (kexec-era). |
| O5 | x86-64 test PC: boot to shell, test suite pass count, NIC throughput if any | **Re-measure** (only undated notes); otherwise the docs say "boots; not benchmarked". |

Out of scope but affected: `docs/perf/context-switch.md` was excluded from D0, yet every row of
its ledger comes from the non-switching `bench context` (#1394). D1 does not extend the
ledger until #1394 lands; the fix for #1394 should relabel or restart it.

## 8. D2 batch plan

Each batch is one docs-only PR that can be written and reviewed on its own. Ordered by reader
value; sizes are editing time (S under 1 h, M 1-3 h, L over 3 h), summed from the per-doc
estimates in Appendix A. Batches that need D1 numbers say so; the others can start now.

| Batch | Docs | Needs D1? | Size |
|---|---|---|---|
| **0. Hygiene (urgent, tiny)** | First, rotate the lab credentials that were published (owner action: the repo is public, and editing HEAD does not remove them from git history); then remove them from lab-operations.md, pi5-dual-boot-setup.md, deploy/slm-modelctl.md; fix the EEPROM firmware line in deploy/pi5-sdwire.md and add the armstub step to deploy/pi5-sdcard.md; correct the three wrong status rows in fact-sheets/README.md (Pi 5 preemption, x86-64 SSH, Jetson "partial GPU") and the "partial" rows of fact-sheets/gpu-inference.md and fact-sheets/slm-integration.md, without adding numbers; the README lines that need no number (R4 x86-64 parity, R9 SSH default, R12 Jetson key persistence, R15 CI, R19 archive pointer, R20 licence). | no | M (about 3 h) |
| **1. Front door** | README.md (section 5), new `docs/results.md`, new `docs/README.md` (reader index), architecture.md (results paragraph, what runs where, RJ45 status; its lock sections wait for #1365), fact-sheets/README.md (full pass) | **yes**: written as soon as D1's numbers exist | L (about 8 h) |
| **2. Results and GPU inference** | benchmarks.md (absorbing performance.md and cross-platform-inference-bench.md; new Linux comparison method; "Why SLM-OS is faster" replaced), tutorials/performance.md, fact-sheets/boot.md, fact-sheets/gpu-inference.md, fact-sheets/slm-integration.md, design/slm-gpu-program.md (current table, pre-#1167 table labelled), design/slm-integration.md (split), gpu.md (absorbing gpu-compute.md), design/README.md; archive design/gpu-per-op-dispatch.md | **yes** | L (about 14 h; can split 2a benchmarks / 2b GPU design) |
| **3. Model and SLM user path** | tutorials/slm-models.md (ADR 0002 delivery first), tutorials/slm-prompt.md, tutorials/slm-component.md, deploy/slm-modelctl.md, deploy/slm-put.md, onnx-support.md (absorbing tutorials/models.md tables), tutorials/models.md, one ONNX engine reference from api/inference.md + api/model-loader.md, model-memory.md, contracts/runtime-blob-formats.md | partly (Q8, Q9) | L (about 10 h) |
| **4. Developer onboarding** | Precondition for the building.md Jetson adapter line: the same labctl serial-device check as batch 5. setup.md, building.md (single build and option reference), getting-started.md (absorbing reference/README.md), troubleshooting.md, code-review-standards.md, tutorials/component.md (absorbing components.md and component-development.md), future-work.md (open items with issue numbers only), adr/README.md, contracts/README.md, fact-sheets/components.md | no | L (about 10 h) |
| **5. Lab operator** | Precondition: read the Jetson serial device from labctl (adapter type, where it is wired) before editing any adapter or "USB-C debug port" text. lab-operations.md (MCP-first, serialization, claims, the Jetson 45 s power rule, card inventory), deploy/README.md, deploy/jetson-uefi-direct.md (operator guide) + new jetson-bringup.md, jetson-boot.md, deploy/pi5-sdcard.md, deploy/pi5-sdwire.md, deploy/x86-64-ssd.md, pi5-dual-boot-setup.md, demo.md, demo-admin.md | partly (B1, B3) | L (about 12 h) |
| **6. Learned policies (research)** | eviction.md (absorbing eviction-extended-features.md; kexec GPU history archived), eviction-online-retraining.md, eviction-xgboost-graduation.md, fact-sheets/ai-eviction.md, fact-sheets/ai-scheduler.md, work-stealing-bench.md, design/gpu-policy-models.md, sched-trace-format.md | **yes** (R1-R7) | L (about 9 h) |
| **7a. Kernel reference: boot, platform, memory** | boot-sequence.md, platform-abstraction.md (the platform matrix), memory-map.md, mmu.md (#1135), uart-hardware.md, pmu-bringup.md, api/kernel.md, api/syscalls.md, component-isolation.md, fact-sheets/memory.md, fact-sheets/preemption.md | no | L (about 12 h) |
| **7b. Kernel reference: services** | ipc.md, filesystem.md (absorbing vfs.md), shell.md (command list checked against the registry), lua.md, ffi.md, api/runtime.md, contracts/device-file-contract.md, design/admin-telemetry-suite.md, design/gpu-weights-pool.md, security.md (SSH rows after the networking follow-up), fact-sheets/ipc.md, fact-sheets/lua.md, fact-sheets/shell.md, fact-sheets/storage.md | no | L (about 14 h) |
| **8. Jetson hardware references** | new jetson-camera.md (from imx219 driver notes, RTCPU/IVC split, GPIO merge); archive imx219-plan, nvcsi and VI notes; split jetson-tcu.md (HSP/mailbox reference into jetson-boot.md, links at jetson-boot.md:134,272 repointed, log archived); jetson-cbb-report.md; jetson-pcie-investigation.md split; nvidia-gsp.md; x86-64-gpu-inference-status.md | no | L (about 9 h) |
| **9. Pi 5 and Hailo** | pi5-baremetal-status.md (current status page; history archived), pi5-pcie1-registers.md, hailo-inference-wedge.md (absorbing hailo-protocol-architecture.md), hailo-lifecycle.md, hailo-toolchain.md, the two RE specs into `host-tools/hailo-re-driver/README.md` (needs owner agreement: not under docs/); archive pi5-ai-hat-plan.md and hailo-dma-content-diff-plan.md | no | M-L (about 7 h) |
| **10. CLAUDE.md fact fixes** | CLAUDE.md, kernel/CLAUDE.md, runtime/CLAUDE.md: factual lines only (paths, sizes, defaults, the 941.5/940.6 attribution, the Jetson WFE idle note), no rule changes; owner approval required | no | S (about 1 h) |
| Handoff: networking follow-up (no tracking issue; owner assigns) | networking.md, ssh.md, testing.md, docs/testing/*, fact-sheets/networking.md, fact-sheets/testing.md, net-driver-checklist.md, net-dma-coherence.md (archive) | owner | records in Appendix A (area F, C2) |
| Handoff: #1365 lock gauntlet | scheduler.md, smp.md, fact-sheets/smp.md, and the lock sections of architecture.md, api/kernel.md, fact-sheets/ipc/memory/shell.md, tutorials/performance.md | owner | records in Appendix A (area E and others) |

Rules for every D2 PR: docs only; no number without its provenance; a moved or archived doc
cited from code keeps a stub at its old path until #1404 lands; second person removed while
editing; the doc's "last updated" line set; a blind check of a sample of changed claims against
the code before merge.

## 9. Code-side contradictions: issues filed

Each was re-read in the code by the plan author before filing; none is fixed by D0.

| Issue | Finding | Where the doc may be the spec |
|---|---|---|
| #1394 | `bench context` never switches; `bench irq` has no IRQ; `bench ipc` is one task; `bench shared` counts 64x the bytes | performance.md, benchmarks.md, tutorials/performance.md |
| #1395 | ONNX loader copies more than 2 MB of weights into one 2 MB block (memory safety) | api/model-loader.md, model-memory.md |
| #1396 | `smp_notify_cpu` sends only SEV; the default idle loop sleeps in WFI, so wakes wait for a tick | kernel/CLAUDE.md, smp.md, scheduler.md |
| #1397 | msg_router silently truncates topic names to 15 bytes | ipc.md, tutorials/component.md |
| #1398 | `fetch-slm.sh` SHA256 pins never set | tutorials/slm-models.md |
| #1399 | telnetd reads `/etc/telnetd.conf`, which no VFS mount provides | networking.md |
| #1400 | Jetson SSH host key and passwd on RAM-backed LittleFS, regenerated each boot | README.md, ssh.md, fact-sheets/networking.md |
| #1401 | `whoami` prints `ssh` in telnet sessions | ssh.md |
| #1402 | Operator-visible strings: sched GPU cost 0.23 ms (now 0.154), `csidiag` "port A", `nvcsi` "bring up", IMX219 "30 fps" vs 66.65 ms measured | fact sheets, camera notes |
| #1403 | Secondary-CPU stack stride 64 KB vs `STACK_SIZE` 256 KB; `per_cpu.stack_top` is not the SP used | kernel/CLAUDE.md "Task Stack Sizing" |
| #1404 | 11 `docs/` paths cited from code do not exist | (code comments) |
| #1405 | `make x86-hw-validate` drives the labctl CLI | CLAUDE.md lab policy |

Already tracked, not refiled: #29 (a fault in a syscall handler halts the CPU instead of
terminating the task, as api/syscalls.md says; `kernel/arch/arm64/exceptions.c:287`), #1210
(steal deque capacity below `MAX_TASKS`), #1354 (`bench conv` unit), #1135 (high-half kernel in
docs), #1191 (Jetson ramdisk size), #1356 (Makefile comment, kexec-verify count), #1358
(re-measure Jetson work-stealing and eviction-GPU rows), #1372 (backend_stats wording), #172
(`bench smp` per-CPU wait). Existing docs issues that D2 batches close or update: #946
(investigation-doc split: batches 8 and 9), #945 (GPU doc overlap: batch 2), #848 and #943
(exploratory framing and usage guide: batch 1), #1261 (architecture stale text: batch 1), #1025
(hard-coded lab IPs: batch 5), #976 (BL31 flash guide: batch 5).

Credential rotation (critic round 1 asked for an issue) is not filed: an issue on the public
tracker would point at the exposed lines. It is flagged to the owner directly and is the first
step of batch 0.

Candidates examined and not filed: the `NET_SSHD` default for lab boards (a product decision,
not a contradiction: README and security.md are simply wrong, fixed in D2); `bench smp`
reporting the wrong CPU (open #1200 covers the placement).

## 10. Cross-cutting findings

- **Broken doc links inside the scope** (12): `docs/adr/README.md:67` (→ 0006-cross-cpu-coherency;
  the ADR is 0007), `docs/cross-platform-inference-bench.md:199,201`,
  `docs/fact-sheets/gpu-inference.md:35,47` (gpu-qmd-per-dispatch.md),
  `docs/jetson-camera-imx219-plan.md:992`, `docs/pi5-baremetal-status.md:166,228,435`,
  `docs/platform-abstraction.md:462` (platforms/new_platform.md), `docs/scheduler.md:88`. One
  apparent hit in CLAUDE.md:415 is a branch reference, not a broken link.
- **Repeated stale themes** (fix once per batch, grep for the rest): kexec presented as the
  current Jetson path; "cooperative" Pi 5/Jetson; EL1 on Pi 5/Jetson; incoherent caches and the
  NC run queues; UARTA as the Jetson console; `NET_SSHD` default; test counts (393 / 434 /
  600+ / 620+ vs about 3,170 `RUN_TEST` sites); Jetson pool sizes (2048 vs 1024 MB), Rust heap
  (128 MB vs 1024 MB) and stack (64 KB vs 256 KB); "GitHub Actions is not CI".
- **Second person** remains in at least 12 docs (listed per doc in Appendix A).
- **Provenance pattern.** Only the 2026-12-04 Jetson rows (P6 cell (g)) and the GPU-program
  tables carry complete provenance. Every Pi 5, QEMU, x86-64 and Linux figure lacks a sha, and
  most lack clocks. D1 should write one evidence directory per campaign (`docs/evidence/d1/`)
  that every doc links to, instead of restating provenance inline in many places.

## 11. Blind critic

One blind critic (Fable), given this plan and the repository, with no stake in the audit.

**Round 1: ACCEPT WITH FIXES.** It sampled 28 claimed stale statements (10 from section 4, 4 from
section 5.1, records from 11 areas) and checked each against the code with its own file:line
evidence: 24 correct, 3 partly correct, 1 wrong. It confirmed the core of #1394, #1395, #1396
and #1403 in the code, and the verdict counts.

- Wrong: the CP2102 adapter line in `docs/lab-operations.md:297-299` is about the TCU path, not
  UARTA. Withdrawn; now unverified, with a labctl check before batch 5 edits it.
- Partly: the Q1 range mixed the I and B arms of P6 cell (c) (now the I arm, 53.559-53.785),
  and "in no current doc" ignored the undated 53.0 in slm-gpu-program.md; the UARTA claim
  included the line above; "GitHub Actions is not CI" is incomplete rather than false (the
  matrix is report-only).
- Measurement list: N3 used the B arm; L1 had no date yet was labelled existing; R5's
  "existing" matrix used synthetic weights; Q7 had the wrong backend flag and token count; Q2's
  TTFT was already in the P6 raw captures. Added: thermal state, build flags for learned
  policies, OOD and noise-floor rows (R8, R9), llama.cpp counterparts (L6-L8), `bench shared`,
  compute benches, Linux image size, x86-64 (K6-K8, O5).
- Structure: jetson-tcu.md is a split, not an archive (it describes the live console path);
  archive grounds made consistent; 13 handed-off docs stated; no tracking issue for the
  networking follow-up stated; credential rotation added to batch 0; number-free README fixes
  moved into batch 0; unaudited reader-facing files listed; #1395/#1396 marked code-read.

All 14 required fixes were applied.

**Round 2: ACCEPT WITH FIXES.** Eleven of the 14 fixes were correct. It found the same
unverified adapter inference in the building.md record (now unverified, with the labctl check
added to batch 4), a swapped pair of appendix header dates (models.md / api/runtime.md, now
fixed), jetson-tcu.md still "archive" in the D1a table, L1 still labelled existing, Q2 citing
B-arm files as the Q1 image (now the I-arm files `integ-01/02`), L6 lacking the single-thread
counterpart, L8 giving a wrong reason, R4's existing value coming from synthetic weights, and
R9 needing each model's training distribution. Eight new sampled claims were all correct
(36 sampled over both rounds: 32 correct, 3 partly, 1 wrong, all corrected). The eight
round-2 fixes were applied; per the two-round limit there is no round 3.

## 12. Appendix A: per-document records

One record per document, written by the area auditors to the format of section 2 and lightly
cleaned (lab credentials quoted from the docs are redacted). Line numbers refer to `a0f8ef54`.


### Area A: onboarding

Auditor A. Repo HEAD a0f8ef54 (2026-12-06). Read-only audit. Paths relative to the worktree root.
Evidence column format: doc claim @ doc:line, then truth @ code:line / ADR:line / sha.

---

##### README.md (161 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: front door; new-reader, developer.
- Stale or wrong claims:
  1. "QEMU / bare-metal x86-64 | `X86_64` | Full feature parity with ARM64" @ README.md:16. False. SSH is not built for x86-64: `if(ENABLE_NETWORKING AND NET_SSHD AND NOT PLATFORM STREQUAL "X86_64")` @ CMakeLists.txt:2223 (sshd sources inside that block, :2318-2323; comment "x86-64 remains build-clean but is not the SSH demo target" :2220). No EL0: "x86-64 Ring 3: Not yet implemented" @ docs/component-isolation.md:135. GPU dispatch blocked (#185, open) and fact sheet shows x86 GPU 🟡, components 🟡, SLM 🟡 @ docs/fact-sheets/README.md:40,46,50. Severity H.
  2. "Raspberry Pi 5 ... Boots to interactive shell over UART" @ README.md:17. True but undersells: networking, SSH, telnet, hardware preemption (SECONDARY_PREEMPT default ON @ Makefile:96-97) all work. Severity L.
  3. "CS capstone project, Sonoma State University" @ README.md:7 with no status; capstone is complete and the Capstone milestone closed (CLAUDE.md "Issue Tracking": "The `Capstone` milestone is closed"). Severity L.
  4. "GitHub Actions is **not** the CI pipeline for this project" @ README.md:84. Half true: `.github/workflows/build-matrix.yml` runs on every PR to main and nightly (build-matrix.yml:15-20), report-only; docs/architecture.md:497-499 and docs/building.md:252-264 describe it. README should say "report-only build matrix in Actions; full test sweep is `/ci` locally". Severity M.
  5. `/ci` description @ README.md:91-93 omits steps that `.claude/commands/ci.md` runs: AI_SCHED=ON test suite (ci.md:45-47), build-order check (ci.md:98-100), QEMU UEFI test (ci.md:121). `.claude/commands/ci.md` exists (it is a slash command, not a skill), so the path claim is correct. Severity L.
  6. Repository layout @ README.md:66-76 omits existing top-level dirs `bench/`, `user/`, `tools/`, `deploy/`, `models/`, files `rust-toolchain.toml`, `version.txt`, `LICENSES.md` (`ls` of root). "scripts/ Demo scripts (Lua) and lab helpers" @ :70 understates: scripts holds the deploy script (`scripts/jetson-uefi-deploy.sh`), the `make test` host checks (`scripts/check-*.py`), CI cells (`scripts/ci/`). docs/architecture.md:476-485 has the correct list. Severity M.
  7. ".claude/ Claude Code slash commands, subagents, and settings" @ README.md:73. No `.claude/agents/` exists; `.claude/` holds `commands/`, `skills/`, `notes/`, `settings.json` (ls). Severity L.
  8. "### SSH into your bare-metal OS" @ README.md:37 and "from your workstation" @ :49: second person (CLAUDE.md "Avoid Second Person"). Severity L.
  9. "Phase 3 SSH daemon (#199)" @ README.md:39: phase jargon meaningless to a new reader. Severity L.
  10. "License: See repository root." @ README.md:156: `LICENSE` and `LICENSES.md` exist; the vendored GPL wolfSSH/wolfCrypt (ADR 0014; architecture.md:525-527) is a licensing fact a reader needs. Severity L.
  11. "Delivery narrative: docs/archive/plans/capstone-feature-status.md" @ README.md:149 points a new reader at an archived doc that CLAUDE.md tells readers to ignore. Severity L.
- Missing topics (what a first-time reader fails to learn):
  - Headline result: Qwen2.5-1.5B Q4_K_M decodes at about 49.5 tok/s on the Jetson GA10B with a GPU program SLM-OS builds itself, against the llama.cpp CUDA bar of 43.0 tok/s at the same clock (docs/design/slm-gpu-program.md:129-132, :175-176; ADR 0001:11-16; ADR 0005:5). Not stated anywhere in README or architecture.md.
  - The thesis: pluggable/learned scheduling and eviction policies (ai_mlp, ai_ppo, ai_xgb, CACHEUS etc., architecture.md:272-299). README never mentions the scheduler or eviction policies beyond two doc links.
  - What runs where: GPU inference only on Jetson; Hailo on Pi 5 frozen and non-working (ADR 0017); x86 GPU blocked (#185).
  - How SLM-OS compares with Linux: no doc in my area states a single SLM-OS vs Linux number (e.g. RJ45 TCP 941.5 vs Linux, CLAUDE.md Jetson section; context switch; boot time).
  - Boot time: none.
  - Jetson UEFI-direct deploy (scripts/jetson-uefi-deploy.sh) and model delivery (ADR 0002) absent from Quick Start.
- Overlap with: docs/getting-started.md (platform table, quick start, layout), docs/fact-sheets/README.md (status), docs/networking.md/ssh.md (SSH quick start).
- Numbers stated: port 2222 @ :46 (matches kernel/net/ssh/sshd.h:21). No performance numbers.
- Contradictions where the code may be wrong: none.
- Verdict: rewrite (M). Add a results paragraph with provenance, what-runs-where table, policy thesis, correct x86 status, correct CI wording, full layout.

---

##### docs/architecture.md (549 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360))
- Purpose / audience: system overview; developer, new-reader (secondary), researcher.
- Stale or wrong claims:
  1. "An RTL8168 driver for Jetson PCIe (`kernel/drivers/eth_rtl8169.c`) is Stage-1 scaffolding whose init does not set up rings (#25)." @ docs/architecture.md:431-433. Wrong: the driver is complete (init sets up DMA, MSI-X, `rtl_dev_open`, watch task, RX ring NAPI) @ kernel/drivers/eth_rtl8169.c:1-25; CMake comment "JETSON_ORIN_NANO (#25): eth0 is the onboard RTL8168 on PCIe C8" @ CMakeLists.txt:436-439; fact sheet lists Jetson networking "RJ45 RTL8168" @ docs/fact-sheets/README.md:39. Severity H.
  2. NIC list @ architecture.md:428-431 names Jetson only as "USB CDC-ECM over the Tegra xHCI"; omits the RJ45 `eth0` (same evidence). Severity H (same item as 1).
  3. "Today the only EL0 ELF consumer is the `userelf` verb (`kernel/src/shell_sys.c:712`)" @ :519-520. Line drifted: `cmd_userelf` is at kernel/src/shell_sys.c:738 (712 is inside `cmd_usertest`). Severity L.
  4. Header "Overview of the system as it stands on `main` in November 2026 (written against commit `8ec0e330`)... Every source and document path below exists on `main` at `8ec0e330`" @ :3-10. Doc was edited on 2026-12-04 (ADR 0018) so it no longer describes 8ec0e330; the provenance sentence is stale. All cited paths do exist at HEAD (checked every backticked path with a script). Severity L.
  5. "Inference devices ... backends are the CPU ... and the Hailo NPU" @ :353-356: matches `kernel/inference/` (no GPU backend there), fine; but the GA10B GPU path (MNIST engine, `gpu use inference`) is a third inference route not reachable through this registry and the bullet reads as if CPU and Hailo are the only devices. Severity L.
- Missing topics: headline performance (see README); GPU weights pool / per-op path now live on UEFI-direct (ADR 0003 note dated 2026-12-04: `ForwardPath::PerOp` live, docs/adr/0003-slm-gpu-graph.md last paragraph) is not reflected in the Inference section (:346-351 mentions only the program path); telnet autostart default ON on Pi 5 and Jetson (CMakeLists.txt:485-494); RJ45 bring-up in Jetson drivers list; CPU frequency sync is listed (:441-442, good).
- Overlap with: docs/fact-sheets/*, docs/boot-sequence.md, docs/scheduler.md (task lifecycle rules :202-244 duplicate scheduler.md "Task Slot Reclaim" and kernel/CLAUDE.md), docs/building.md (layout).
- Numbers stated: "2,318 ns against 105 ns per context switch on Pi 5" @ :166-167, provenance: cites ADR 0007 (partial here; complete in ADR 0007). 2 MB NC block addresses @ :169-171 (match kernel/CLAUDE.md). QEMU 4 cores @ :55 (Makefile:254,259). Work stealing defaults @ :60-61 (match CMakeLists.txt:2467-2471).
- Contradictions where the code may be wrong: none.
- Lock section (:248-263) and task lifecycle (:202-244) are under the #1365 lock gauntlet: audited, no stale findings; defer edits there to #1365.
- Verdict: keep, with small edits (S): fix RTL8168 lines, userelf line ref, provenance header, add results paragraph. Lock/lifecycle sections deferred (#1365).

---

##### docs/getting-started.md (396 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: first build-and-run walkthrough; new-reader, developer.
- Stale or wrong claims:
  1. "It provides a cooperative scheduler" @ :9. Wrong: preemptive SMP scheduler, hardware timer preemption default on Pi 5/Jetson (Makefile:96-99; architecture.md:17-18, :193-198). Severity H.
  2. Pi 5 SD setup "standard Raspberry Pi firmware files (`start4.elf`, `fixup4.dat`, etc.)" @ :166 and config.txt "kernel=kernel_2712.img / arm_64bit=1" @ :172-176. Incomplete in a way that produces a silent board: `deploy/pi5/config.txt` also sets `armstub=armstub8-2712.bin` (custom TF-A BL31, needed for timer IRQs per kernel/CLAUDE.md "patched BL31"), `os_check=0`, `uart_2ndstage=1`, `pciex4_reset=0`; docs/deploy/pi5-sdcard.md:268 says missing any of the last three "produces total UART silence". start4.elf/fixup4.dat are Pi 4 file names. Severity H.
  3. "USB debug adapter: ... connect it to the 3-pin UART header on the Pi 5 board" @ :184. SLM-OS's Pi 5 console is "UART0 via RP1" `UART_BASE 0x1F00030000` @ kernel/include/platform.h:594 (GPIO 14/15, header pins 8/10), not the 3-pin debug UART. Severity M.
  4. "The shell provides 30+ commands" @ :142. kernel/src/shell.c built-in table alone has 81 entries plus registered commands (lua, net, ssh). Severity L.
  5. "The test suite contains 600+ tests" @ :202. `grep RUN_TEST( kernel/tests` gives 3174 call sites across 135 files. Understated/stale. Severity L.
  6. "SLM-OS has two CMake options that affect the build" @ :344, and `ENABLE_AI_SCHEDULER` default "`OFF`" @ :349. Default is ON for RASPI5 and JETSON_ORIN_NANO (Makefile:22-26); dozens of options exist (building.md:420-462). Severity M.
  7. Size table @ :353-358: "X86_64 | 610 KB | Reduced feature set (no SMP, no component system)". x86-64 has SMP (`kernel/arch/x86_64/ap_trampoline.S`, `x86_smp.h`; fact sheet "✅ 8 cores" @ docs/fact-sheets/README.md:36) and components (fact sheet :46, 🟡 only for EL0). Sizes 973/824/610 KB and ~1.9 MB have no provenance and predate SLM runtime, GA10B firmware embedding, lwIP/wolfSSH; "~3 MB weights each" @ :349 contradicts "~1 MB" @ :360. Severity M.
  8. "Rust toolchain -- with targets added" and `rustup target add` steps @ :31, :40-45. Toolchain and targets are pinned by rust-toolchain.toml (channel 1.94.1, targets listed) and installed automatically; manual steps are unnecessary. Severity L.
  9. Project structure @ :330-338 lists 4 dirs; same omission as README (user/, bench/, host-tools/, tools/, deploy/, models/). Severity L.
  10. Second person: "if you're following inline citations" @ :57, "on your machine" @ :61. Severity L.
  11. Jetson section @ :110-114 shows only `make kernel PLATFORM=JETSON_ORIN_NANO`; no deploy step (`scripts/jetson-uefi-deploy.sh`, docs/deploy/jetson-uefi-direct.md). Severity M.
- Verified OK: make targets check-tools, x86-disk, x86-disk-verify, shell, gdb, rustdoc all exist (Makefile target list); commands mem, tasks, cpu, uptime, vmm, bench context/irq/ipc/stats/all (shell_sys.c:2693), model load/list/infer/bench/gpu/pools, component list/run/swap/status, sched policy/stats, lua, file verbs all exist; `/mnt/files/demo.lua` written at boot (kernel/src/demo_init.c:4-5); `kernel_2712.img` matches deploy/pi5/config.txt.
- Missing topics: SLM quick demo (slm load/launch/prompt), networking/telnet, UEFI-direct Jetson flow, `make test PLATFORM=X86_64` exit-code nuance is covered.
- Overlap with: README (platforms, quick start), setup.md (prereqs), building.md (targets, QEMU, configurations), docs/deploy/pi5-sdcard.md (Pi 5 setup, done correctly there), shell.md (command tables).
- Numbers stated: 15 minutes @ :3 (none); 30+ commands @ :142 (none, stale); 600+ tests @ :202 (none, stale); 3 GB/120 s/200 % @ :221-223 (match CLAUDE.md QEMU_GUARD); binary sizes @ :355-358 (none, stale); ~3 MB / ~1 MB weights @ :349/:360 (none, self-contradictory).
- Contradictions where the code may be wrong: none.
- Verdict: rewrite (M). Replace Pi 5 section with a link to docs/deploy/pi5-sdcard.md, fix scheduler/x86 claims, drop size table or regenerate it with provenance, merge overlapping build-config content into building.md.

---

##### docs/setup.md (393 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: Ubuntu toolchain install; developer.
- Stale or wrong claims:
  1. "SLM-OS uses a stable Rust toolchain" with `--default-toolchain stable` @ :91-95, "Rust ≥ 1.80 recommended" @ :145. Toolchain is pinned to 1.94.1 by rust-toolchain.toml:9-11 ("Pinned rather than floating `stable`" :3). Severity M.
  2. check-tools "A clean pass looks like: All required tools found." @ :133-138. check-tools prints only per-tool `[OK]`/`[MISSING]` lines, no summary line (Makefile:1916-1924). Severity L.
  3. "For Jetson ... `model_mem` pool sizing on Jetson (2 GB weight + 256 MB workspace)" @ :348-350. `MODEL_MEM_WEIGHT_MB 1024u`, `MODEL_MEM_WORKSPACE_MB 256u` for Jetson @ kernel/include/config.h:140-142 (hard ceiling 1024 MB per pool, config.h:121). Severity M.
  4. "The supported SLM-load path is `slm xload`" @ :322. On a UEFI-direct Jetson boot (the only Jetson path, ADR 0018) the primary path is firmware model delivery `slm load /boot/models/<name>.gguf` (ADR 0002; setup.md:291-298 itself says so two paragraphs up). Section heading "Jetson SD-Card Layout" @ :300 describes a RAM-disk LittleFS, not an SD card. Severity M.
  5. "1 GB Rust heap on an 8 GB system" @ :320: matches RUST_HEAP_MB 1024 (config.h:208). OK. "/mnt/files is a 64 MB RAM-disk-backed LittleFS on Jetson" @ :315: RAMDISK_DEFAULT_MB 64 (config.h:252). OK.
  6. `scheduler_mlp.hef` in the Jetson `/mnt/files` layout @ :310 ("AI scheduler weights (Hailo-compiled)"). Hailo is a Pi 5 AI HAT+ part (ADR 0017); a Hailo .hef has no consumer on Jetson. Severity L.
  7. Hailo toolchain section @ :182-287 presents the Hailo flow as live ("Phase 6 / Pi 5 AI HAT+") with no note that the path is deprecated and frozen and inference does not work (ADR 0017 Status line; architecture.md:382-383). The example uses `--arch hailo8` @ :248 although the fitted part is Hailo-8L and compile_hef.sh defaults to `hailo8l` (scripts/hailo/compile_hef.sh:55; architecture.md:376-379). Severity M.
  8. "*Last updated: 27 April 2026*" @ :393 though edited 2026-12-04. Severity L.
- Verified OK: scripts/hailo/*.py, compile_hef.sh, kernel/src/sched_hef_init.c, Makefile HAILO_FW_BLOB/SCHEDULER_HEF_BLOB (Makefile:318-319), scripts/tools/slm-xload.py, scripts/fetch-slm.sh, docs/tutorials/slm-models.md, `slm launch <handle>` / `slm prompt` syntax (slm_shell.c:638-641, :2153).
- Missing topics: `nvcc`/`make oplib-shaders` for new GPU kernels (ADR 0003 Consequences); GA10B firmware fetch (`scripts/tools/fetch-ga10b-firmware.sh`, needed for Jetson GPU, troubleshooting.md:448) is not in setup; mtools/gdisk listed (good).
- Overlap with: getting-started.md Prerequisites, building.md Prerequisites (three copies of the tool list), docs/hailo-toolchain.md (Hailo section), docs/deploy/jetson-uefi-direct.md (models).
- Numbers stated: ~5 GB disk @ :18 (none); Ubuntu 24.04 cmake 3.28 @ :50 (external fact); DFC 3.33.1 @ :190 (version); 64 MB / 1 GB @ :315-320 (match config.h); 2 GB + 256 MB @ :349 (wrong).
- Contradictions where the code may be wrong: none.
- Verdict: rewrite (S-M). Keep sections 1-6; move Hailo section to docs/hailo-toolchain.md with a frozen banner; replace the Jetson layout section with a link to docs/deploy/jetson-uefi-direct.md; fix Rust pin and pool sizes.

---

##### docs/building.md (758 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: build/run/debug reference; developer.
- Stale or wrong claims:
  1. "### Build for Jetson / The same kernel binary works for both QEMU and Jetson: `make kernel`" @ :697-703. Wrong: needs `make kernel PLATFORM=JETSON_ORIN_NANO` (CMakeLists.txt:33 sets cortex-a78ae and Jetson linker script only for that platform; CLAUDE.md "Other platforms"). Severity H.
  2. UNVERIFIED after critic round 2 (was listed as stale): Jetson prerequisites "SD card ... with JetPack flashed; USB-to-UART adapter (3.3V TTL, connected to J14 header)" @ :692-695. The SD/JetPack part is stale (UEFI-direct boots from the NVMe ESP; SD Linux is only the deploy host), but whether an external adapter is wired is evidenced only by other docs. Batch 4 checks the Jetson serial device in labctl before editing this line.
  3. Shell sample "SLM-OS Shell ... slm> help" @ :173-181. Prompt is `"slmos> "` @ kernel/include/shell.h:17. Severity L.
  4. `make info` sample "Build type: Debug ... QEMU memory: 512M" @ :375-385. BUILD_TYPE defaults to Release (Makefile:13) and QEMU_MEMORY is 1G (Makefile:253,258). Severity L.
  5. Build types "make BUILD_TYPE=Debug / make BUILD_TYPE=Release  # Default" @ :405-407 contradicts :290-294 ("Build runtime only (debug) make runtime"; "release ... make BUILD_TYPE=Release runtime") and runtime output table @ :131-132, :317-320 listing debug first. Default is Release (Makefile:13, cargo `--release` when Release, Makefile:1272). Severity L.
  6. Runtime structure @ :324-332 lists only lib.rs and kernel_ffi.rs; runtime/src has component/, inference/, loader/, ml/, mm/, sched/, slm/, msg_router.rs, log.rs (ls). Severity M.
  7. Prerequisites table "make | Included with Cygwin or MinGW" @ :16, "Windows: Download and run win.rustup.rs" @ :25-28, Cygwin PATH @ :35-40, :353-357, "### Windows (Cygwin)" @ :630-638, "The project is on Google Drive (H:\My Drive\...)" @ :640-650. The reference environment is Ubuntu (docs/setup.md:3-6); QEMU guards use systemd-run (Makefile QEMU_GUARD), Linux-only. The Makefile still has a Windows_NT branch (Makefile:225-228), so the Windows text is not strictly false, but it describes an abandoned setup. Severity M.
  8. `rustup target add aarch64-unknown-none` instructions @ :30-33, :59-63, :348-351: targets come from rust-toolchain.toml:11. Severity L.
  9. Networking flags "make kernel ENABLE_NETWORKING=ON" and "make kernel NET_TELNETD_AUTOSTART=ON" @ :440-441. Neither is a Makefile variable (no assignment or forwarding in Makefile; NET_TELNETD_AUTOSTART appears only in a comment at Makefile:747-752), so these commands have no effect; they are CMake options (CMakeLists.txt:443, :485-494) reachable through `EXTRA_KERNEL_CMAKE_ARGS=-D...`. The doc also omits that NET_TELNETD_AUTOSTART is already ON by default on Pi 5 and Jetson (CMakeLists.txt:485-490), an unauthenticated port 2323. Severity M.
  10. Compiler flags "-mcpu=cortex-a78ae # ARM Cortex-A78AE (Jetson Orin Nano)" @ :502 presented as the global flag; QEMU and Pi 5 use cortex-a76 (CMakeLists.txt:37-43); x86 uses no -mcpu (CMakeLists.txt:29-30). Severity L.
  11. Project structure @ :591-624 (root named "CS-496-SLM-Operating-System", runtime with 2 files, docs with ffi.md only). Severity L.
  12. "*Last updated: December 2025*" @ :758 though edited 2026-12-04. Severity L.
  13. Second person: "If you use Codex" @ :67, "Ensure you're in the project root" @ :665. Severity L.
- Verified OK: every make target in the Quick Reference exists; CI matrix section (:252-279) matches build-matrix.yml:12-20; NET_SSHD default OFF and NET_SSHD_AUTOSTART defaults (:445-449) match CMakeLists.txt:531, :549-557; wolfSSH 1.4.18 (kernel/lib/wolfssh/include/wolfssh/version.h:38); C23 (CMakeLists.txt:15); Jetson deploy (`--session`, `\EFI\SLMOS\SLMOS.efi`) matches scripts/jetson-uefi-deploy.sh:14,20; QEMU virt GICv2 (no gic-version flag in Makefile); `build/test-output.log` (Makefile:1521).
- Missing topics: x86-64 build/run/test (only in CLAUDE.md and getting-started); Pi 5 build; option table for AI_WEIGHTS, SETWAY_INVAL, SECONDARY_PREEMPT, JETSON_HW_TICK, WORK_STEALING, SLOT_TRACE, PMM_CHECK, EMBED_DEMO_SCRIPTS (Makefile:20-160); `make oplib-shaders` / nvcc; GA10B firmware dir.
- Overlap with: getting-started.md (targets, configs, QEMU), setup.md (prereqs), troubleshooting.md (build issues, GDB), CLAUDE.md "Build Commands" (the most current copy).
- Numbers stated: "~205K LOC" wolfSSH/wolfCrypt @ :446 (none); "1GB RAM ... 256MB weight pool + 128MB workspace" @ :528-529 (matches config.h:147-148 for QEMU); "1024 CUDA cores" @ :747 (external spec); "zero warnings" @ :506 (none).
- Contradictions where the code may be wrong: none.
- Verdict: rewrite (L). Make it the single build/config reference (merge build-config parts of getting-started into it), drop Windows/Google Drive, fix Jetson section, add a generated option table.

---

##### docs/troubleshooting.md (476 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: symptom index; developer, lab-operator.
- Stale or wrong claims:
  1. "Jetson Orin Nano needs 2048/256 for SLM workloads" @ :271. Jetson is 1024/256 (kernel/include/config.h:140-142) with a 1024 MB per-pool hard ceiling (config.h:121); 2048 would not work. Severity H.
  2. "`RUST_HEAP_MB` ... (Jetson 128 MB / Pi 5 64 MB / QEMU 4 MB)" @ :470. Actual Jetson 1024, Pi 5 256, QEMU 4 (kernel/include/config.h:207-213). Severity H.
  3. "Stack size is configured in `kernel/include/config.h` as `STACK_SIZE` (currently 64KB)" @ :384. `#define STACK_SIZE 0x40000UL` (256 KB) @ kernel/include/config.h:27; raised in PR #643 (kernel/CLAUDE.md "Task Stack Sizing"). Severity M.
  4. "model memory pools (weight pool: 256MB, workspace pool: 128MB)" @ :391 stated without platform; that is QEMU/x86 only (config.h:146-148). Severity L.
  5. "GA10B GSP loader code-path mismatch ... Tracked in #579" @ :450. #579 closed 2026-11-03 (`gh issue view 579`); GA10B cold bring-up works (CLAUDE.md, #1088). Severity M.
  6. Debug helpers `task_dump_all()` @ :346, `sched_dump_queues()` @ :352, `PoolStats stats = weight_pool_stats()` @ :358: none exist (grep over kernel/ and runtime/src finds no task_dump_all/sched_dump_queues; the FFI is `RustPoolStats rust_weight_pool_stats()` in kernel/include/slm_ffi.h, used at kernel/tests/test_eviction.c:649). Severity M.
  7. IPC fixes "Use `TIMEOUT_INFINITE`" @ :312, "Call `shm_map()`" @ :327, "`SHM_PROT_*` flags" @ :328: none are declared in kernel/include/ipc.h (only `msg_queue_create` :168, `msg_recv(..., int timeout_ms)` :221, `struct shm_mapping` :282). Severity M.
  8. Windows-only remedies: `tasklist.exe`/`taskkill.exe` @ :24-29, `make BUILD_DIR=/c/temp/slmos-build` @ :33, `"C:/cygwin64/bin/make.exe"` @ :51-57, Google Drive sync @ :19. Reference environment is Ubuntu (setup.md). Severity M.
  9. "Increase timeout: make TEST_TIMEOUT=120 test" @ :117-119. 120 s is already the default (CLAUDE.md QEMU safeguards; getting-started.md:222), so this does not increase anything. Severity L.
  10. "Check `FUTURE.md` for known limitations" @ :370. Archived at docs/archive/FUTURE.md; known limitations live in GitHub issues. Severity L.
  11. "Leave space for firmware/GPU carve-outs (typically first ~128MB reserved)" @ :211 and DTB check "On running Linux Jetson: cat /proc/device-tree/memory@80000000/reg" @ :203-207. Jetson memory comes from the UEFI memory map/DTB with the OP-TEE carveout at 0xBE-0xC2 skipped (CLAUDE.md "CBB Firewall": ~6.7 GB usable across 3 regions); "first ~128MB" has no source. Severity L.
  12. "## Phase 5: Model Loading and Inference Issues" @ :374 phase jargon; "*Last updated: April 2026*" @ :476. Severity L.
  13. Telnet workaround "nc <ip> 2323" @ :458: port matches CMakeLists.txt:478-482. OK; but large GGUFs now arrive by UEFI model delivery on Jetson (ADR 0002), which the section does not mention. Severity L.
- Verified OK: `b _start` (kernel/arch/arm64/boot.S:41), `TASK_CONTEXT_OFFSET` (context.S:45), `CPU_AFFINITY_ANY` (sched.h:247), `pi_mutex_t` (pi_mutex.h:38), `MAX_PLAUSIBLE_GGUF_BYTES` 2 GiB (runtime/src/slm/registry.rs:53) and `PMM_MAX_ORDER 19` (pmm.h:55), sampler names (slm_shell.c:695-709), `NAME_LEN=40` (onnx_parser.rs:93), `GA10B_FIRMWARE_DIR` and fetch script (CMakeLists.txt:2574; fetch-ga10b-firmware.sh:15-18), Jetson boot section (:131-171) consistent with ADR 0018.
- Missing topics: Jetson "Unhandled Exception in EL3" (unpowered block MMIO, C8 guard), RAS errors, silent board = CPU 0 deadlock (#1093), recovery_mode binding left asserted, labctl live-state checks (CLAUDE.md "Hardware Debugging Methodology" step 0, docs/lab-operations.md); exit code 137 OOM (CLAUDE.md).
- Overlap with: building.md "Debugging Tips"/"Troubleshooting", setup.md Troubleshooting, jetson-boot.md and deploy/jetson-uefi-direct.md Troubleshooting.
- Numbers stated: STACK_SIZE 64KB @ :384 (wrong), pools 256/128 @ :391 (QEMU only), 2048/256 @ :271 (wrong), heap 128/64/4 @ :470 (wrong), KV ≈112 MB at 4K ctx @ :470 (formula given, partial), ~6KB/~4KB structs @ :380 (none).
- Contradictions where the code may be wrong: none.
- Verdict: rewrite (M). Drop Windows and nonexistent-API advice, fix sizes from config.h, add the Jetson EL3/C8/labctl symptoms.

---

##### docs/components.md (377 lines, last touched 2026-05-16, 135ff236 docs: archive 3 more closed docs + refresh component-isolation status (scrub pass 2) (#958))
- Purpose / audience: component system reference; developer.
- Stale or wrong claims:
  1. C priority defines "COMPONENT_PRIORITY_LOW 0 / NORMAL 1 / HIGH 2" @ :235-239. Actual enum IDLE=0, LOW=2, NORMAL=4, HIGH=6, CRITICAL=7 @ kernel/include/component.h:63-69 (the doc's own table at :131-137 is right; the two tables contradict). Severity M.
  2. "Built-in services | counter, echo, listener" @ :33 and "Built-in Components (3 available)" @ :273. Six builtins: counter, echo, listener, sensor_monitor, digit_classifier, slm-runner @ kernel/src/component_runtime.c:472-515. Severity M.
  3. "Hot-swap with state transfer | ... deferred to Phase 5+" @ :67, :79. `component_hot_swap_stateful()` and `component_get_swap_state()` exist @ kernel/include/component.h:245-256. Severity M.
  4. "void component_init(void);" @ :209-210 and "int component_send_echo(const char *message);" @ :203. Header has `int component_system_init(void)` @ component.h:102 and no `component_send_echo` declaration (grep). Direct messaging API (`component_direct_*`, component.h:265-300) and `component_spawn` (:179) undocumented. Severity M.
  5. "## Current Implementation (Phase 4)", "Deferred to Phase 5+" @ :13, :73, :106, :306: phase framing obsolete (component isolation shipped for EL0 tasks; docs/component-isolation.md:5). Severity L.
  6. "Run tests with: make BUILD_DIR=/c/temp/slmos-build test" @ :330. Windows path. Severity L.
  7. "/components/ ... Per-component virtual files ... planned for Phase 5+" @ :335-341: vfs.c:400-401 still creates an empty `/components` ("empty for now, M6 will populate"), so the claim is still true but the plan is unowned. Severity L.
  8. ASCII diagram @ :360-364 has a misaligned right border (CLAUDE.md "ASCII Box Diagrams"). Severity L.
- Missing topics: topic-name limit: router copies at most 15 chars + NUL (`TOPIC_NAME_LEN: usize = 16` @ runtime/src/msg_router.rs:25, `str_copy(... TOPIC_NAME_LEN)` :229; `MSG_ROUTER_TOPIC_LEN 16` @ kernel/include/slm_ffi.h:652); `/alerts/threshold` (17 chars, published at component_runtime.c:366) is silently truncated. slm-runner component; `.model_name` preload and `.run` fields.
- Overlap with: component-development.md, tutorials/component.md (three docs covering builtins, msg router API, shell commands), docs/ipc.md (router), fact-sheets/components.md.
- Numbers stated: 16 components @ :17 (matches component.h:37); name 31 / version 15 chars @ :101-102 (match component.h:22,27); counter 500 ms @ :41 (not checked).
- Contradictions where the code may be wrong: silent 15-char topic truncation is arguably a code bug (publish to a long topic "works" only because both sides truncate identically; two topics sharing a 15-char prefix would collide). Suggest an issue: router should reject over-long topic names.
- Verdict: merge into a single component doc with component-development.md and tutorials/component.md (M). Keep components.md as the reference (API, states, manifest), fold the how-to into it or into the tutorial.

---

##### docs/component-development.md (258 lines, last touched 2026-11-07, c69438a2 Qwen2.5-1.5B end to end on Jetson after a UEFI-direct boot (#475))
- Purpose / audience: how to write a builtin component; developer.
- Stale or wrong claims:
  1. "**Status:** Phase 5 M5" @ :5. Severity L.
  2. `struct builtin_component` listing @ :21-30 omits `model_name` and `run` fields @ kernel/src/component_runtime.c:273-285 (`.run` is mentioned in prose at :59). Severity L.
  3. Demo "SLM-OS> lua scripts/demo.lua" @ :226. Prompt is `slmos>` (shell.h:17) and the embedded script is at `/mnt/files/demo.lua` (kernel/src/demo_init.c:4-5; getting-started.md:248). Severity M (command as written fails).
  4. "SLM-OS>" prompt throughout @ :232-239. Severity L.
- Verified OK: pin to CPU 0 (component_runtime.c:681), `pit_ticks` (timer.h:20), msg_router_* signatures (runtime/src/msg_router.rs:676, :1101, :1282), `rust_infer_classify`/`rust_model_find`/`rust_infer` (slm_ffi.h:713, :844-846), sensor_monitor/digit_classifier topics (component_runtime.c:322, :366, :410, :438), mnist.onnx path (component_runtime.c:402).
- Missing topics: topic-length limit (see components.md); `msg_router_publish_nowait/_reliable/_from` (covered only in tutorial :173).
- Overlap with: tutorials/component.md (Steps 1-6 duplicate this doc nearly section for section), components.md.
- Numbers stated: 30 s timeout / 3000 ticks at 100 Hz @ :112 (100 Hz tick consistent with fact sheets).
- Contradictions where the code may be wrong: none.
- Verdict: merge into tutorials/component.md (S); the two are near-duplicates.

---

##### docs/component-isolation.md (156 lines, last touched 2026-11-05, 3f87a2e9 Jetson: don't inherit PAN from Linux across kexec (#1123))
- Purpose / audience: EL0 task/syscall reference; developer, researcher.
- Stale or wrong claims:
  1. Syscall table @ :31-39 lists 0-6 and "The sentinel `SYS_MAX` (7)" @ :41; "inline assembly wrappers for all seven syscalls" @ :107. Actual: also `SYS_TOUCH_BLOCK 7`, `SYS_MMAP 8`, `SYS_MUNMAP 9`, `SYS_MAX 10` @ kernel/include/syscall.h:29-32 (mmaptest is even cited at :13). Severity M.
  2. "Built-in EL0 example: `kernel/src/user_hello.c` linked into the kernel via `kernel/src/user_hello_embed.S`" @ :5. `kernel/src/user_hello.c` does not exist; the program is `user/hello/{start.S,main.c}` linked with `user/user.ld` (kernel/src/user_hello_embed.S:4-7). Severity M.
  3. Title "(Phase 5 M4)" @ :1. Severity L.
  4. Register names `ESR_EL1`, `ELR_EL1`, `SPSR_EL1` @ :51, :58, :94-95 are the VHE-redirected spellings; Pi 5 and Jetson run at EL2 + VHE (ADR 0009). Not wrong code-wise, but worth one sentence. Severity L.
- Verified OK: validate_user_ptr (syscall.c:47), handle_user_fault/el0_serror_handler (exceptions.c:530, :587), trap.h/user_syscall.h/task.h exist, #29 open.
- Missing topics: SYS_MMAP/MUNMAP semantics (syscall.h:34-49, 64 MB cap); ASID/TTBR0 per-task tables are mentioned only in Known Limitations.
- Overlap with: troubleshooting.md:406-412 (same AP=01 text), architecture.md "Planned direction" (user/kernel split), future-work.md §3.
- Numbers stated: ESR values @ :133 (measured on QEMU, method stated; partial: no sha/date).
- Contradictions where the code may be wrong: none.
- Verdict: keep, update (S).

---

##### docs/code-review-standards.md (50 lines, last touched 2026-11-05, a4c06235 check-braces: add a check-only wide configuration per platform (#1133))
- Purpose / audience: how `/slmos-review` fits in; developer.
- Stale or wrong claims: none found. Scope table @ :17-22 matches `.claude/skills/slmos-review/SKILL.md:4` argument-hint and :33-35; severity rules @ :39-41 match SKILL.md:144-159; `.clang-tidy`, `scripts/check-c-braces.py`, `secure_zero` (kernel/include/string.h:56), `docs/net-driver-checklist.md` exist.
- Unverified suspicion: "`make check-braces BRACES_ARGS=--all` ... reports 0" @ :30-31 (would need a run; read-only audit).
- Missing topics: none material.
- Overlap with: README.md:95-110.
- Numbers stated: "reports 0" @ :31 (none).
- Verdict: keep.

---

##### docs/future-work.md (256 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: roadmap; researcher, historical.
- Stale or wrong claims:
  1. "## 1. GPU Compute / **Current state (2026-04-16):** GPU memory integration works ... GPU probe detects NVIDIA hardware..." @ :7-21. Eight months stale: SLM-OS cold-boots GA10B and runs MNIST, policy pipelines, oplib and a whole-forward SLM GPU program (ADR 0003, ADR 0006; CLAUDE.md #1088/#1092). The section describes only the x86 GSP path. Severity H.
  2. "### TensorRT Integration ... Requires working GSP + CUDA runtime" @ :23-28. TensorRT belonged to the superseded December 2025 design (docs/architecture.md:542-545); ADR 0003 rejected CUDA-runtime approaches ("Port ggml-cuda: rejected; it needs the CUDA runtime"). Abandoned plan presented as roadmap. Severity M.
  3. "### FP16/INT8 Quantization (2-3 weeks) ... Half-precision (FP16)" @ :34-38. FP16 activations shipped (ADR 0004); Q4_K/Q5_0/Q6_K/Q8_0 quantized inference ships (fact-sheets/slm-integration.md:14). Severity M.
  4. "☐🎫 Real-workload comparison harness — #882 (PR #928, pending merge)", "SLM-OS-trace capture — #880 (PR #931, pending merge)", "`AI_WEIGHTS=synthetic|real` build flag — #884 (this PR, pending merge)" @ :150-152. PR #928 merged 2026-05-16, PR #931 merged 2026-05-16, #882/#880/#879 closed (`gh`); AI_WEIGHTS exists (Makefile:279-293; architecture.md:285-287). Severity M.
  5. "### XGBoost Inference (2-3 weeks) — Tree traversal for cascaded classification" @ :160-163. Shipped: `ai_xgb` policy `kernel/sched/ai/sched_xgb.c` (architecture.md:281), `runtime/src/ml/` XGBoost evaluator, eviction `xgboost` policy (registry.rs:124). Severity M.
  6. "### Lock-Free Task Stealing (1-2 weeks) — Work-stealing between per-CPU run queues" @ :165-168. Work stealing shipped, default ON on x86/Pi 5/Jetson (CMakeLists.txt:2467-2469). Severity M.
  7. "## 22. Profiler Integration ... No per-operator profiling or system-wide tracing" @ :229-231. Per-operator profiler exists (`model profile`, shell_sys.c:4699; future-work.md:48 itself); tracing exists (SLOT_TRACE, `sched aitrace` from PR #931, docs/sched-trace-format.md); ARM PMU counters exist (`pmu` shell command shell.c table; docs/pmu-bringup.md). "Ring buffer in NC memory for cross-CPU visibility" @ :240 contradicts ADR 0007 (cross-CPU state is cacheable). Section number "22" is out of sequence. Severity M.
  8. "### DVFS Integration" @ :104-108 lists BPMP clock management as future; partial pieces shipped: CPU NDIV sync (kernel/drivers/tegra_cpufreq.c, #1053), EMC floor via BPMP bwmgr (emc_hold.c, #1161), fan control (tegra_fan.c, #1105). Severity L.
  9. Distributed prerequisite "Pi 5 MACB/GEM and the current Jetson USB CDC-ECM path are landed" @ :96-98: omits the Jetson RJ45 (#25). Severity L.
  10. Effort summary @ :185-196 and "Priority Recommendations" @ :200-225 ("next semester", "GPU compute — requires NVIDIA cooperation") are explicitly frozen history (:202-204), but the effort table counts items that have shipped. Severity L.
- Verified OK: #847, #1357, #185 open; Jetson MNIST 2.058 ms item @ :53 has complete provenance.
- Missing topics: the open roadmap actually recorded elsewhere: user/kernel split (#29, ADR 0012), wolfSSH replacement (#1258, ADR 0014), runtime weight loading (#1253, ADR 0016), multi-block model allocator (#550), slm-runner EL0 component (fact-sheets/slm-integration.md "Skipped / Blocked"). architecture.md "Planned direction" (:506-532) is the current roadmap and is better.
- Overlap with: architecture.md "Planned direction", docs/x86-64-gpu-inference-status.md (§1 duplicates it), GitHub Backlog/Icebox.
- Numbers stated: Pi 5 MNIST 3,011 → 483 µs (6.23×) @ :48 (partial: board pi-5-2, cites benchmarks.md; no sha/clock/date here); Jetson MNIST 2.058 ms, 0.746 ms, 487 vs 490 infer/s @ :53 (complete: date, board, boot path, CPU MHz, command; 0.746 ms was a kexec boot, flagged); 41.9 µs AI scheduler inference @ :149 (partial: cites benchmarks.md, no board/date); 865/1024 SEC2 registers @ :19 (partial); 3/3 FWSEC runs @ :17 (date only); effort weeks (none).
- Contradictions where the code may be wrong: none.
- Verdict: rewrite (M): reduce to open items each with an issue number, move shipped items out, archive the effort/priority snapshot (or move it to docs/archive/). Alternatively merge the live part into architecture.md "Planned direction" and archive the rest.

---

##### docs/security.md (312 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: RNG and SSH threat model; developer, researcher. Overlaps in-flight networking work (ssh.md deferred) but this file is in area A.
- Stale or wrong claims:
  1. "CMake gates the entire surface on `NET_SSHD` (default OFF outside lab targets; default ON on Pi 5 + Jetson because the bootstrap gate makes that safe)" @ :150-152. Wrong: `option(NET_SSHD ... OFF)` on every platform @ CMakeLists.txt:531 (building.md:446-447 "default OFF on every platform"; deploy-and-test SKILL.md:39 "the default build has no SSH daemon"). The per-platform ON default is `NET_SSHD_AUTOSTART` (CMakeLists.txt:549-557), which only matters with NET_SSHD=ON. Severity H (security posture misstated).
  2. "(Pi 5's `bootcode.bin` populates `/chosen`" @ :90. Pi 5 has no bootcode.bin; its firmware is EEPROM-resident and loads start/config from the boot partition (deploy/pi5/config.txt has no bootcode reference). Severity L.
  3. "ChaCha20-Poly1305 / AES-GCM tag check" @ :201 in the constant-time list, while :176 says ChaCha20-Poly1305 is not in wolfSSH 1.4.18's cipher menu. ChaCha sources are compiled for wolfCrypt (CMakeLists.txt:2225-2227) but not negotiated; the line should say AES-GCM. Severity L.
  4. Interop matrix "OpenSSH (Linux) 9.x | Pending hardware validation" @ :300-306, "see PR #199e thread" @ :308. Unverified suspicion: SSH has been used on lab boards (README.md:44-53 presents it as working; fact sheet ✅ on Pi 5/Jetson @ docs/fact-sheets/README.md:49). No evidence file found in this audit; mark for the networking owner.
  5. "whether the Jetson UEFI firmware offers [EFI_RNG_PROTOCOL] is not yet measured" @ :92-93. Unverified suspicion: Jetson UEFI boots print `efi_rng=` (:79-83) on every boot, so a lab log likely answers this; not checked (no lab access).
  6. "This document is the running record across the Phase 3 SSH work ... Sections are added as the corresponding sub-ticket lands" @ :6-8; "*Last updated: May 2026.*" @ :312 though edited 2026-12-04. Severity L.
  7. "operator records the SLM-OS-side fingerprint" and "the auditor must re-walk" fine; no second person found.
- Verified OK: RNG_TRNG_RETRY_BUDGET 16 (rng.h:150), RNG_JITTER_RESEED_BYTES 4096 (rng.c:60), RNDR probe (kernel/arch/arm64/rng.c:2-6), rng subcommands status/stats/selftest/read (rng_shell.c:155-166), efi_rng.c and boot_entropy.h exist, scrypt N=2^15 (passwd.h:44), WOLF_HEAP 48 MB (wolf_heap.c:56), SSHD_PREAUTH_TIMEOUT_S 60 (sshd.c:75), ECC_TIMING_RESISTANT (user_settings.h:84), whoami reports "ssh" (passwd_shell.c:108), host-key paths (host_key.c:30-41).
- Missing topics: telnetd (port 2323) is unauthenticated and autostarts by default on Pi 5 and Jetson (CMakeLists.txt:476-494); a security doc should state it. Telemetry TCP server port 2325 (CMakeLists.txt:497). No user/kernel separation, PAN off, kernel reads user pointers directly (#29; CLAUDE.md SPAN/PAN section; component-isolation.md:127) belongs in the threat model.
- Overlap with: docs/ssh.md (design + lifecycle), docs/networking.md §SSH, README SSH section.
- Numbers stated: ~100 ms scrypt per attempt on Pi 5 @ :248, :255 (none: no board build/date/method); 32 MB of 48 MB heap @ :258 (matches code); 4 KB reseed, 16 retries (match code).
- Contradictions where the code may be wrong: none.
- Verdict: keep, update (S). Coordinate SSH sections with the networking follow-up (deferred owner for ssh.md/networking.md).

---

##### docs/fact-sheets/README.md (67 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: capability × platform matrix; new-reader, developer.
- Stale or wrong claims:
  1. Pi 5 preemption "✅ HW (opt-in `SECONDARY_PREEMPT=ON`) / 🟡 cooperative (default)" @ :38. Hardware preemption is the Pi 5 default: `SECONDARY_PREEMPT ?= ON` for RASPI5 @ Makefile:96-97 ("Default ON for Pi 5 (#742/#777)" :89); architecture.md:56; future-work.md:143. Severity H.
  2. SSH row "x86-64 | ✅ (autostart ON)" @ :49. SSH is not built for X86_64 (CMakeLists.txt:2223, :2318-2329; test_sshd excluded for X86_64 :1199); autostart defaults OFF outside RASPI5/JETSON (CMakeLists.txt:549-553); fact-sheets/networking.md:120 itself says "QEMU and x86-64 default to OFF". Severity H.
  3. "Generative SLM ... Jetson ✅ CPU + partial GPU" @ :50. Whole forward pass runs as one GPU program on UEFI-direct with `slm launch --gpu auto|on` (ADR 0003 Decision/Consequences; kernel/src/slm_shell.c:641, :734). Severity H.
  4. Networking "Jetson ✅ DHCP + ping (RJ45 RTL8168 + USB CDC-ECM)" @ :39: true but undersells (telnet, SSH, iperf3 at Linux parity per CLAUDE.md #25). Severity L.
  5. "*Last updated: 18 October 2026*" @ :67 though edited 2026-12-04. Severity L.
- Missing topics: camera (IMX219, Jetson, #1235) has no row; GPU program as a row distinct from "GPU / accelerator inference"; CPU frequency/thermal/fan.
- Overlap with: README platform table, getting-started platform table, each drill-down sheet (owned by area auditors for those sheets).
- Numbers stated: core counts @ :36 (QEMU 4 matches Makefile:254,259; x86 8 not checked).
- Contradictions where the code may be wrong: none.
- Verdict: keep, update (S). It is the right index; the three H rows need fixing first.

---

##### docs/adr/README.md (71 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: ADR index and format rules; developer, researcher.
- Stale or wrong claims:
  1. "ADRs 0001 to 0007 were written when the decision was made ... ADRs 0009 to 0017 were backfilled" @ :4-6: omits 0008 (written at the time, #1234, as the README says at :70-71) and 0018 (written at the time, 2026-12-04). Severity L.
  2. Index titles match each ADR's title line and status (checked all 18: e.g. 0010 "Superseded by ADR 0018" at 0010:3; 0017 "deprecated; frozen" at 0017:3). 0007 index says "(implemented in PR #1225)", ADR says "Status: accepted; implementation in PR #1225" (0007:13). OK.
- Missing topics: none.
- Numbers stated: none.
- Verdict: keep (S edit for :4-6).

---

##### docs/design/README.md (32 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: index of design docs; developer, researcher.
- Stale or wrong claims:
  1. Index omits `docs/design/gpu-weights-pool.md`, which exists and is live ("Status (2026-12-04): implemented on the GA10B cold channel", gpu-weights-pool.md:9). Severity M.
  2. "These documents describe what we *intend to build*" @ :7-8, while gpu-policy-models.md (shipped: `gpu use sched|eviction` per architecture.md:301-304), gpu-per-op-dispatch.md and slm-gpu-program.md ("How the whole-forward GPU program (ADR 0003) is built ... with its hardware measurements", :25) describe shipped systems. The forward-looking framing no longer fits most entries. Severity L.
  3. Second person "If a doc you want to add" @ :12. Severity L.
- Missing topics: status column (shipped / proposal / archived).
- Overlap with: fact-sheets/README.md "See also", contracts/README.md.
- Verdict: keep, update (S).

---

##### docs/deploy/README.md (108 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: deploy dispatch table; lab-operator.
- Stale or wrong claims:
  1. "For build instructions, see `docs/getting-started.md`" @ :5: getting-started's Jetson section has no PLATFORM-specific deploy and its Pi 5 section is wrong (see getting-started items 2-3); pointing at building.md would be no better (building.md item 1). Dependent on those rewrites. Severity L.
  2. "**Gap** (#TBD)" @ :53, :55 and "File a tracking issue before attempting to fill one in" @ :58: placeholders without issues. Severity L.
  3. "Include the exact `config.txt` / `extlinux.conf` / `grub.cfg`" @ :103 and "L4T version on Jetson" @ :102: extlinux is no longer a Jetson SLM-OS path (ADR 0018; an extlinux entry halts, building.md:712-714). Severity L.
- Verified OK: Jetson row matches ADR 0018; `kernel stage/activate/promote/rollback` exists (kernel/src/kernel_cmd.c:492); `0:/slmstore` (blob_autoload.c:33, main.c:643); all linked files exist (docs/archive/setup/ holds the kexec guides).
- Missing topics: Jetson BootOrder default on nano-2 (CLAUDE.md "Boot: UEFI-direct only").
- Overlap with: docs/lab-operations.md, CLAUDE.md deploy sections.
- Numbers stated: none.
- Verdict: keep (S).

---

##### docs/contracts/README.md (30 lines, last touched 2026-05-08, 9eaea99b docs: rename specs/ to fact-sheets/, split out design/ and contracts/ (#743))
- Purpose / audience: index of interface contracts; developer.
- Stale or wrong claims: none found; both listed files exist.
- Missing topics: unverified suspicion: other de-facto contracts could be listed (sched trace format `docs/sched-trace-format.md`, Hailo RE corpus format `docs/hailo-re-corpus-format.md`, `.meta` sidecars read by `kernel/src/model_engine.c`, UEFI model path `\slmos\models\*.gguf` ADR 0002). Not stale, a coverage gap.
- Overlap with: design/README.md, fact-sheets/README.md (shared boilerplate).
- Verdict: keep.

---

##### docs/reference/README.md (36 lines, last touched 2026-05-08, ca65de6c hailo: #682 IRQ-cycle experiment + IN ch=2 base-register traces (#688))
- Purpose / audience: tombstone for relocated third-party refs; developer.
- Stale or wrong claims: none in substance. "## For CC agents" @ :34 is tool-internal jargon in a public doc. Severity L.
- Overlap with: getting-started.md:47-71 (same vendor list and text), CLAUDE.md "Reference File Cache" (same).
- Verdict: merge into getting-started.md "Reference Cache" and delete the directory, or keep as-is (S). It is the only file in docs/reference/.

---

##### docs/tutorials/component.md (384 lines, last touched 2026-11-07, c69438a2 (#475))
- Purpose / audience: step-by-step component tutorial; developer.
- Stale or wrong claims:
  1. Complete example topics `/sensors/temperature` (20 chars) and `/alerts/temperature` (19 chars) @ :314-341 exceed the router's 15-char topic limit (`TOPIC_NAME_LEN = 16` incl. NUL, runtime/src/msg_router.rs:25, :229; slm_ffi.h:652). They are silently truncated; the example works only by coincidence and would collide with any other topic sharing the first 15 chars. Severity M.
  2. "SLM-OS>" prompt @ :277-291; actual `slmos>` (shell.h:17). Severity L.
  3. Field reference @ :76-85 omits `model_name` and `run` (component_runtime.c:280-284). Severity L.
- Verified OK: 511-byte message cap and 5 s publish wait @ :173 (msg_router.rs `msg_router_max_payload` :1157, `publish_nowait` :1254, `publish_reliable` :1179, `publish_from` :1132 exist; values not separately re-derived), priority values @ :89-91 match component.h:63-69.
- Overlap with: component-development.md (near-duplicate), components.md.
- Numbers stated: 100 Hz pit_ticks @ :107; 511 bytes, 5 s @ :173 (code-derived, not measurements).
- Contradictions where the code may be wrong: topic truncation (see components.md).
- Verdict: keep as the merged component how-to (absorb component-development.md) (S-M).

---

#### Area summary

**Counts by verdict (19 docs):**
- keep (possibly with S edits): 9 (architecture.md, component-isolation.md, code-review-standards.md, security.md, fact-sheets/README.md, adr/README.md, design/README.md, deploy/README.md, contracts/README.md)
- rewrite: 6 (README.md M, getting-started.md M, setup.md S-M, building.md L, troubleshooting.md M, future-work.md M)
- merge: 3 (components.md + component-development.md into tutorials/component.md / one component reference; reference/README.md into getting-started.md)
- keep as merge target: 1 (tutorials/component.md)
- archive: 0 (future-work.md effort/priority snapshot could move to archive as part of its rewrite)
- deferred: 0 whole docs; architecture.md lock and task-lifecycle sections deferred to #1365; security.md SSH interop matrix to the networking follow-up.

**The 5 most harmful stale claims in area A:**
1. docs/fact-sheets/README.md:38: Pi 5 hardware preemption shown as opt-in with cooperative default; Makefile:96-97 makes SECONDARY_PREEMPT=ON the Pi 5 default. Also :49 claims SSH works on x86-64 with autostart ON, but CMakeLists.txt:2223 does not build SSH for X86_64; and :50 says Jetson SLM is "partial GPU" though the whole forward pass runs as one GPU program (ADR 0003).
2. docs/security.md:150-152: says NET_SSHD defaults ON on Pi 5 and Jetson; it is OFF everywhere (CMakeLists.txt:531). Only NET_SSHD_AUTOSTART differs. The security doc also never mentions that the unauthenticated telnetd on port 2323 autostarts on Pi 5 and Jetson (CMakeLists.txt:485-494).
3. README.md:16: "X86_64: Full feature parity with ARM64". x86-64 has no SSH (CMakeLists.txt:2223), no EL0 (component-isolation.md:135), and GPU dispatch is blocked (#185).
4. docs/architecture.md:431-433: says the RTL8168 RJ45 driver is "Stage-1 scaffolding whose init does not set up rings". It is a working NIC at Linux parity (eth_rtl8169.c:1-25, #25).
5. docs/building.md:697-703: says "The same kernel binary works for both QEMU and Jetson: make kernel". A Jetson build needs PLATFORM=JETSON_ORIN_NANO. Close runners-up:
   - getting-started.md:166-176 (Pi 5 config.txt lacks armstub, os_check, uart_2ndstage and pciex4_reset, so the board stays silent)
   - getting-started.md:9 ("cooperative scheduler")
   - troubleshooting.md:271 and :470 (Jetson pools 2048/256 and Rust heap 128 MB; the real values are 1024/256 and 1024 MB, config.h:140-142 and :207-208)
   - future-work.md:9 (GPU state frozen at 2026-04-16).

**Numbers the target docs should state that no doc in area A gives with complete provenance (gaps for the benchmark campaign):**
- Headline SLM decode tok/s and TTFT/prefill on Jetson UEFI-direct (GPU program and CPU path), against the llama.cpp bar (ADR 0001) and stock JetPack Linux. Numbers exist in docs/design/slm-gpu-program.md:117-176, but README and architecture state none. They need sha, image, GPU/EMC/CPU clocks, power mode, date, prompt set and command in one place.
- SLM CPU decode tok/s on Pi 5 and QEMU/x86 (fact sheets mark them ✅/🟡 with no number).
- Boot time to shell per platform (UEFI-direct Jetson, Pi 5, QEMU): no figure anywhere in area A.
- Context switch, IRQ and IPC latency per platform at HEAD (`bench context/irq/ipc`). The only figure is architecture.md:166-167 (2,318 vs 105 ns, Pi 5, via ADR 0007), and it is a before/after of the NC change, not a current baseline.
- SLM-OS vs Linux on the same board:
  - network throughput (CLAUDE.md quotes TCP 941.5/940.6 Mbit/s but no area A doc does)
  - context switch
  - MNIST latency
- MNIST inference latency on Jetson UEFI-direct vs Pi 5. future-work.md:53 is complete for Jetson (2.058 ms). future-work.md:48 for Pi 5 (483 µs) lacks sha, date and clock.
- AI scheduler inference cost (41.9 µs, future-work.md:149) lacks board, date and sha. There is no figure for the GPU-backed policies.
- Kernel image size per platform and configuration. getting-started.md:355-358 is unsourced and predates the SLM runtime, lwIP, wolfSSH and GA10B firmware.
- Test-suite size and runtime: "600+ tests" (getting-started.md:202) vs about 3174 RUN_TEST sites. Needs a generated count.
- scrypt cost per SSH login attempt (security.md:248 "~100 ms on Pi 5", unsourced) and the Jetson figure.

**Issues suggested (code may be wrong):**
- The message router silently truncates topic names to 15 characters (runtime/src/msg_router.rs:25, :229). Long topics collide on their first 15 chars, and builtin `/alerts/threshold` is already truncated (component_runtime.c:366). The router should reject over-long names, or the limit should be documented and the tutorial topics shortened.

### Area B1: performance

Auditor B1. Tree: worktree at a0f8ef54 (2026-12-06). Read-only; no builds, no lab tools.
Provenance sources checked: `docs/archive/structural/sunset-3/P6/{tables,images}.md`, `docs/archive/structural/parity-2.md`, `docs/perf/context-switch.md` (cited, out of scope), `bench/475/`, `docs/evidence/` (only `nic-25/`, `usb0-1318/`: networking, none of the figures audited here), `~/slmos-ref/derivatives/sunset-3/P6/g/` (exists; `g02-context.txt` … `g21-smp.txt`, `g07-mnist-profile.txt`, `g09-g16-single-session.txt` all present), and git history (`git log -S`).

#### Cross-cutting findings (read these first)

These come from reading the benchmark code. They affect every doc in this area and the Linux comparison.

**X1 (H). `bench context` most likely measures a `yield()` that switches to nothing.**
- `kernel/src/shell_sys.c:935-937` creates the bench task at `TASK_PRIORITY_HIGH` (6) and pins it to CPU 0 (`:943`).
- `bench_ctx_task` (`:905-921`) times from just before `yield()` to just after it returns.
- The serial shell runs at `TASK_PRIORITY_IDLE` (0) on CPU 0 (`kernel/src/shell.c:1221-1229`).
- `schedule()` puts the yielding task back in priority order (`kernel/sched/sched.c:2725-2741`). `add_to_cpu_queue_locked` inserts it before the first task of lower priority (`sched.c:1138-1143`), so it goes back to the head.
- The scheduler then picks the same task, and the `next == current` branch returns without calling `switch_to` (`sched.c:2766-2789`).
- Unless another task of priority ≥ HIGH is ready on CPU 0, every sample is one `schedule()` call that does not switch. That fits the result: 77 ns is about 133 cycles at 1728 MHz, and Pi 5 measured 100.7-108.7 ns in `docs/perf/context-switch.md:12,48`.
- Kernel-to-kernel switches never touch TTBR (`sched.c:2898`), so "switch page tables" (`performance.md:15`) is wrong even when a switch does happen.
- The same harness feeds the `docs/perf/context-switch.md` ledger. Its "one round trip between two tasks" wording (`:4`) is affected too (out of my scope; flag for its owner).
- To confirm: count `switch_to` calls during one bench run. Until then, no doc should call this figure a "context switch".

**X2 (H). `bench irq` does not measure interrupts.**
- `bench_irq_latency` (`shell_sys.c:979-1021`) calls `yield()` 20 times from the shell task and records how long each `yield()` takes.
- `expected_interval_ns` is computed and then discarded (`:983`, `:1020`). No IRQ, GIC or tick is involved.
- An average of 1.3 µs where the tick interval is 10 ms shows the samples are not tick intervals.
- Wrong descriptions:
  - `performance.md:30` ("variation in timer IRQ delivery across 20 consecutive ticks")
  - `benchmarks.md:38` ("full IRQ path: hardware interrupt assertion, GIC acknowledge, exception vector entry…")
  - `tutorials/performance.md:96` ("inter-tick intervals")
- Every "IRQ latency" row is really yield-to-yield time on CPU 0 at IDLE priority.

**X3 (H). `bench ipc` is not a round trip between tasks.**
- `bench_ipc_latency` (`shell_sys.c:1025-1055`) does `msg_send` then `msg_recv` on the same queue, from the same task, with IRQs masked.
- Both calls copy the payload (`ipc_memcpy`, `kernel/ipc/ipc.c:363`). No second task, no wake, no switch.
- "Purpose-built IPC: zero-copy message queues" (`benchmarks.md:973`) is false for the queues this bench uses.

**X4 (H). `bench shared` overstates throughput 64×.**
- `bench_shared_buffer` (`shell_sys.c:1940-1962`) writes or reads one byte per 64-byte line (`j += 64`), but counts all 4096 bytes per pass (`:1962-1963`).
- So the "GB/s" figures are 64-byte-line touches times 64, not bytes moved.
- The unit is also MiB/s (`/(1024*1024)`), and the docs divide by 1000 to get "GB/s".
- 88.6 "GB/s" on an A78AE at 1728 MHz would be 51 B/cycle, above the core's L1 load bandwidth, which shows the figure is not real throughput.
- Affected rows: `benchmarks.md:61,182-183`, the `²` footnote at `:194`, and the kexec 35.1/68.8 GB/s figures.

**X5 (M). Builds behind the numbers.**
- `make kernel` defaults to `BUILD_TYPE ?= Release` (`Makefile:13`), and has since 2026-04-07 (`789b1cb0`).
- The Pi 5 `performance.md` rows (context 1,600 ns, IPC 322 ns) first appeared on 2026-04-06 (`af53cd20`), before that default. They were probably Debug `-O0` builds; build type not recorded.
- Release Rust is `opt-level = "z"`, optimised for size (`runtime/Cargo.toml:38-39`). Every inference figure (MNIST, matmul, conv, per-op profile) comes from a size-optimised Rust runtime. No doc says so.

**X6 (M). Every Pi 5 number is from an old kernel.**
- They date from April to May 2026, which is before:
  - EL2 + VHE (#683, merged 2026-05-07; ADR 0009 `docs/adr/0009-el2-vhe.md:9`)
  - hardware-tick preemption as the default (#777, 2026-05-10)
  - IRQs unmasked at task entry (#1047, 2026-10-31)
  - the coherency rework (#1193)
  - the switch-in rules (#1234)
- None records a sha, image, clocks or a raw file.

---

#### Per-doc records

##### docs/performance.md (141 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- **Purpose / audience:** headline per-platform micro-benchmarks. Audience: new-reader and researcher.
- **Stale or wrong claims:**
  1. "Measures round-trip time for a full task context switch (save registers, switch page tables, restore registers)" @ performance.md:15. Truth: no switch happens (X1), and kernel tasks never swap TTBR (`kernel/sched/sched.c:2898`). **H.**
  2. "Raspberry Pi 5 … **1,600 ns**" @ :21. Contradicted by `benchmarks.md:31` (1.858 µs), by `docs/perf/context-switch.md:12,48` (100.7 → 108.7 ns, same verb, Nov 2026) and by this doc's own :24. 1,600 ns is from `af53cd20` (2026-04-06, before the Release default). **H.**
  3. "Measures the variation in timer IRQ delivery across 20 consecutive ticks at 100 Hz" @ :30. Truth: yield timing (X2, `shell_sys.c:991-998`). **H.**
  4. "Raspberry Pi 5 | 4 | **322 ns** (send+recv)" @ :50. Contradicts `benchmarks.md:53` (132 ns). Both are April 2026 with no provenance. "Both platforms demonstrate sub-microsecond IPC" @ :52: the bench is in-task with no switch (X3). **M.**
  5. Hardware summary "Exception Level … Raspberry Pi 5 … EL1" @ :100. Truth: Pi 5 runs at NS EL2 + VHE (`docs/adr/0009-el2-vhe.md:9,13`; `docs/fact-sheets/boot.md:11`). **M.**
  6. "QEMU virt … ~20,000 ns" @ :22 contradicts `benchmarks.md:32` (~5-15 µs) and `:180` (~807 ns). **L.**
  7. Test counts "All 327+ automated unit tests" @ :133 and "431 tests: 415 pass, 16 ignored" @ :137 contradict `benchmarks.md:939-941` (620+ / 434). The tree has 3,174 `RUN_TEST(` call sites under `kernel/tests`, counted over every platform. P6 reports Pi 5 suite boots as "[FAIL] 3 total failure(s)", not "0 failures" (`docs/archive/structural/sunset-3/P6/tables.md:170`). **M.**
  8. The "Pi 5 free ~3.9 GB" row (@ :61) disagrees with `benchmarks.md:114` (3.6 GB free). **L.**
  9. Section "Jetson Orin Nano (Single-Core, April 2026, kexec boot; history)" @ :109-129 is a whole table from the removed kexec boot. "Model memory … 384 MB (128 weight + 64 workspace blocks)" @ :125 is stale: Jetson pools are 1024 + 256 MB (`kernel/include/config.h:141-142`). **L** (labelled as history).
- **Missing topics:**
  - what each `bench` verb actually measures (X1-X4)
  - same-method Pi 5 figures (`docs/perf/context-switch.md` has them)
  - `bench matmul/conv/quant`, MNIST and Qwen tok/s (P6 c: 53.7 tok/s)
- **Overlap with:** benchmarks.md "Kernel Benchmarks", "Platform Comparison", "Memory Usage"; tutorials/performance.md "System Benchmarks"; docs/perf/context-switch.md.
- **Numbers stated:** see the Provenance inventory (rows P1-P22). Jetson 6-core rows: complete provenance (P6 g02-g05, g18-g21). Pi 5 and QEMU rows: none. 1-core Jetson rows: kexec, partial.
- **Contradictions where the CODE may be the wrong side:**
  - `bench smp` placement: tasks meant for CPU n report running on CPU 1 (:90; P6 tables.md:240, 281). The verb's purpose is "verifies each completes on the correct CPU", so the verb or the dispatch is wrong. Issue candidate.
  - `bench irq`: the doc's described intent (tick jitter) is what the code should measure. `expected_interval_ns` is computed and unused (`shell_sys.c:983,1020`). Issue candidate.
  - `bench context`: if the intent is a real switch, the bench task needs a partner task at equal priority. Issue candidate.
- **Verdict:** **merge into benchmarks.md** (or make benchmarks.md the single results doc and this a one-page summary that links to it). Two docs with conflicting Pi 5 numbers is the main harm. Rewrite size M.

##### docs/benchmarks.md (989 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 … (#1360))
- **Purpose / audience:** full results doc: kernel micro-benchmarks, AI scheduler, MNIST and per-op profile, batching, Linux comparison. Audience: researcher and new-reader.
- **Stale or wrong claims:**
  1. "Date: April 2026" @ :5 and "SLM-OS measured: April 2026 on Raspberry Pi 5" @ :988. The doc now mixes April, May and December 2026 figures. **M.**
  2. Platform table @ :12-19 is broken: the x86-64 row (:19) sits after the "Jetson re-baseline" paragraph (:18), so it renders outside the table. **L.**
  3. Context switch: "Measures round-trip time for two tasks yielding back and forth on the same CPU" @ :27, with "Pi 5 | **1.858 us**" @ :31. Truth: one task, no switch (X1). Same-method Pi 5 is 108.7 ns (`docs/perf/context-switch.md:48`). The 1.858 µs is from `923f4641` (2026-04-11, EL1, cooperative). **H.**
  4. IRQ latency description @ :38, "full IRQ path: hardware interrupt assertion, GIC acknowledge…". Truth: X2 (`shell_sys.c:991-998`). **H.**
  5. Shared buffer "45.8 GB/s / 48.1 GB/s" @ :61, and the Jetson 45.2/88.6 GB/s @ :182-183. These measure 1 byte per 64 B line (X4). **H.**
  6. "Rust heap | 64 MB (Pi 5 …)" @ :117 and :215. Truth: Pi 5 `RUST_HEAP_MB 256u` (`kernel/include/config.h:210`). **M.**
  7. "RAM disk (LittleFS) | 1 MB" @ :118 and :217. Truth: `RAMDISK_DEFAULT_MB` 32 MB on Pi 5 and QEMU, 64 MB on Jetson (`config.h:251-256`). **M.**
  8. "Model weight pool 256 MB (128 x 2 MB blocks) / workspace 128 MB" for Pi 5 @ :115-116, :204-206, :216. Truth: Pi 5 is 512 / 256 MB (`config.h:143-145`); Jetson is 1024 / 256 MB (`config.h:140-142`). **M.**
  9. "Task stacks | 16 KB each (max 32 tasks)" @ :218. Truth: `STACK_SIZE 0x40000UL` = 256 KB (`config.h:27`) and `MAX_TASKS 64` (`config.h:16`). **M.**
  10. Binary size "Pi 5 | 824 KB" @ :164, :186, :957, and "Kernel binary with AI | 1.9 MB (vs 824 KB without)" @ :247. Truth: the Pi 5 production image on 2026-12-04 was 8,029,824 B (`sunset-3/P6/tables.md:194`, `active kernel: kernel_2712.img (8029824 bytes)`), and `AI_SCHED ?= ON` is the Pi 5 default (`Makefile:24`). The QEMU (973 KB) and x86-64 (610 KB) rows are unverified and probably stale the same way. **H** (headline comparison row).
  11. Boot "Pi 5 | 8.5 s" @ :126, "~1.6 s" kernel init @ :155, :956. Contradictions:
      - `fact-sheets/boot.md:22` gives ~1.5 s.
      - P6 cell (e) measured `boot_test` 10/10 at 15.2 s from power-on (`P6/tables.md:187`).
      - The phase breakdown @ :133-144 is "Estimated", describes boot-time validation tests, "write 38 help files", and "Spinlock + SMP validation 16 tests", with no code check.
      **M.**
  12. AI weights: "C-source weights (515 KB)" @ :232-233 vs "~3 MB per model" @ :237 vs "Weight size (MLP) 3.0 MB" @ :244. The C sources are 3.1 MB (`kernel/sched/ai/ai_weights_mlp.c`, 3,109,890 B); 108→256→256→128→42 FP32 is about 525 KB of data. 3 MB is source size, not weight size. **L.**
  13. "Pi 5 result (2026-05-15) … Match rate **23 / 1000** … Investigation tracked in #920" @ :518-534. Truth: #920 was closed by `443f6129` (2026-05-16): the binary-classifier walker bug, after which the verb reports `1000/1000 match PASS` (commit message). The section reads as an open divergence. **H** (wrong result for a shipped policy).
  14. `slm.sched_model_stage("xgboost", …)` and `slm.sched_model_activate` @ :479-481. Truth: the bindings are `sched_model_load` / `sched_model_activate` (`kernel/src/lua_slm.c:2837-2839`; admin table at `:4833`). There is no `sched_model_stage` Lua binding (`sched_model_stage_blob` is C-internal, `kernel/src/runtime_blob_file.c:234`). **M.**
  15. "Pi 5 max-latency outliers … reflect the default cooperative-preempt scheduling (10 ms quantum)" @ :873. Truth: hardware-tick preemption has been the Pi 5 default since #777 (2026-05-10; `Makefile:97`). The Pi 5 infer-stress table's min of 3,009-3,011 µs equals the pre-#56 per-inference cost (3,011 µs @ :697), not the post-#56 483 µs headline (@ :654), so it was captured on a pre-#876 build. **M.**
  16. PMU section "we only have post-#56 PMU data" @ :829-830. But the Pi 5 PMU table's Conv 1,431 µs and total 3,008 µs (@ :762, :769) equal the pre-#876 baseline (1,433 / 3,011 µs @ :690, :697). So the Pi 5 vs Jetson IPC/latency interpretation @ :815-825 compares a pre-micro-kernel Pi 5 with a post-micro-kernel Jetson. **M.**
  17. "The remaining ~4× gap to ONNX Runtime is attributable to multi-threading and BLAS…" @ :965. On the same board (Jetson) the table shows 17.6× (:958). ~4× is Pi 5 (0.483 ms) against Jetson ORT (0.117 ms), across boards. **M.**
  18. "Why SLM-OS is Faster" @ :969-974. Each bullet contradicts code:
      - "No syscall overhead: function calls replace trap-based system calls". SLM-OS has an EL0 SVC syscall ABI (`kernel/include/syscall.h:22-32`, 10 calls, `kernel/src/syscall.c`). EL1 components do call functions directly, but the bench never uses either path. **M.**
      - "No virtual memory TLB faults: identity-mapped 2 MB blocks". EL0 tasks have per-task 4 KB user mappings (`fact-sheets/memory.md:18-20`, #728/#731), and Jetson high RAM uses 1 GB blocks (`memory.md:16`). **L.**
      - "all code runs in kernel mode (EL1)". Pi 5 and Jetson run at EL2 + VHE (ADR 0009 `:13`), and EL0 tasks exist (`usertest`/`mmaptest`/`userelf`, `kernel/src/shell.c:134-145`). **H.**
      - "8-priority cooperative + deadline boost vs CFS". 8 levels is correct (`kernel/include/task.h:20-27`), but Pi 5 and Jetson preempt on a hardware timer by default (`Makefile:83,97`; `JETSON_HW_TICK ?= ON`, `SECONDARY_PREEMPT ?= ON`). **H.**
      - "zero-copy message queues". `msg_send` copies (`kernel/ipc/ipc.c:363`, X3). **M.**
  19. "Test Suite Performance" @ :937-944 (620+, "Pi 5 … 5 failures (secondary CPU preemption limitation)", "x86-64 434/426/8 … GPU commands not implemented"). Not dated. P6 shows Pi 5 failing 3 known tests (#1267, #1268, #1269), not preemption ones (`P6/tables.md:170-171`). **M.**
  20. "Linux Comparison" ratios @ :954-958 inherit X1 (177×) and X3 (263×). See the Linux methodology assessment below. **H.**
  21. Batching section: "Pi 5 max-latency … cooperative" (#15) and "per-inference cost ≈ 3 ms on Pi 5" @ :920, while :654 says 483 µs. Inconsistent within the doc. **L.**
- **Missing topics:**
  - what each verb measures (X1-X4)
  - build type and `opt-level="z"` (X5)
  - Qwen2.5-1.5B GPU-program decode tok/s and TTFT (P6 c: 53.687/53.726 tok/s, `P6/tables.md:109-117`)
  - `slm outcheck` GPU ms/token (17.9 ms, `P6/tables.md:103`)
  - the llama.cpp reference harness (`bench/475/run-llama.sh`, which records nvpmodel, GPU, EMC and CPU clocks)
  - networking throughput (iperf3 941 Mbit/s, `P6/tables.md:126`; owned by networking.md)
  - GPU sched dispatch 154 µs (P6 g16)
  - the Jetson boot time with models on the ESP (55.6 s, ADR 0002 `:61`) vs without (38.4 s)
- **Overlap with:** performance.md (all kernel rows, memory, hardware summary); cross-platform-inference-bench.md (MNIST and matmul tables at :610-643); docs/perf/context-switch.md; docs/scheduler.md (AI policy sections @ :222-606 largely duplicate scheduler and eviction docs); tutorials/performance.md.
- **Numbers stated:** see inventory. Complete: Jetson (2026-12-04) rows. Partial: Pi 5 #56/#871 rows (board, date and command recorded; sha, image and clocks missing). None: Pi 5 kernel rows, QEMU rows, Linux rows, boot breakdown, test counts. Kexec-boot: footnotes ² and ³, the sched-policy history table, the PMU history table, the infer-stress history table, and "~3 s" (⁴).
- **Contradictions where the CODE may be the wrong side:**
  - `bench conv` prints `MFLOPS` for a GPU-scale value (`runtime/src/lib.rs:10411-10413`, avg/peak labelled `MFLOPS`, computed as GFLOPS). Code is wrong. Issue candidate (P6 already noted it outside scope, `P6/tables.md:280`).
  - `bench shared` counts 4096 B per pass while touching 64 B (`shell_sys.c:1944-1963`). Either the verb or its name is wrong. Issue candidate.
  - X1/X2 as above.
- **Verdict:** **rewrite** (L). Split into a results doc with every number carrying provenance and the AI-policy material moved to scheduler.md and eviction.md. Drop or re-measure all Pi 5 rows. Replace the "Why SLM-OS is faster" section and the Linux table.

##### docs/cross-platform-inference-bench.md (202 lines, last touched 2026-12-04, 2e612e48 … (#1360))
- **Purpose / audience:** matmul, conv and quant CPU-kernel throughput per platform. Audience: researcher.
- **Stale or wrong claims:**
  1. "**Last updated:** 2026-04-14" @ :7, but the Jetson rows are 2026-12-04 (:55, :75). **L.**
  2. "x86-64 (QEMU) … ❌ build blocked by #141" @ :56, :73, :102, :158, :180. Truth: #141 closed 2026-04-16 (`gh issue view 141`: CLOSED "x86-64 build broken after G3 inference kernels"). x86-64 builds are in CI (CLAUDE.md build commands). **H** (says a platform cannot be benchmarked when it can).
  3. Pi 5 "⏳ hardware capture pending" @ :54, all TBD (:67-69, :100). Never captured in 8 months. Not wrong, but the doc claims to be "the single source of truth" (:20). **M.**
  4. The Pi 5 capture procedure (@ :115-123) uses `labctl sdwire_update kernel …`, `labctl power_cycle pi5-1` and other CLI forms. Board names are `pi-5-N`, and the project directive is MCP-only, never the labctl CLI (CLAUDE.md "All of it goes through the labctl MCP server; never the labctl CLI"). The Jetson block (@ :137-139) also uses `labctl serial_send` CLI form. **M.**
  5. Related docs: `docs/x86-64-capstone-closure-plan.md` @ :199 does not exist anywhere (not in docs/ or docs/archive). `docs/pi5-preemption-plan.md` @ :201 moved to `docs/archive/plans/pi5-preemption-plan.md`. **M.**
  6. "Purpose … the G-track kernels … capstone" @ :13-22. Capstone framing is retired (memory: milestones are Backlog/Icebox). **L.**
  7. "The Cortex-A78AE should land between Pi 5 and a modern laptop" @ :142. A prediction, and there is no Pi 5 row to compare with. **L.**
- **Missing topics:**
  - Rust `opt-level="z"` (X5)
  - the `bench conv` unit bug as a code issue (the doc notes it at :104 but says "The shell is not changed here")
  - any GPU kernel throughput. Excluded by design (:142-145); fine.
- **Overlap with:** benchmarks.md "Cross-Platform Inference Latency" (:610-643, MNIST across platforms) with a different name and the same aim.
- **Numbers stated:** QEMU rows (:64-66, :99): none (no date, host or sha; probably 2026-04-14). Jetson rows (:70-72, :101): complete (P6 g11, g12).
- **Contradictions where the CODE may be the wrong side:** `bench conv` unit label (`runtime/src/lib.rs:10411-10413`).
- **Verdict:** **merge into benchmarks.md** (MNIST and kernel-throughput section), with x86-64 and Pi 5 rows captured or the platforms dropped. Size S-M.

##### docs/tutorials/performance.md (301 lines, last touched 2026-12-04, 2e612e48 … (#1360))
- **Purpose / audience:** how to measure and tune. Audience: developer.
- **Stale or wrong claims:**
  1. "`#define STACK_SIZE 0x10000UL /* 64 KB per stack */`" @ :117, "With a 64 KB stack …" @ :131, "Task stack | 64 KB per task" @ :238, and "Each kernel task receives a 64 KB stack" @ :253. Truth: `#define STACK_SIZE 0x40000UL` (`kernel/include/config.h:27`), 256 KB since PR #643 (`d498ffa1`, 2026-05-06). **H** (code snippet presented as current).
  2. "### Debug (default) … `make kernel # Same as BUILD_TYPE=Debug`" @ :157-160. Truth: `BUILD_TYPE ?= Release` (`Makefile:13`). **H** (build instruction).
  3. "Rust runtime: Compiled with `--release` (LTO, optimization level 3)" @ :177. Truth: `opt-level = "z"` (`runtime/Cargo.toml:39`). "Link-time optimization (LTO) across Rust/C boundary" @ :144: LTO is Rust-only (`Cargo.toml:38`; no `-flto` or `linker-plugin-lto` in CMakeLists.txt or Makefile). **M.**
  4. "Rust heap | 4 MB QEMU / 64 MB Pi 5 / 128 MB Jetson" @ :239. Truth: 4 / 256 / 1024 MB (`config.h:207-213`). "The Rust runtime receives a 1 MB heap … current inference workloads make minimal use of it" @ :263. Truth: same; the KV cache lives there (`config.h:174-205`). **M.**
  5. "Weight pool | 256 MB (128 x 2 MB blocks)" and "Workspace pool | 128 MB" @ :236-237, :245, :249. True only for QEMU and x86-64. Pi 5 is 512/256 MB and Jetson 1024/256 MB (`config.h:140-148`). **M.**
  6. `bench irq` "comparing consecutive CNTPCT_EL0 readings across 20 timer interrupts" and "Sub-microsecond average latency is expected" @ :96-98. Truth: X2. Jetson measures 1.3 µs anyway (P6 g05). **M.**
  7. `bench context` "creates a temporary task, performs a round-trip switch" @ :84, with Pi 5 "~1,600 ns" @ :91. Truth: X1; Pi 5 same-method 108.7 ns (`docs/perf/context-switch.md:48`). **H.**
  8. `bench smp` "exercises the non-cacheable run queues, WFE/SEV signaling" @ :108. Truth: run queues are cacheable WB (ADR 0007, `kernel/sched/sched.c:100,134` `SPINLOCK_ARRAY`). Secondaries WFI on the hardware tick by default. **M** (lock/coherency text: deferred to #1365 owner for wording).
  9. Prompt shown as `SLM-OS>` @ :28, :44, :75 etc. The prompt is `slmos>` (`fact-sheets/shell.md:11`). **L.**
  10. "Reference: … `docs/performance.md`" @ :284 points at the conflicting doc. **L.**
  11. "*Last updated: April 2026*" @ :301. **L.**
- **Missing topics:**
  - `model profile on|show|reset` (the per-op profiler, `kernel/src/shell_sys.c:4699`)
  - `bench matmul/conv/quant`, `bench shared`, `bench gpu`, `bench sched-policy`, `bench infer-stress`, `infer batch`
  - `cpu` / `clocks` for recording clocks before a run (Jetson NDIV pin #1053, EMC floor #1161)
  - the context-switch ledger rule (`kernel/CLAUDE.md` "Context-switch cost ledger")
- **Overlap with:** performance.md and benchmarks.md (results tables); docs/memory docs (pools).
- **Numbers stated:** Jetson ~77 ns @ :90 (complete via P6 g02). Pi 5 ~1,600 ns and QEMU ~20,000 ns: none. Stack, pool and heap sizes: code-checkable, mostly wrong.
- **Contradictions where the CODE may be the wrong side:** none beyond X1 and X2.
- **Verdict:** **rewrite** (M). Keep the structure; fix sizes and build defaults against `config.h`, `Makefile` and `Cargo.toml`; replace the results table with a link; add a clocks and provenance checklist.

##### docs/fact-sheets/boot.md (66 lines, last touched 2026-12-04, 2e612e48 … (#1360))
- **Purpose / audience:** per-platform boot matrix. Audience: developer and lab-operator.
- **Stale or wrong claims:**
  1. "Boot-time-to-shell | ~200 ms | ~1.5 s (firmware + kernel) | 55.6-56.6 s from power-on | ~18 s" @ :22. Pi 5:
     - P6 measured 15.2 s power-on → `slmos>` with `boot_test` (`P6/tables.md:187`).
     - benchmarks.md:126 says 8.5 s.
     - "~1.5 s (firmware + kernel)" is impossible given firmware alone is about 5-7 s by benchmarks.md:126.
     Jetson: 55.6-56.6 s is the boot with a 1.04 GiB model delivered from the ESP (ADR 0002 `docs/adr/0002-uefi-model-delivery.md:61`; `docs/deploy/jetson-uefi-direct.md:526,750`). The production-image median without that is 38.4 s (`P6/tables.md:86`). The condition is not stated. **H.**
  2. "Jetson OP-TEE carveout (0xBE000000–0xC2000000)" @ :54. Consistent with memory.md; fine.
- **Missing topics:** the `\slmos\models\*.gguf` firmware model delivery at boot (ADR 0002, `kernel/arch/arm64/efi_model.c`, `kernel/src/boot_models.c`) belongs in the Jetson column. So do the EMC floor and cold bring-ups that run on every boot.
- **Overlap with:** docs/boot-sequence.md, docs/jetson-boot.md, docs/deploy/jetson-uefi-direct.md.
- **Numbers stated:** boot times @ :22. QEMU ~200 ms: none. Pi 5 ~1.5 s: none, and contradicted. Jetson 55.6-56.6 s: partial (ADR 0002 has board and count; sha and model condition not in this doc). x86 ~18 s: none.
- **Contradictions where the CODE may be the wrong side:** none found.
- **Verdict:** **keep** (fix the boot-time row with conditions and P6 figures). Size S.

##### docs/fact-sheets/components.md (55 lines, last touched 2026-12-04, 2e612e48 … (#1360))
- **Purpose / audience:** component system matrix. Audience: developer.
- **Stale or wrong claims:**
  1. "EL0 syscalls | `SYS_EXIT`, `SYS_WRITE`, `SYS_MMAP` / `SYS_MUNMAP` (#731), `SYS_LOG`" @ :15. Truth: there is no `SYS_WRITE`. The ABI is EXIT, YIELD, SEND, RECV, INFER, SLEEP, LOG, TOUCH_BLOCK, MMAP, MUNMAP (`kernel/include/syscall.h:22-31`). **M.**
  2. "*Last updated: 8 May 2026*" @ :55, though the file was touched 2026-12-04. **L.**
- **Missing topics:** `SYS_INFER` and `SYS_SEND`/`SYS_RECV`, which bridge EL0 to the inference engine and router (`syscall.h:24-26`).
- **Overlap with:** docs/components.md, docs/component-isolation.md.
- **Numbers stated:** none.
- **Contradictions where the CODE may be the wrong side:** none.
- **Verdict:** **keep** (S fix).

##### docs/fact-sheets/ipc.md (62 lines, last touched 2026-11-07, c69438a2 Qwen2.5-1.5B end to end on Jetson after a UEFI-direct boot (#475))
- **Purpose / audience:** message router and IPC matrix. Audience: developer.
- **Stale or wrong claims:**
  1. "**`lua_msg_subs` spinlock** — the global Lua message-subscribers table is not protected by a spinlock" @ :51. Truth: `static spinlock_t lua_msg_subs_lock` (`kernel/src/lua_slm.c:917`), taken at `:1030-1037`, added in `a391c829` (2026-04-22). **M.** Lock-related: deferred wording to #1365.
  2. "Shared buffer cache maintenance | — | DC CVAC/CIVAC required | Same" @ :25. CPU-to-CPU shared memory needs no maintenance since #1193 (ADR 0007; kernel/CLAUDE.md "Cross-CPU Coherency"). Maintenance is only for device DMA. **M** (deferred #1365 / coherency owner).
- **Missing topics:** none in the IPC code beyond the bench caveat (X3), which belongs in benchmarks.
- **Overlap with:** docs/ipc.md.
- **Numbers stated:** `TOPIC_NAME_LEN = 16`, `MAX_MSG_LEN = 512`, 5 s timeouts. These are sizes, not performance; consistent with `kernel/tests/test_msg_router.c:240` and `kernel/include/admin_telemetry.h:37,208`.
- **Contradictions where the CODE may be the wrong side:** none.
- **Verdict:** **keep**, with the lock and coherency rows marked "deferred (#1365)". Size S.

##### docs/fact-sheets/lua.md (43 lines, last touched 2026-05-08, 9eaea99b docs: rename specs/ to fact-sheets/ … (#743))
- **Purpose / audience:** Lua runtime matrix and binding catalogue. Audience: developer.
- **Stale or wrong claims:**
  1. The safe binding list @ :18 is incomplete. It lacks `sched_aitrace_stats`, `sched_decision_rate`, `latency_histogram`, `gpu_use_get`, `gpu_use_status`, `eviction_decision_rate`, `inference_rate`, `telemetry_publish/subscribe/unsubscribe/stats`, `model_engines`, `model_meta`, `infer_batch_status` (`kernel/src/lua_slm.c:4752-4831`). It also lists `gpu_status`, which is present. **M.**
  2. The admin binding list @ :19 is incomplete. It lacks `model_infer_bytes`, `model_infer_file`, `gpu_run_mnist`, `gpu_set_mnist_input*`, `gpu_use_set`, `model_launch`, `infer_batch_mode/config`, `infer_stress`, `sched_aitrace_*`, `eviction_model_*`, `sched_model_*`, `http_get` (`lua_slm.c:4833+`). **M.**
- **Missing topics:** `slm.model_launch` (the Qwen path), `slm.http_get`.
- **Overlap with:** docs/lua.md.
- **Numbers stated:** "~350 KB" build size @ :10: none (unverified).
- **Contradictions where the CODE may be the wrong side:** none.
- **Verdict:** **keep** (S: regenerate the binding lists from `lua_slm.c`).

##### docs/fact-sheets/memory.md (53 lines, last touched 2026-12-04, 2e612e48 … (#1360))
- **Purpose / audience:** PMM, VMM and pools matrix. Audience: developer.
- **Stale or wrong claims:**
  1. "Rust runtime heap | 128 MB (`RUST_HEAP_MB`, default) | 128 MB | **256 MB** (raised in #634 …) | 128 MB" @ :34. Truth: QEMU 4, Pi 5 256, Jetson 1024, x86-64 4 MB (`kernel/include/config.h:207-213`). **H** (every cell wrong).
  2. "Model_mem workspace pool … Pi 5 128 MB" @ :36. Truth: 256 MB (`config.h:145`). **L.**
  3. "Steal deque lock location | In-struct | External … | In-struct" @ :30. Truth: `static SPINLOCK_ARRAY(steal_deque_lock, MAX_CPUS)` on every platform (`kernel/sched/sched.c:134`). **L.** Deferred (#1365).
  4. Jetson OP-TEE "Writes trigger RAS error and power off the CPU core" @ :40: plausible, not checked.
- **Missing topics:** `RAMDISK_DEFAULT_MB` per platform (`config.h:251-256`).
- **Overlap with:** docs/mmu.md, docs/memory-map.md, kernel/CLAUDE.md "Buddy Allocator".
- **Numbers stated:** sizes only, all checkable in `config.h`. PMM orders 0-19 / 2 GB agree with `kernel/include/pmm.h:55`. (The comment at `config.h:122-123` and kernel/CLAUDE.md say max order 18, 1 GiB; that is a code-comment and kernel/CLAUDE.md inconsistency, outside this doc.)
- **Contradictions where the CODE may be the wrong side:** none.
- **Verdict:** **keep** (S fix; lock row deferred #1365).

##### docs/fact-sheets/shell.md (60 lines, last touched 2026-12-04, 2e612e48 … (#1360))
- **Purpose / audience:** shell capability matrix. Audience: developer and lab-operator.
- **Stale or wrong claims:**
  1. "Command count | ~50" @ :12. Truth: 81 entries in `builtin_commands[]` (`kernel/src/shell.c:85` onward; some behind platform `#if`). **L.**
  2. "Shell from a secondary CPU … Secondary CPUs do not print (the UART lock on Pi 5/Jetson is IRQ-disable-only, deliberately not cross-CPU-safe)" @ :53. Truth: the UART lock is a cacheable `spinlock_t` (`kernel/src/kprintf.c:34`) and is cross-CPU since #1193 (kernel/CLAUDE.md "UART Lock"). **M.** Lock-related: deferred (#1365).
  3. "GPU/hw shell (`gpu`, `nvgpu phase-N`)" @ :31. `nvgpu` help reads `nvgpu <prepare|run|info>` (`kernel/src/shell.c:196`); the cold-path verbs are `nvgpu cold [step]`, `nvgpu cold check`, `nvgpu oplib cold` (CLAUDE.md). **L.**
  4. Benchmarks row @ :16 lists 7 verbs. Missing: `bench shared`, `gpu`, `isolate`, `matmul`, `conv`, `quant`, `sched-policy`, `xgb-equiv`, `xgb-equiv-evict`, `infer-stress` and others (`shell_sys.c` sub-command strings). **L.**
- **Missing topics:** `slm launch/outcheck`, `cpu`/`clocks`/`thermal` (Jetson observability), `model profile`.
- **Overlap with:** docs/shell.md, docs/networking.md (network verbs; in flight).
- **Numbers stated:** "32 × 128 B per session" history @ :34: not checked.
- **Contradictions where the CODE may be the wrong side:** none.
- **Verdict:** **keep** (S; the UART-lock row deferred to #1365; network rows deferred to networking owner).

##### docs/fact-sheets/storage.md (47 lines, last touched 2026-05-16, ed522b54 docs: archive 20 closed/shipped plans … (#954))
- **Purpose / audience:** block devices, VFS, filesystems. Audience: developer.
- **Stale or wrong claims:**
  1. "RAM disk (1 MB)" in every column @ :9. Truth: `RAMDISK_DEFAULT_MB` 32 MB on QEMU, Pi 5 and x86, 64 MB on Jetson (`kernel/include/config.h:251-256`). **M.**
  2. "Max path length | `VFS_PATH_MAX` (256)" @ :20. Truth: `#define VFS_MAX_PATH 128` (`kernel/include/vfs.h:15`). **M.**
  3. "Jetson: eMMC controller (behind CBB — untested)" @ :30. The Jetson storage that SLM-OS reaches is the NVMe ESP, read through UEFI firmware before ExitBootServices (ADR 0002). **M.**
  4. "*Last updated: 28 April 2026*". **L.**
- **Missing topics:**
  - Jetson `/boot/models` (models read by the EFI stub, borrowed pages; `kernel/arch/arm64/efi_model.c`, `kernel/src/boot_models.c`, ADR 0002)
  - GGUF loading (`slm load`), ADR 0015
- **Overlap with:** docs/filesystem.md, docs/vfs.md.
- **Numbers stated:** RAM disk size, path max (both wrong). No performance figures.
- **Contradictions where the CODE may be the wrong side:** none.
- **Verdict:** **keep** (S-M fix; add a Jetson model-delivery row).

---

#### Provenance inventory (every performance figure in the 11 docs)

Legend for the "Kexec?" column: Y = measured on the removed Jetson kexec boot; N = not kexec.

P6(g) means: 2026-12-04, jetson-nano-2, UEFI-direct, image I-jetson-prod cae637f7bfbfeb1b (tree sha 6ccbc328, code head a8ebc124, `make kernel PLATFORM=JETSON_ORIN_NANO`, BUILD_TYPE Release default, `opt-level="z"`), NDIV 135 / 1728 MHz all 6 CPUs, EMC 3199 MHz, gpc0clk 1020 MHz, 0 emc-hold drops. Commands ran over the TCP shell. Raw files are in `~/slmos-ref/derivatives/sunset-3/P6/g/`; tables in `docs/archive/structural/sunset-3/P6/tables.md:207-261`; images in `P6/images.md:74+`. Caveat for every P6(g) row: the commands ran over the TCP shell, whose session task priority and CPU differ from the serial shell, and this can change what X1 and X2 measure.

| # | Doc:line | Figure | Board | Build / sha / image | Clocks | Date | Method | Kexec? | Provenance |
|---|---|---|---|---|---|---|---|---|---|
| P1 | performance.md:19; benchmarks.md:180,194,954; tutorials/performance.md:90 | ctx 77 ns (spread 74-81) | jetson-nano-2 | P6(g) | P6(g) | 2026-12-04 | `bench context` ×6, mean of run means (g02) | N | complete (but see X1) |
| P2 | performance.md:20 | ctx 471 ns, 1 core | Jetson | unknown | unknown | Apr 2026 | `bench context` | Y | partial |
| P3 | performance.md:21; tutorials/performance.md:91 | Pi 5 ctx 1,600 ns | Pi 5 | unknown; added `af53cd20` 2026-04-06 (probably Debug, pre-Release default) | unknown (2.4 GHz assumed) | Apr 2026 | `bench context` | N | none; conflicts with P4 and ledger |
| P4 | benchmarks.md:31,180,954 | Pi 5 ctx 1.858 µs | Pi 5 | unknown; `923f4641` 2026-04-11; EL1, cooperative | unknown | Apr 2026 | `bench context` | N | none; ledger same verb 100.7-108.7 ns (`docs/perf/context-switch.md:12,48`, main dc51107c, 2026-11-14, pi-5-1) |
| P5 | performance.md:22; tutorials:92; benchmarks.md:32,180 | QEMU ctx ~20,000 / ~5-15 µs / ~807 ns | QEMU | unknown | host | Apr 2026 | `bench context` | N | none; three values conflict |
| P6 | benchmarks.md:180 | QEMU x86 ctx ~1,332 ns | QEMU x86 | unknown | host | Apr 2026 | | N | none |
| P7 | performance.md:34,38; benchmarks.md:184,194 | Jetson "IRQ" min 1,024 / avg 1,308 / max 4,672 ns, jitter 3 µs | jetson-nano-2 | P6(g) | P6(g) | 2026-12-04 | `bench irq` ×3 median (g05) | N | complete (but X2: yield timing) |
| P8 | performance.md:35,38 | 1-core 416/595/2,432 ns; "390 ns" | Jetson | unknown | unknown | Apr 2026 | `bench irq` | Y | partial; "390 ns" @ :38 vs 595 ns @ :35 disagree |
| P9 | performance.md:36 | Pi 5 IRQ < 1,000 ns | Pi 5 | unknown | unknown | Apr 2026 | | N | none; conflicts with P10 (1.705 µs) |
| P10 | benchmarks.md:42-43,184 | Pi 5 IRQ 1.445/1.705/2.055 µs; under load 1.482/1.782/3.074 | Pi 5 | unknown | unknown | Apr 2026 | `bench irq` | N | none |
| P11 | benchmarks.md:194 | kexec IRQ 3.7 µs | Jetson | unknown | unknown | ≤ May 2026 | | Y | partial |
| P12 | performance.md:48; benchmarks.md:181,194,955 | Jetson IPC 90 ns (103/90/88) | jetson-nano-2 | P6(g) | P6(g) | 2026-12-04 | `bench ipc` ×3 median (g03) | N | complete (but X3) |
| P13 | performance.md:49 | 1-core IPC 622 ns | Jetson | unknown | unknown | Apr 2026 | | Y | partial |
| P14 | performance.md:50 | Pi 5 IPC 322 ns | Pi 5 | unknown; `af53cd20` 2026-04-06 | unknown | Apr 2026 | | N | none; conflicts with P15 |
| P15 | benchmarks.md:53,72,181,955 | Pi 5 IPC 132 ns (13.248 µs / 100) | Pi 5 | unknown; `923f4641` | unknown | Apr 2026 | `bench ipc` | N | none |
| P16 | benchmarks.md:181 | QEMU IPC ~1,709 / x86 ~761 ns | QEMU | unknown | host | Apr 2026 | | N | none |
| P17 | benchmarks.md:194,961 | kexec IPC 60 ns, ctx 3,601 ns | Jetson | unknown | not recorded (pre-#1053 governor; post-#1053 kexec was NDIV 105 / 1344 MHz per `parity-2.md:651`) | ≤ May 2026 | | Y | partial |
| P18 | benchmarks.md:61,182-183 | Pi 5 shared 45.8 / 48.1 GB/s | Pi 5 | unknown | unknown | Apr 2026 | `bench shared` | N | none; X4 (×64 overstated) |
| P19 | benchmarks.md:182-183,194 | Jetson shared 45.2 / 88.6 GB/s; kexec 35.1 / 68.8 | jetson-nano-2 | P6(g) | P6(g) | 2026-12-04 | `bench shared` ×3 median (g04) | N (kexec pair Y) | complete; X4 |
| P20 | benchmarks.md:182-183 | QEMU 9.7/8.2, x86 21.0/14.1 GB/s | QEMU | unknown | host | Apr 2026 | | N | none |
| P21 | performance.md:60; benchmarks (none) | Jetson free 5,982 MB; kexec 6,874 MB | jetson-nano-2 | P6(g) (g18) | P6(g) | 2026-12-04 | boot line `Free pages: 1531392` | N / Y | complete / partial |
| P22 | performance.md:70-78 | GPU cache sync 64/64/512/480 ns; kexec 1,952/1,184/896/2,272 | jetson-nano-2 | P6(g) (g19) | P6(g) | 2026-12-04 | `bench gpu` ×3 median | N / Y | complete / partial. Note: 32 ns counter step, so 64 ns = 2 ticks; medians of 3 are at resolution |
| P23 | benchmarks.md:65-72,78-83 | component load 3 ms, hot-swap 11 ms, publish 6.39 ms, raw ~0.2 ms (estimate), pipeline 7 ms, ~2-3 ms "without UART" | Pi 5 | unknown | unknown | Apr 2026 | Lua `slm.uptime()` | N | none; "~0.2 ms" and "~2-3 ms" are estimates, not measurements |
| P24 | benchmarks.md:89-91,241,265,441 | schedule() 2 µs, heuristic ~2 µs, MLP 41.9 µs; QEMU MLP ~1,000 µs | Pi 5 / QEMU | unknown | 2.4 GHz assumed | Apr 2026 | 1000 yields; `bench sched-policy` | N | none |
| P25 | benchmarks.md:97-98 | 69,353 and 40,368 switches/s | Pi 5 | unknown | unknown | Apr 2026 | | N | none |
| P26 | benchmarks.md:106 | deadline dispatch ~18 µs | Pi 5 | unknown | unknown | Apr 2026 | | N | none |
| P27 | benchmarks.md:112-118 | Pi 5 memory 4,188,256 KB total, 395,652 KB used, 3,792,604 free | Pi 5 | unknown | n/a | Apr 2026 | `mem` | N | none; pool, heap and ramdisk rows contradict config.h |
| P28 | benchmarks.md:126-155 | Pi 5 boot 8.5 s total, ~1.6 s kernel, phases ~100/50/50/20/600/100/200/50/100/50 ms, ~650 ms savings | Pi 5 | unknown | n/a | Apr 2026 | "Estimated from serial output timing" | N | none; P6 cell (e) has 15.2 s `boot_test` 10/10 (sha 6ccbc328, I-pi5-prod 48083d2f590214ff, pi-5-1, `P6/tables.md:187`), which is not in any target doc |
| P29 | benchmarks.md:956,963; fact-sheets/boot.md:22 | Jetson boot 38.4 s median (20/20); 55.6-56.6 s; kexec ~3 s | jetson-nano-2 | P6 cell (b) I-jetson-prod; 55.6 s from ADR 0002 (with 1.04 GiB model on the ESP) | P6(g) for 38.4 | 2026-12-04 / ADR 0002 date | `boot_test`, power-on → `slmos>` | N / N / Y | 38.4: complete (`P6/tables.md:86`); 55.6-56.6: partial in boot.md (no model condition); ~3 s: partial |
| P30 | boot.md:22 | QEMU ~200 ms; Pi 5 ~1.5 s; x86 ~18 s | various | unknown | n/a | 2026-04-18 (`5bbbd760`) | | N | none; Pi 5 conflicts with P28 and P6 (e) |
| P31 | benchmarks.md:163-168,186,957 | binary QEMU 973 KB, Pi 5 824 KB, Jetson 8,914 KB (9,127,936 B; text 8,962,610 / data 149,504 / bss 43,534,704), x86 610 KB; kexec 8,978 KB and 893 KB | build host | Jetson: sha 6ccbc328 (g01); others unknown | n/a | 2026-12-04 / Apr 2026 | `stat`, `aarch64-none-elf-size` | Jetson kexec-capable build Y | Jetson complete; others none and stale (Pi 5 prod 8,029,824 B, `P6/tables.md:194`) |
| P32 | benchmarks.md:185,192,620,958 | Jetson MNIST 2.058 ms (2,038/2,064/2,071), min 1,934-1,941, max 8,886-8,908 µs | jetson-nano-2 | P6(g) (g06) | P6(g) | 2026-12-04 | `model bench mnist 200` ×3 mean | N | complete; the doc does not mention the 8.9 ms max tail |
| P33 | benchmarks.md:192,620,961 | kexec MNIST 0.746 ms (pre-#56) | Jetson | unknown | not recorded | ≤ Apr 2026 | | Y | partial |
| P34 | benchmarks.md:185,619,654-658,958 | Pi 5 MNIST 0.483 ms, 2,070 inf/s | pi-5-2 | `BUILD_TYPE=Release`, post-#876/#887; sha not recorded | 2.4 GHz assumed | ~2026-05-15 | `model bench mnist 200` | N | partial (no sha, image, clocks or raw file) |
| P35 | benchmarks.md:664-671 | pre-#56 p50-p100 1,092-1,100 µs, 8 µs jitter | Pi 5 | `07c6b243` era | unknown | 2026-04-11 | 1000 iterations | N | partial |
| P36 | benchmarks.md:675-730 | per-op baseline (Conv 1,433 …), 3,011 µs; after PR2 Conv 169, 483 µs; PR3 486 µs; B-prefetch 500 µs | pi-5-2 | Release; PRs #849/#876/#887 | unknown | 2026-05-15 | `model bench mnist 200`, `model profile` | N | partial (no sha per row) |
| P37 | benchmarks.md:758-769 | Pi 5 PMU profile (Conv 1,431, IPC 2.46, total 3,008 µs) | pi-5-2 | AI_SCHED=ON; sha unknown; numbers equal the pre-#876 build | "~2.4 GHz" | 2026-05-15 | `model profile on; model bench mnist 200` | N | partial; labelled post-#56 but is pre-micro-kernel |
| P38 | benchmarks.md:771-784 | Jetson PMU profile (Conv 941/385/1,542, IPC 4.74, total 1,974 µs, 506/s) | jetson-nano-2 | P6(g) (g07) | P6(g) | 2026-12-04 | profile, 100 iterations | N | complete |
| P39 | benchmarks.md:786-799 | kexec PMU profile (Conv 1,990, IPC 3.63, total 4,181 µs) | jetson-nano-1 | unknown | not recorded | 2026-05-15 | profile, 100 iterations | Y | partial |
| P40 | benchmarks.md:394-407 | sched-policy matrix, Pi 5 rows | pi-5-2 | AI_WEIGHTS synthetic/real; sha unknown | unknown | 2026-05-16 | `bench sched-policy --workload mixed --all` ×3, median | N | partial; the caveat @ :351-376 says these are noise-dominated |
| P41 | benchmarks.md:402-409 | sched-policy Jetson rows (81.2 % …) | jetson-nano-2 | P6(g) (g08) | P6(g) | 2026-12-04 | same | N | complete |
| P42 | benchmarks.md:413-418 | kexec sched-policy rows | jetson-nano-1 | unknown | not recorded | 2026-05-16 | same | Y | partial |
| P43 | benchmarks.md:518-524 | xgb-equiv 23/1000, 240,747 ns/decision | Pi 5 | pre-`443f6129` | 2.4 GHz assumed | 2026-05-15 | `bench xgb-equiv` | N | partial; result stale (fixed: 1000/1000) |
| P44 | benchmarks.md:580-586 | xgb-equiv-evict 1000/1000, 1,407,823 ns; earlier 100/100 at 1.43 ms | pi-5-2 | sha unknown | 2.4 GHz assumed | 2026-05-17 | `bench xgb-equiv-evict` | N | partial |
| P45 | benchmarks.md:860-871 | Pi 5 infer-stress matrix (330-331 req/s, min ~3,009 µs) | pi-5-2 | sha unknown; pre-#876 by its min | unknown | ~2026-05-15 | `bench infer-stress N [iters]` | N | partial; mislabelled cooperative |
| P46 | benchmarks.md:879-890 | Jetson infer-stress (481 … 280 req/s) | jetson-nano-2 | P6(g) (g09) | P6(g) | 2026-12-04 | `infer batch off/on`, `bench infer-stress N 50/25` | N | complete |
| P47 | benchmarks.md:898-909 | kexec infer-stress (239 … 143 req/s, tails to 1.5 s) | jetson-nano-1 | unknown | not recorded | 2026-05-15 | same | Y | partial |
| P48 | benchmarks.md:939-941; performance.md:133,137 | test counts 620+/615+/434/426; 327+; 431/415 | QEMU / Pi 5 / x86 | unknown | n/a | undated / Apr 2026 | `make test`, suite | N | none; all conflict |
| P49 | benchmarks.md:954-958,989 | Linux ctx 13.6 µs (pipe), UDS 23.7 µs, boot 20.8 s (7.3 kernel + 13.5 userspace per `07c6b243`), kernel 41.1 MB, ORT MNIST 0.117 ms (ORT 1.23.2, 8,538/s; Python/NumPy 0.086 ms per `358f7738`) | Jetson, Linux 5.15.148-tegra, JetPack 6 | no harness in repo; tool unrecorded | "1.5 GHz" stated; nvpmodel and EMC unrecorded | Apr 2026 | unrecorded (TODO cites LMbench as a reference, `docs/archive/todos/TODO - PHASE 6.md:477`) | n/a | none |
| P50 | cross-platform-inference-bench.md:64-66,99 | QEMU matmul FP32 54.3 ms 0.077 GFLOPS; FP16 116.5 ms; INT8 8.6 ms 0.488 GOPS; conv 4.52 ms | QEMU | unknown | host | ~2026-04-14 | `bench matmul/quant/conv` | N | none |
| P51 | cross-platform-inference-bench.md:70-72,101 | Jetson matmul FP32 1.022 ms 4.101 GFLOPS (peak 4.113); quant FP32 1.021; FP16 16.756 ms 0.250; INT8 2.516 ms 1.666 GOPS; conv 0.632 ms 0.714 GFLOPS | jetson-nano-2 | P6(g) (g11, g12) | P6(g) | 2026-12-04 | `bench matmul 50`, `bench quant 50`, `bench conv 200` | N | complete |
| P52 | benchmarks.md:265-266 | XGB decision latency "_t.b.d._" | — | — | — | — | — | — | missing |
| P53 | benchmarks.md:274-278 | simulator MLP 99.6 % vs XGB 95.3 % compliance | sibling repo | `results/eval_summary.csv` | n/a | undated | 200 episodes × 8 scenarios | n/a | partial (external repo, no sha) |
| P54 | performance.md:103 | timer frequencies 31.25 / 54 / 62.5 MHz | — | — | — | — | — | — | consistent with the 32 ns Jetson step (`docs/perf/context-switch.md` "Rule"); not a measurement |

Harnesses that exist:
- In SLM-OS itself: the shell verbs listed above (all present in `kernel/src/shell_sys.c`).
- `bench/475/` (llama.cpp reference under JetPack: `run-llama.sh`, `summarize-llama.py`, `prompts/p1-3.txt`, `llama-results-ca89968a.tgz`). It records `nvpmodel -q`, GPU cur/max frequency, `jetson_clocks --show` and tegrastats. That is the only Linux-side harness in the repo, and none of the audited docs use it.
- There is no repo harness for the Linux context-switch, UDS, boot or ONNX Runtime figures.
- `docs/evidence/nic-25/tools/bulk_xfer.py` is networking only.

`~/slmos-ref/derivatives/` paths cited by these docs: `~/slmos-ref/derivatives/sunset-3/P6/g/` (exists), `.../g07-mnist-profile.txt` (exists), `.../g09-g16-single-session.txt` (exists). No other derivative paths are cited.

#### Linux comparison: is it apples-to-apples?

No. Every row compares unlike things:

1. **Context switch (13.6 µs pipe vs 0.077 µs).**
   - Linux: a pipe ping-pong between two processes. Each hop is two syscalls, a pipe copy, a wake and a full process switch with an address-space change.
   - SLM-OS: one in-kernel `schedule()` that, by X1, probably does not switch at all.
   - The 177× is meaningless. A fair pair: two SLM-OS tasks of equal priority alternating on one CPU (forced switches), against Linux `lat_ctx -s 0 2` or two threads on one CPU with `sched_yield`, pinned with `taskset`.
2. **IPC (23.7 µs UDS vs 90 ns).**
   - Linux: a cross-process Unix-socket round trip.
   - SLM-OS: an 8-byte enqueue plus dequeue in one task with IRQs off (X3).
   - The 263× is meaningless. A fair pair: an SLM-OS two-task request/response through `msg_queue` or the router, against Linux pipe or UDS between two pinned threads.
3. **Boot (20.8 s vs 38.4 s).**
   - The Linux figure is "7.3 s kernel + 13.5 s userspace" (`07c6b243` message): `systemd-analyze` style, with firmware excluded.
   - SLM-OS's 38.4 s includes UEFI firmware from power-on.
   - The doc rightly gives no ratio. The Linux side is recoverable as systemd-analyze, not "not recorded".
4. **Kernel binary (41.1 MB vs 8,914 KB).** It is unknown which Linux file was measured (`Image`? with or without modules or initrd?). The SLM-OS image embeds GPU firmware, SASS and the operator library. The 4.6× compares different contents.
5. **MNIST (0.117 ms ORT vs 2.058 ms).**
   - ORT 1.23.2 runs multi-threaded with tuned BLAS. SLM-OS runs single-threaded, with Rust `opt-level="z"`.
   - Clocks: Linux "1.5 GHz" with unrecorded nvpmodel and EMC, against SLM-OS at 1728 MHz with EMC 3199 MHz.
   - The dates are 8 months apart.
   - A fair pair: ORT with `intra_op_num_threads=1`, at a recorded nvpmodel and with `jetson_clocks`, on the same board, with the same model bytes.
6. **Global problems.**
   - The Pi 5 column has no provenance and comes from a different kernel generation (X6).
   - The SLM-OS (Jetson) column runs at 1728 MHz and the Linux column at "1.5 GHz", so no row is at equal clocks.
   - No Linux raw output, script or nvpmodel is stored anywhere.
   - Template for a fixed comparison: `bench/475/run-llama.sh`, which records nvpmodel, GPU, EMC and CPU clocks per run. The Linux micro-benchmark side has no equivalent.

---

#### Area summary

**Counts by verdict (11 docs):**
- keep: 7 (boot, components, ipc*, lua, memory*, shell*, storage; * means some rows deferred to #1365)
- rewrite: 2 (benchmarks.md L; tutorials/performance.md M)
- merge: 2 (performance.md → benchmarks.md; cross-platform-inference-bench.md → benchmarks.md)
- archive: 0
- deferred (owner): 0 whole docs. Lock rows in ipc.md:51, memory.md:30, shell.md:53 and tutorials/performance.md:108 are deferred (#1365).

**The 5 most harmful stale claims:**
1. The `bench context` figures (77 ns, 1,600/1,858 ns) are presented as context switches, and as "177× faster than Linux", while the code most likely does not switch: the HIGH-priority bench task re-picks itself over the IDLE-priority shell (`kernel/src/shell_sys.c:935-943`, `kernel/src/shell.c:1221`, `kernel/sched/sched.c:1138-1143,2766-2789`). Affects performance.md:19-24, benchmarks.md:27-31,180,954 and tutorials:84-92.
2. "Interrupt latency" rows (performance.md:30-38, benchmarks.md:38-45,184) measure yield timing, not IRQs (`shell_sys.c:979-1021`).
3. "Why SLM-OS is faster" (benchmarks.md:969-974): "all code runs in kernel mode (EL1)" and "8-priority cooperative" are false (ADR 0009; `Makefile:83,97`). "No syscall" and "zero-copy" are false (`kernel/include/syscall.h:22-31`, `kernel/ipc/ipc.c:363`). Together with #1 and #3 of the cross-cutting findings, the Linux table's 177× / 263× ratios are unsupported.
4. The tutorial's build defaults and sizes: "make kernel = Debug" (tutorials:157-160) vs `BUILD_TYPE ?= Release` (`Makefile:13`); `STACK_SIZE 0x10000UL` 64 KB (tutorials:117) vs `0x40000UL` (`config.h:27`). memory.md:34's Rust heap row is wrong in all four columns (`config.h:207-213`).
5. Headline sizes and results that are 8× or more off or reversed:
   - Pi 5 binary "824 KB" (benchmarks.md:164,186,957) vs 8,029,824 B (`P6/tables.md:194`)
   - `bench shared` "GB/s" overstated 64× (X4)
   - xgb-equiv "23/1000, open #920" (benchmarks.md:518-534), though fixed in `443f6129` (1000/1000)
   - x86-64 "blocked by #141" (cross-platform-inference-bench.md:56), closed 2026-04-16

**Numbers the target docs should state that NO doc currently gives with complete provenance (gaps for the benchmark campaign):**
- Pi 5, everything at the current tree: context switch (with a forced-switch harness), IPC two-task round trip, IRQ latency (real tick-delta harness), MNIST, matmul/conv/quant (still TBD), sched decision latency (heuristic ~2 µs vs MLP 41.9 µs are April with no sha), binary size, boot time (P6's 15.2 s exists only in the archive), free memory. Each needs board, sha, image, and the Pi 5 clocks (`arm_freq` / measured).
- A real context-switch figure on both boards: two equal-priority tasks, `switch_to` count verified.
- Real IRQ latency: timer tick delta from the CNTHP compare value to handler entry, on both boards.
- Two-task IPC round trip and message-router publish → receive latency without UART (benchmarks.md:72 "~0.2 ms" is an estimate).
- Byte-accurate memory bandwidth (fix `bench shared` or add a STREAM-like verb).
- x86-64 (QEMU and test-pc) MNIST and matmul rows. Unblocked since #141 closed; still TBD at benchmarks.md:621-622.
- A Jetson MNIST explanation: 2.058 ms at 1728 MHz vs Pi 5 0.483 ms at 2.4 GHz, with Conv min 385 µs and avg 941 µs, and an 8.9 ms max tail. No investigation exists.
- Qwen2.5-1.5B decode tok/s and TTFT, GPU program and CPU path, against llama.cpp from `bench/475`. P6 (c) has SLM-OS 53.7 tok/s with clocks, but no audited doc states it.
- Jetson boot time banner → `slmos>` (P6 g10: "not available"), and boot time with and without models on the ESP, both labelled.
- A Linux reference set taken with a script stored in the repo, recording nvpmodel, `jetson_clocks`, EMC and CPU frequency, the same board and the same dates as the SLM-OS run: pipe/UDS/ctx (lmbench or equivalent, pinned), ORT single- and multi-thread, `systemd-analyze` plus a power-on → login measurement.
- Rows P6 left unmeasured: eviction GPU per-decision (g14/g15), WORK_STEALING=OFF comparison (g13), single-core Jetson (g22; it replaces the remaining kexec 1-core rows).
- Current test counts per platform with a date and sha (all four stated counts conflict).

### Area B2a: GPU and design

Auditor B2a. Repo at a0f8ef54 (2026-12-06). Read-only. Every claim checked against code, merged ADRs or git history; items without evidence are under "unverified suspicions".

Cross-cutting fact used throughout: **all the 49.4 to 49.5 tok/s Qwen2.5-1.5B numbers predate GQA-on-HMMA.** That change (#1167, PR #1178, d2bc4a46, 2026-11-08) is not an ancestor of 1c392ce5, 7745382b, 9697466a, 6c0735b7 or 78105b51 (checked with `git merge-base --is-ancestor`). Per docs/design/slm-gpu-program.md:73-78, PR #1178 took p1 to p3 decode from 49.5 to 53.0 tok/s, the 64-row prefill from 72.5 to 67.8 ms and TTFT from 75 to 70 ms. ADR 0018:453-454 records "K4 production rows (Qwen 53.685-53.802 tok/s)" at Phase 3 entry (Dec 2026). The headline "49.5 tok/s against llama.cpp's 43.0" in ADRs 0003 and 0005 and in three design docs is therefore the *pre-#1167* figure. The current number is about 53.7 tok/s.

---

##### docs/fact-sheets/gpu-inference.md (49 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: one-table summary of GPU/accelerator inference per platform. new-reader, developer.
- Stale or wrong claims:
  1. "**Jetson SLM-class operator library (full Qwen forward chain on GPU)** — ... current coverage is RMSNORM, GQA_ATTN FP16, EMBEDDING.Q4K FP16, MNIST MLP. RoPE, SwiGLU, LM-head are scoped under ..." is listed under "Skipped / Blocked" @ gpu-inference.md:35. Truth: the whole forward pass runs on the GPU program, which includes RoPE, SwiGLU and LM head (runtime/src/slm/gpu_program.rs:38-39 `Rope = 1, SwiGlu = 2`, :637-670 RoPE ops, :687 SwiGlu, :707-708 `OpClass::LmHead` matmul). ADR 0003 (docs/adr/0003-slm-gpu-graph.md:25) says "A UEFI-direct session runs every token in the program." The fact sheet's own row 24 already says the GPU program works, so the sheet contradicts itself. **H**
  2. Links `docs/design/gpu-qmd-per-dispatch.md` @ :35 and :47. That file does not exist (`ls` fails). The only copy is docs/archive/plans/gpu-qmd-per-dispatch-plan.md. **M**
  3. "Inference backend ... CPU NEON (default) + **GA10B GPU fastpath via v7 dispatch loop**, gated by `gpu use inference on`" @ :26. This leaves out the SLM GPU program, which is *not* gated by `gpu use inference`. `Session::choose_path_inner` (runtime/src/slm/session.rs:388-413) checks only the session's GpuMode and the cold-channel backend. No `slm_gpu_inference_enabled` call appears in runtime/src/slm/. The gate applies only to the MNIST fastpath (runtime/src/inference/engine.rs:1212-1224). **M**
  4. "Host-side test count: 41 tests (26 bringup + 15 platform shim)" for Jetson, "117 tests across 5 suites" for x86 @ :25. Truth: host-tools/gsp-harness/test_ga10b_bringup.c has 106 `static void test_*` functions and test_nvidia_gsp_platform.c has 15. The five x86 suites (test_bringup 41, test_falcon 43, test_nvfw 14, test_nvidia_vbios 31, test_rpc 22) total about 151. The x86 doc itself says 125 (x86-64-gpu-inference-status.md:122) and 123 (:1113). Three different numbers, none current. **L**
  5. "#682 — Pi 5 AI HAT+ Hailo-8L boundary IN wedge ... Awaiting Hailo support" @ :37. Truth: #682 is CLOSED NOT_PLANNED (`gh issue view 682`). The canonical write-up is docs/hailo-inference-wedge.md. **M**
  6. "Platform shim (`gsp_platform_ops`) Complete (11/11 fns)" and "Engine reset + PIO IMEM/DMEM ... Working on GSP Falcon" for Jetson @ :12/:14. These describe the GSP-RM shim, which does not drive GA10B: docs/nvidia-gsp.md:284 says the GSP-RM sequence "does not apply to Jetson compute". The cold bring-up is `ga10b_cold_run` (ACR on the GSP RISC-V, then the PMU; kernel/gpu/nvidia/ga10b_cold.c:499, :704, :1053). Misleading rather than false. **L**
  7. The eviction GPU figure (0.25 ms per decision, 10/10 boots) is tagged as "measured on the former Jetson kexec boot ... not re-measured on UEFI-direct" @ :28. This is honest, but it is a stale number kept in a current table. The re-measurement is open as #1358. **L**
- Missing topics: decode/TTFT/prefill headline for Qwen2.5-1.5B on the GPU program (about 53.7 tok/s, ADR 0018:454; slm-gpu-program.md:73-78); `slm launch --gpu auto|cpu|on` semantics; channel recovery (ADR 0006, `nvgpu cold recover`); `slm outcheck`; `slm gpu opcheck`; GQA on HMMA (#1167); the per-op hybrid path's backend counters (`slm gpu ops`, #1349; kernel/src/slm_shell.c:1939-1941).
- Overlap with: docs/design/slm-integration.md capability matrix (rows 72-78, the same RMSNORM/GQA/EMBEDDING list); docs/fact-sheets/slm-integration.md; docs/gpu-compute.md status.
- Numbers stated:
  - 0.154 ms per GPU-served sched-MLP pass @ :28. Provenance complete (2026-12-04, jetson-nano-2, UEFI-direct, image cae637f7 / sha 6ccbc328, CPU NDIV 135, EMC 3199, GPC 1020, method `sched stats` after five `bench sched-policy`, n=77).
  - 0.23 ms (kexec v6 helper, 2026-10-30) @ :28. Partial; predates ADR 0018 (kexec).
  - 0.25 ms eviction decision (was 0.71) @ :28. Partial; kexec path.
  - ~40 µs/dispatch L2 evict @ :23. None.
  - "17 GA10B blobs" @ :15. kernel/arch/arm64/nvidia_ga10b_firmware.S has 18 `.incbin`; unverified whether all 18 are firmware.
  - Test counts @ :25. Stale (item 4).
- Contradictions where code may be wrong: none.
- Verdict: **rewrite (S-M, about 1.5 h)**. Reasons: the Skipped section contradicts the matrix, the link is dead, the headline LLM number is missing, and the test counts are stale.

---

##### docs/design/slm-gpu-program.md (262 lines, last touched 2026-12-05, 5e95d1b1 SLM: hybrid ops record their backend; sessions open through choose_path (#1349, #1362) (#1370))
- Purpose / audience: how the whole-forward GPU program (ADR 0003) is built, checked and measured. developer, researcher.
- Stale or wrong claims:
  1. The "Measurements on SLM-OS" table @ :110-127 (49.513 to 49.531 tok/s, TTFT 75 ms, prefill 72.4 to 72.7 ms, "C3K kernels at 78105b51") is the pre-#1167 build. The same doc's :73-78 says GQA-HMMA moved these to 53.0 tok/s / 67.8 ms / 70 ms. A reader taking the table as current is misled; it needs a "before #1167" label or replacement. Truth: d2bc4a46 (#1178) is not an ancestor of 78105b51. **H**
  2. "`slm gpu inject hang` and `fault` each ... replay on the CPU ... Consumers on that channel then time out too until a reboot." @ :156-159. Truth: since #1171 the channel is recovered in place and the session replays on a rebuilt GPU program (ADR 0006:5 and :34; this doc's own :90-94 and :164-176; kernel/gpu/slm_prog.c:1269 `recover_after(...)` returns `SLM_PROG_ERR_RECOVERED`). **M**
  3. "A decode step takes 19.82 ms: 19.32 ms on the GPU" @ :130. Pre-#1167; same issue as item 1. **L**
  4. "Launch overhead, measured with the earlier kernels: 4.1 us" @ :151-152. Self-flagged as old, with no build given. **L**
  5. There are two "Concurrency and failure" sections (@ :84 and @ :238) with overlapping content. Structural. **L**
- Missing topics: a current (post-#1167, post-ADR 0018) measurement table with sha; `slm outcheck` (kernel/src/slm_shell.c:2158) is only cross-referenced to the deploy guide; `slm gpu ops` per-backend counters are mentioned (:107) but have no output example.
- Overlap with: ADR 0003 Evidence, ADR 0005 Evidence (same numbers); docs/design/slm-integration.md "Telemetry" (`--profile` cost table and class split); docs/deploy/jetson-uefi-direct.md:883-1009 (shell-verb tables).
- Numbers stated:
  - GQA harness table @ :63-71. Partial (25W, 918 MHz, native harness `scripts/cuda/harness/gqa_bench.cu`, L2 scrubbed; no sha, no date).
  - 49.5→53.0 tok/s, 72.5→67.8 ms, 75→70 ms; long-context 1900-token generation at `--ctx 2048` 51.8 vs 37.8 tok/s, positions 1980-2040 50.5 vs 29.5 @ :73-78. Partial (board, clocks, PR #1178; no image sha, date or prompt; "p1 to p3" for the short runs, the long-run prompt not named).
  - Main table @ :117-127. Partial-to-complete (board, cold UEFI-direct, GPC/EMC, kernel sha 78105b51, CUDA 12.0, method `slm reset/prompt --raw --max 256/gpu profile`, prompts p1-p3; image sha and date missing, git shows 78105b51 = 2026-11-07). Predates #1167.
  - 49.42-49.44 tok/s / 88.5 ms / 91-92 ms (97d69f43) @ :131-133. Partial; superseded.
  - 48.92 tok/s under race @ :161. Partial.
  - Recovery timings, 1.594 s / 124.7-125.0 ms / 134 ms / 157-181 ms @ :173-176. Partial (2026-11-08, jetson-nano-2, image 1c392ce5 for the gate boot).
  - 49.416-49.528 tok/s gate boot @ :176. Partial (image 1c392ce5, date; no clocks restated). Pre-#1167.
  - C3K native, 22.47 ms / 44.5 tok/s / 71.4 ms @ :186-187. Partial (CUDA 12.6, MAXN_SUPER, 1020 MHz, 479 ops; no date or sha).
  - ncu 2-10 % / 13-23 %, 3.44 G mma/s, 7.7 %, 99.47 % @ :215-222. Partial.
  - 47.8 vs 49.4 tok/s q8_1 emulation cost @ :261. None.
- Contradictions where code may be wrong: none found.
- Verdict: **keep, edit (S-M, about 1-2 h)**. Label the pre-#1167 table, fix the "until a reboot" line, merge the two concurrency sections, and add a current measurement row.

---

##### docs/design/slm-integration.md (694 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360); footer says "Last updated: 8 May 2026")
- Purpose / audience: the original Qwen2.5-1.5B integration design spec (model choice, runtime stack, memory, CLI, GPU paths, telemetry, targets). developer, historical.
- Stale or wrong claims:
  1. "Operators still CPU-only on Jetson | RoPE, SwiGLU (down-projection), LM-head (full transformer chain not yet GPU-resident)" @ :77. Truth: the GPU program runs all of them (runtime/src/slm/gpu_program.rs:637-708; ADR 0003:25). **H**
  2. "GPU acceleration native (in-house GA10B driver, Option A) | 🟡 GMMU + dispatcher landed; transformer-op coverage incomplete" @ :74, and "**Native bare-metal GA10B GPU dispatch (Option A).** Stretch goal — blocked on `nvgpu` phases 6–8" @ :640-642. Truth: cold bring-up and the GPU program shipped (#1088, ADR 0003, ADR 0018). **H**
  3. "GPU acceleration on the cold channel ... ✅ shipped — `gpu use inference on` runs MNIST MLP through HMMA SASS" @ :72. Describes only MNIST; it leaves out the Qwen GPU program, the doc's own subject. **H**
  4. "| `slm bench <handle> [--prompt-len N] [--gen-len M] [--runs R]` | Synthetic throughput benchmark ..." @ :274, and "`slm bench`" as a telemetry surface @ :462. Truth: there is no `bench` verb. The dispatch tables kernel/src/slm_shell.c:2149-2195 and the usage text :2112-2140 do not have it; `slm bench` prints "unknown verb". **H** (a benchmark campaign would try it)
  5. "Rust runtime heap raised for Qwen2.5-1.5B (#634) | ✅ default 128 MB | ✅ 128 MB | ✅ **256 MB**" @ :71, and "**Rust heap** | **128 MB**" @ :231. Truth: kernel/include/config.h:207-213 sets Jetson 1024 MB, Pi 5 256 MB, QEMU/x86 4 MB. **M**
  6. "`slm stats [<session_id>]`" @ :273. Truth: the session is required (`slm_stats` returns usage if argc < 3, kernel/src/slm_shell.c:1547-1549). **L**
  7. The `slm launch` row @ :265 omits `--sampler --temp --topk --topp --seed`, which exist (kernel/src/slm_shell.c:694-733, usage :2121-2122). **L**
  8. The Path A/B text @ :332-365 says "Path B ... phases 1–5 done, 6–8 in progress per `docs/archive/handoff/jetson-capstone-handoff.md` ... is the long-term home". Historical: Path B shipped differently (one GPU program, not the per-op SASS library). It is labelled history only for Path A. **M**
  9. "Performance budget ... Tier 1 ... **25–35 tok/s**; Tier 2 10–14; Tier 3 45–60" @ :418-422, "Path C CPU ... **8–12 tok/s**" @ :432, and "realistic ~25–35 tok/s on Orin Nano" @ :29. These are design-time estimates presented beside measured results. Truth: measured about 53.7 tok/s GPU (ADR 0018:454) and **0.400 tok/s** CPU (docs/deploy/jetson-uefi-direct.md:347-348), so the CPU estimate is 20-30x off. **H** for the CPU figure.
  10. "Performance targets ... GPU Path A" @ :512, "Tensor-core utilization ... **≥ 60 %**" @ :521-522. Superseded by ADR 0005:9 (DoD 6 replaced by the decode-bandwidth parity criterion). Not marked superseded. **M**
  11. The "Component Integration" YAML @ :538-575 cites `components/slm-runner/manifest.yaml`, and says "`component run slm-runner` and the system becomes a chat service" @ :578. Truth: no such manifest exists. slm-runner is an in-kernel service started by `slm runner start` (kernel/src/slm_runner.c:1-17; kernel/src/slm_shell.c:2193). **M**
  12. Build plan @ :591 "`gpu/sass/qwen2/{tier1,tier2}/*.sass.bin` ... Built with nvcc on a Jetson's L4T". The path does not exist. Shaders come from `make oplib-shaders` with host CUDA 12.0 (Makefile:1165; slm-gpu-program.md:41-43). **M**
  13. Build plan @ :596 "Tests | `runtime/src/slm/tests/`". The directory does not exist. **L**
  14. The FFI block @ :605-615 (`rust_slm_load(const char *name, const uint8_t *gguf, size_t len)`, `rust_slm_session_open(int32_t handle, const slm_session_cfg_t *cfg)`) does not match kernel/include/slm_ffi.h:1583 (`rust_slm_load(const uint8_t *name, const uint8_t *data, size_t data_len)`) or :2019. **L**
  15. "Shell wiring ... Calls `shell_register_command("slm load", ...)`" @ :593 and "registered via `shell_register_command()`" @ :256. Truth: the `slm` entry is in the static table kernel/src/shell.c:141, with verbs dispatched in `cmd_slm` (kernel/src/slm_shell.c:2170). **L**
  16. The Example session @ :296-314 shows `backend=GPU+CPU(gpu_ops=5/8 ...)` and `decode=27.400 tok/s`. Flagged "illustrative" @ :277, but on UEFI-direct `--gpu auto` opens the GPU program, which prints `backend=GPU program(...)` (docs/deploy/jetson-uefi-direct.md:911). **L**
- Missing topics: models delivered from the ESP at boot (`/boot/models`, ADR 0002; kernel/src/boot_models.c); GPU program and `choose_path` (#1362); channel recovery (ADR 0006); `slm outcheck`, `slm gpu opcheck/profile/inject/ops`; `slm runner`/`slm ask`; FP16-activation sampler decision (ADR 0004).
- Overlap with: docs/fact-sheets/gpu-inference.md and fact-sheets/slm-integration.md (capability matrix); slm-gpu-program.md (telemetry/profile numbers @ :476-490); tutorials/slm-prompt.md (CLI); tutorials/slm-component.md (slm-runner); docs/deploy/jetson-uefi-direct.md (verbs).
- Numbers stated:
  - Model and memory sizes @ :17, :28, :230-233. Design estimates.
  - Example 27.400 tok/s / 312 ms @ :305. Illustrative; no provenance.
  - Budget tables @ :29, :418-432. Estimates; no measurement.
  - Numeric-fidelity table @ :164-171. Partial (x86 host, llama.cpp ca89968a, one thread, prompts bench/475; no date or sha).
  - `--profile` table, 49.444/49.402/49.394 tok/s, 2026-11-07, jetson-nano-2, GPC 1020/EMC 3199, p1 greedy @ :476-490. Partial (no image sha). Pre-#1167; the class split "GQA 1.65 ms" is pre-HMMA GQA.
  - 4.6 % / 99.47 % @ :499-500. Partial.
  - 41.3 % parity @ :460. Per ADR 0005.
- Contradictions where code may be wrong: `slm bench` (item 4) is specified with the behavior "warm-up, R runs, reports prefill tok/s, decode tok/s, TTFT, peak-resident MB" and was never implemented. This could become an issue if the benchmark campaign wants an in-OS harness. Today runs are scripted from `slm reset` + `slm prompt` + `slm stats --gpu`.
- Verdict: **rewrite (L, about 4 h)**. Split it into a current "SLM on SLM-OS" reference (CLI, memory, paths, measured numbers) and move the original design rationale (Paths A/B/C, tier budgets, targets) to archive or to a short "original design" appendix marked superseded by ADRs 0001/0003/0005.

---

##### docs/design/gpu-per-op-dispatch.md (255 lines, last touched 2026-12-04, 2e612e48 (#1360); footer 2026-04-26)
- Purpose / audience: spec to replace the name-based MNIST GPU eligibility with graph-aware per-op ONNX dispatch. developer.
- Stale or wrong claims:
  1. "**Jetson #258** (PBDMA doorbell blocked at NS EL2) blocks all per-op dispatch on Jetson" @ :217-219 and :244, :253. Truth: #258 is CLOSED, and the doorbell works (cold channel dispatches MNIST, sched, eviction and oplib; CLAUDE.md "GPU compute works after a UEFI-direct boot (#1088)"; kernel/gpu/nvidia/ga10b_cold.c:1144 `step_channel`). **M**
  2. Code references `runtime/src/inference/engine.rs:682` @ :16 and `gpu.rs:142` @ :39. Truth: `mnist_gpu_fastpath_eligible` is at engine.rs:1212, `gpu_execute_matmul` at gpu.rs:148. The quoted function body is also old: the current code consults `slm_gpu_inference_enabled()` and `registry::gpu_dispatch_enabled` (engine.rs:1212-1230), not just the name. **L**
  3. "**Tracking:** to be filed alongside the first implementation PR" @ :6. No issue references this spec (`gh issue list --search` finds none). No `slm_gpu_op_*` / `slm_gpu_alloc_fb` symbol exists (grep of kernel and runtime). Spec-only for 8 months. **L**
  4. "`CLAUDE.md` §"Jetson GA10B — Ampere compute dispatch uses PCAS2_B"" @ :252. That section is not in CLAUDE.md (grep `PCAS2_B` CLAUDE.md finds nothing). **L**
  5. "`host-tools/gsp-harness/test_*` ... per-op host-side tests" @ :195/:200. The proposed file test_gpu_per_op.c does not exist (expected for a spec). Informational.
- Missing topics: the per-op *SLM* hybrid path that exists (`ForwardPath::PerOp`, `slm gpu ops`, forward.rs `rmsnorm_hybrid`/`gqa_decode_hybrid` at runtime/src/slm/forward.rs:95-263). The doc's title collides with that path, which confuses readers.
- Overlap with: gpu-policy-models.md (cross-references); gpu-compute.md (select_backend / gpu_execute_matmul stub).
- Numbers stated: `MNIST_GPU_SCRATCH_BYTES = 1 MB` @ :158 (proposal).
- Contradictions where code may be wrong: none. It is a proposal.
- Verdict: **archive (abandoned plan)**. It was never filed or started, its blocker is gone, and GPU work went to the GPU program and the cold pipelines. If the owner still wants ONNX per-op dispatch, the alternative is a rewrite (S, under 1 h): refresh the blockers, rename to "onnx-gpu-per-op-dispatch" and file an Icebox issue. The owner decides.

---

##### docs/design/gpu-policy-models.md (356 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: spec and implementation record for running the sched MLP and eviction Q-net on GA10B. developer, researcher.
- Stale or wrong claims:
  1. "PR-6 | **Eviction dispatch — SLM-OS side landed, QEMU-verified; hardware criteria open.** Tracked as #965" @ :318. Truth: #965 is CLOSED and #964 is CLOSED (`gh issue view`). The header @ :9 says "implemented". **M**
  2. "Shape constants in `kernel/sched/ai/ai_types.h:105-115`" @ :107. Truth: the MLP constants are at ai_types.h:117-127 (`AI_MLP_LAYER0_IN` :117 ... `AI_MLP_MAX_DIM` :127). **L**
  3. "the eviction Q-network in `runtime/src/eviction/`" @ :34-35 and :55. The directory does not exist; the code is runtime/src/mm/eviction/. **L**
  4. "Same `scripts/build-shaders.sh` recipe" @ :194. The file does not exist (shaders: `make oplib-shaders`, Makefile:1165). "staged under `scripts/sched-weights/`" @ :131 and :205: the directory does not exist. **L**
  5. "Tensor-core variants are tracked in the per-op GPU dispatch spec follow-up (`docs/design/gpu-per-op-dispatch.md`)" @ :337-339. That spec is FP32 only (gpu-per-op-dispatch.md:91-92) and says nothing about tensor cores. **L**
  6. The PR-3 row cites per-op timing "`Last pipeline ops:` in `eviction stats`, a line removed ... in #1252" and the 0.23 ms kexec figure @ :315. Historical numbers sit in the active table. The current UEFI figure, 0.154 ms, is only in the fact sheet. **L**
- Missing topics: the current UEFI-direct sched/eviction dispatch numbers (0.154 ms sched; eviction not re-measured, #1358); `nvgpu cold check` output; fixed batch of 64 in the cold eviction pipeline (stated only in the fact sheet).
- Overlap with: docs/eviction.md §"GPU dispatch status"; fact-sheets/gpu-inference.md :28 (toggle row repeats the same numbers); fact-sheets/ai-scheduler.md (unchecked).
- Numbers stated:
  - Weight sizes 516 KB / 17.3 KB @ :137/:161. Derived; fine.
  - 183–189 → 154–155 µs op sum (2026-10-31, jetson-nano-2) @ :315. Partial; kexec path.
  - 0.23 ms per pass / 2.76 ms first @ :315. Partial; kexec path.
  - 0.25/0.56 ms eviction (was 0.71/2.38) @ :318. Partial; kexec path.
  - 8/10 and 10/10 boots @ :318. Partial; kexec path.
  - 5/5 argmax / 0.000275 max abs err @ :314. Partial; Linux producer (removed).
- Contradictions where code may be wrong: the user-facing note string in kernel/src/gpu_consumer.c:159-168 (and its comment :154-161) still tells operators "~0.23 ms ... 2026-10-31", the kexec v6 figure. The current UEFI measurement is 0.154 ms (gpu-inference.md:28). The code text is the stale side, a small fix.
- Verdict: **keep, edit (S, under 1 h)**. Close PR-6, fix the paths and line refs, and move the kexec-era timings into a "history" paragraph.

---

##### docs/design/gpu-weights-pool.md (458 lines, last touched 2026-12-04, 2e612e48 (#1360); footer 2026-05-10)
- Purpose / audience: design of the GPU-VA weights pool used by the per-op hybrid path. developer.
- Stale or wrong claims:
  1. "~7 calls per layer × 30 layers = 211 calls per token, GQA_ATTN ... = 30 calls per token" @ :43-44; "`attn_*.weight` × 30 layers" @ :71-72; KV "30 layers × 2 ..." @ :77; "~250 tensors for Qwen 30 layers" @ :105. Truth: Qwen2.5-1.5B has 28 layers (slm-integration.md:30 "28 layers"; slm-integration.md:300 example `blocks=28`). The arithmetic is also inconsistent (7×30 = 210, not 211). **L** (the section is marked historical, but the figures are factual errors)
  2. The "Implementation PR sequence" W1-W8 table @ :268-279 has no status. Code shows W2/W3 (registry.rs:80-155 `GpuTensorRef`/`gpu_tensor_map`; slm_ffi.c:2468/2521 `slm_runtime_stage_weight`) and W4/W6/W7 hybrids (forward.rs:138 `embedding_lookup_hybrid`, :223 `swiglu_elementwise_hybrid`, :263 `gqa_decode_hybrid`) present. A reader cannot tell what landed. **L**
  3. The status header @ :9-19 says the pool is "implemented on the GA10B cold channel". ADR 0003:27 (note 2026-12-04) says "Only the kexec per-op weights pool and its staging were removed (E1)". These agree, but the doc does not say which forward path uses the pool today: per-op only, after `nvgpu oplib wpool`. Clarity gap, not wrong.
- Missing topics: how to tell whether a session's per-op ops used staged weights (`slm gpu ops`, #1349); not listed in docs/design/README.md (the index has no entry for gpu-weights-pool.md).
- Overlap with: docs/deploy/jetson-uefi-direct.md "Operator library on the cold channel".
- Numbers stated: sizing table @ :68-77 (estimates, layer count wrong); "1.5 GB" / "1536" pool size @ :12, :82 (instruction); memory windows @ :291-301 (kexec estimate); "~30 ms per GB" memcpy @ :377 (none).
- Contradictions where code may be wrong: none.
- Verdict: **keep, edit (S, under 1 h)**. Fix the layer count, add a status column to W1-W8, add an index entry. Optionally condense the kexec sections.

---

##### docs/design/admin-telemetry-suite.md (502 lines, last touched 2026-12-04, 2e612e48 (#1360))
- Purpose / audience: spec for the gpu-use toggles, latency/rate counters, telemetry feed (telemetryd), model upload/launch and the Lua admin TUI. developer, lab-operator.
- Stale or wrong claims:
  1. "**Status:** Draft, 2026-04-25 / **Owner:** TBD" @ :3-4. Truth: M1-M6 shipped (docs/demo-admin.md:3-5 "Milestones: M1 #413 ... M6 #419"; kernel/include/latency_hist.h, kernel/src/gpu_consumer.c, kernel/src/tcp_telemetry_server.c, kernel/src/model_engine.c, `admin` command kernel/src/lua_shell.c:122). **M**
  2. §9.1 "**sched / eviction** — accepts with a "scaffold only" warning ... No shipped policy returns true today." @ :337. Truth: `ai_mlp` declares `.has_gpu_backend = true` (kernel/sched/ai/sched_ai.c:292). gpu_consumer.c:153-168 returns a "perf note" instead of the scaffold warning for it, and `MlpPolicy::has_gpu_backend() = true` (gpu-policy-models.md:318). The negative test text @ :453 is the same stale claim. **M**
  3. §11.1 "Source: `runtime/lua/admin.lua` ... Embedded ... via `.incbin` in `kernel/src/admin_script_embed.S`. Written to `/scripts/admin.lua`" @ :395-396. Truth: the source is scripts/admin.lua. It is written to `/mnt/files/admin.lua` by kernel/src/demo_init.c:111-114 (symbol `demo_admin_lua_start`, :38). admin_script_embed.S does not exist. **M**
  4. §11.4 helper `runtime/scripts/admin/slm-model-upload.py` @ :431 and `scripts/slm-put.py` @ :433. Neither exists. **L**
  5. §3 table "GPU shell | `kernel/src/shell_sys.c:2641,2703`" @ :45. Truth: `cmd_gpu` is at shell_sys.c:5420 and `cmd_nvgpu` at :7139. Other §3 line refs are equally old (e.g. `sched_ai.c:73-81` @ :316). **L**
  6. §5 lists `sched policy <name> [--backend cpu|gpu]`, `model upload`, `stats sched|eviction|inference|latency`, `telemetry subscribe` @ :91-109 as commands. Truth: no `--backend` flag exists (grep `--backend` kernel/src finds nothing); there is no top-level `stats` command in kernel/src/shell.c; `telemetry` supports only `stats|list-topics|server` (kernel/src/shell.c:123). §14 records some of these as deferrals, but §5 still presents them as the command surface. **M**
  7. "Per-decision publish rate while an AI policy is active is dispatcher-rate (every yield point under `COOP_PREEMPT`)" @ :232. Truth: hardware preemption is the default on Pi 5 and Jetson (memory/CLAUDE.md, #777, JETSON_HW_TICK=ON); `COOP_PREEMPT` defaults off there (CMakeLists.txt:383). Lock/scheduler adjacent, so partly deferred to #1365. **L**
  8. "With `heuristic` (the default policy)" @ :229. Unverified for AI_SCHED=ON builds; see suspicions.
- Missing topics: `telemetry server` controls are covered; the `gpu tier` command (kernel/src/shell_sys.c:5425, #664) and `gpu debug` are not mentioned beside `gpu use`.
- Overlap with: docs/demo-admin.md (runbook); docs/fact-sheets/lua.md; docs/networking.md (telemetryd port 2325, in-flight).
- Numbers stated: port 2325, 4 sessions, 4 KB TX ring, component idx 49 @ :248, :270. Match code (tcp_telemetry_server.h:44-45; tcp_telemetry_server.c:56). TOPIC_NAME_LEN 16 / MAX_MSG_LEN 512 @ :209. Match runtime/src/msg_router.rs:24-25. "payloads stay within 60 bytes" @ :284 is stale against the 512 cap, but it describes the payload format, not the cap (L).
- Contradictions where code may be wrong: §5/§6 promise `sched policy --backend`, `model upload`, a blocking `telemetry subscribe` and `slm.inference_rate()` per-model maps. §14 marks most as deferred. Only `--backend` (§5, §6.3 `opts.backend`) has no deferral note, so it is a candidate issue or a spec deletion.
- Verdict: **rewrite (M, about 2 h)**. Turn it into an "as built" reference (or merge into docs/demo-admin.md plus fact-sheets/lua.md), keep the deferral list, and fix §9.1 and the paths.

---

##### docs/gpu.md (392 lines, last touched 2026-12-04, 2e612e48 (#1360); footer "April 2026")
- Purpose / audience: GPU HAL overview (gpu_driver, buffers, cache ops) plus Jetson notes. developer.
- Stale or wrong claims:
  1. "This means true bare-metal GPU compute is impractical without a Linux-like environment to load GSP firmware. SLM-OS therefore focuses on ... future GPU compute via TensorRT (Phase 5)" @ :46-49. Truth: SLM-OS cold-boots GA10B bare-metal and runs compute (kernel/gpu/nvidia/ga10b_cold.c:310-1206 step_power...step_policies; ADR 0003; ADR 0018). The status header @ :5-11 says so, which contradicts the body. **H**
  2. "Jetson Orin Nano GPU (Future)" section @ :219-260: "Bandwidth | 68 GB/s" @ :229. Truth: 102.37 GB/s LPDDR5 peak on the Super board at EMC 3199 MHz (ADR 0005:5 and :26). 68 GB/s is the non-Super figure, and the lab boards run EMC 3199. **H** (headline hardware number)
  3. "GSP Firmware Requirement ... Firmware loaded from `/lib/firmware/nvidia/` ... Required for any GPU operation ... full GPU compute requires either Linux L4T ... or TensorRT" @ :232-242. Truth: GA10B does not use GSP-RM (docs/nvidia-gsp.md:263-284); the ACR runs on the GSP RISC-V from embedded firmware (ga10b_cold.c:499, :704; kernel/arch/arm64/nvidia_ga10b_firmware.S). **H**
  4. "Tegra Host1x ... push buffers ... syncpoints" and "Implementation Plan ... Milestone 4: Basic Host1x initialization ... Phase 5: TensorRT integration" @ :244-260. Truth: GA10B compute uses GPFIFO channels, runlists and semaphores (kernel/gpu/nvidia/ga10b_chan.c; ga10b_prog.c). There is no Host1x or TensorRT code. **M**
  5. The architecture diagram shows "gpu_nvidia_driver (Jetson - future)" @ :77. Now real (kernel/gpu/gpu_nvidia.c). **L**
  6. The File Structure @ :357-365 lists only gpu.h, gpu.c, cache.c, gpu_stub.c, gpu_nvidia.{h,c}. Truth: kernel/gpu/ also holds nvidia/ (about 40 files), slm_prog.c, operator_*.c, oplib_*.c, gpu_chan_state.c. **M**
  7. "Next steps: GSP firmware loading, Host1x DMA, compute shader dispatch" @ :377. Done by other means. **L**
- Missing topics: the cold bring-up steps; channel/VM; operator library; GPU program; recovery; L2 evict / cache policy for GPU (the cache section here is the generic DC CVAC story); the `gpu use|tier|debug|qmd-selftest` verbs (shell_sys.c:5420-5520).
- Overlap with: gpu-compute.md (nearly the same status banner and GSP narrative); nvidia-gsp.md (GSP); docs/deploy/jetson-uefi-direct.md "GA10B cold bring-up".
- Numbers stated: 1024 CUDA cores, 32 tensor cores, 8 GB, **68 GB/s** (wrong for Super at 3199), 67 TOPS @ :226-230. Spec-sheet figures, no source. NV_PMC_BOOT_0 values @ :371-375 (probe, April 2026, kexec era; still valid IDs).
- Contradictions where code may be wrong: none.
- Verdict: **rewrite (M, about 2-3 h)**. Keep the HAL API reference (it matches kernel/gpu/gpu.h:39-56 exactly), replace the Jetson "Future" and GSP sections with a pointer-level overview of the GA10B stack, and **merge docs/gpu-compute.md into it**.

---

##### docs/gpu-compute.md (251 lines, last touched 2026-12-04, 2e612e48 (#1360); footer "Created April 2026")
- Purpose / audience: inference-engine GPU backend selection (ONNX path) and MNIST fastpath. developer.
- Stale or wrong claims:
  1. "Current Status ... Jetson Orin Nano | `DetectedNoCompute` — GPU probed, GSP not loaded | CPU" and "All inference currently runs on the CPU backend. The GPU framework ... will activate automatically when GSP firmware support enables `GpuStatus::ComputeReady`." @ :238-246. Truth: the doc's own status header @ :5-12 and the MNIST fastpath (engine.rs:1212, 1338); `compute_ready` is 1 on Jetson (:28 of the same doc). **H**
  2. The architecture diagram @ :81-83 has "Kernel GPU Driver gpu_submit() / gpu_wait() (not implemented — GSP req)", and the Overview @ :47 says Ampere "require[s] ... GSP firmware for actual compute". Truth: same as gpu.md item 3. **M**
  3. The "GSP Firmware Path (Future)" section @ :203-221 (load from /lib/firmware, Host1x push buffers, syncpoints). Superseded by the cold bring-up (#1088). **M**
  4. The Jetson `model gpu` sample output "Compute: Detected (compute not ready - GSP required) ... Inference: CPU only" @ :187-199. Runtime still has this string for the DetectedNoCompute state (runtime/src/lib.rs:9928), but on a cold-booted Jetson the status should be ComputeReady. The example is labelled "with GPU detected but no GSP", so it shows a state that the supported boot does not reach. **L**
  5. "When GPU compute is not available (the current state on all platforms)" @ :109. Truth: Jetson is ComputeReady. **M**
- Missing topics: `gpu use inference` / `model use-gpu` toggles that gate the MNIST fastpath (engine.rs:1218-1230); the fact that SLM (GGUF) inference does not go through `select_backend` at all.
- Overlap with: gpu.md (banner, GSP, cache); gpu-per-op-dispatch.md (select_backend, gpu_execute_matmul stub at gpu.rs:148, still `Err(GpuError::NotReady)`, which is accurate).
- Numbers stated: thresholds 4096/8192 elements @ :104-106 (unverified against gpu.rs; `select_backend` at gpu.rs:116); 1024/32 cores @ :195-196.
- Contradictions where code may be wrong: none.
- Verdict: **merge into docs/gpu.md (M, as part of the gpu.md rewrite)**. The body contradicts its own header.

---

##### docs/nvidia-gsp.md (480 lines, last touched 2026-11-11, 98e17440 Remove the CPU-sharing NC axis on Pi 5 and Jetson (#1193) (#1225))
- Purpose / audience: GSP-RM boot-sequence research and the `gsp_platform_ops` shim contract; mostly x86-64 discrete Ampere. researcher, developer.
- Stale or wrong claims:
  1. "Existing Implementations ... ARM64 (Jetson) | `kernel/arch/arm64/nvidia_gsp_platform_stub.c` | Linker stub only — full implementation needed" @ :220-224. Truth: kernel/arch/arm64/nvidia_gsp_platform.c exists (referenced by host-tools/gsp-harness/test_nvidia_gsp_platform.c, 15 tests). The doc itself says @ :428 "`kernel/arch/arm64/nvidia_gsp_platform.c` implements it correctly for GA10B". Self-contradiction. **M**
  2. "Full GPU compute on Jetson requires an nvgpu-style bringup sibling to the GSP-RM code — a separate project." @ :430. Truth: done (#1088, kernel/gpu/nvidia/ga10b_cold.c). **M**
  3. "**GSP is mandatory on Ampere (GA10x) and later.** ... future Jetson bare-metal all drive the same shared core" @ :20-22. True for discrete GA10x; wrong for GA10B, as the doc's own §"Why This Matters for Jetson" @ :399-433 explains. The summary should say "discrete". **L**
  4. "reads cleanly from SLM-OS after the handoff" @ :433. Kexec wording; now UEFI-direct. **L**
  5. The Phase E status banner (2026-04-16) @ :5-14 is still the latest status. #185 is still OPEN, so it is not wrong, but it is dated and claims "Code-shipped portions transfer cleanly to Jetson", which GA10B did not use. **L**
- Missing topics: none essential for a research doc.
- Overlap with: x86-64-gpu-inference-status.md (§2/§4 cover the same blocker and the Jetson recommendation).
- Numbers stated: firmware sizes 38 MB/20/60/40 KB @ :62-65; 865/1024 locked offsets (via banner/x86 doc); 3/3 FWSEC runs. Research facts; partial provenance (test-pc, April 2026).
- Contradictions where code may be wrong: none.
- Verdict: **keep, edit (S, under 1 h)**. Fix the implementations table, the Jetson conclusion and the "discrete" qualifier. Audience: researcher/historical for x86.

---

##### docs/x86-64-gpu-inference-status.md (1194 lines, last touched 2026-11-04, 60698898 Retire the Capstone milestone from planning (#1102); header "Last updated: 2026-04-18")
- Purpose / audience: "single-page authoritative" live handoff for x86-64 RTX 3050 GSP bring-up (blocked on #185), including the x86 kexec research harness. researcher, developer.
- Stale or wrong claims:
  1. §0 "For downstream work, Jetson is the strongest next target ... remaining work is ~1–3 weeks of ARM64 platform shim + GA10B firmware sourcing" @ :54-58, and §4.1 "Option A — Jetson Orin Nano (GA10B) port — RECOMMENDED ... What needs to be written: 1. `kernel/arch/arm64/nvidia_gsp_platform.c` ... 2. GA10B firmware sourcing ... FWSEC ... 3. GA10B sig-index ... 4. Retire the stub" @ :417-470. Truth: Jetson GPU compute shipped by a different route (nvgpu-style cold bring-up, not GSP-RM; nvidia-gsp.md:284; ga10b_cold.c), and nvidia_gsp_platform.c exists. The recommendation is resolved and obsolete. **M**
  2. §1.3 "`kernel/arch/arm64/nvidia_gsp_platform_stub.c` | 19 | Jetson linker stub ...; ARM64 platform ops to be written" @ :107. Truth: kernel/arch/arm64/nvidia_gsp_platform.c exists. **L**
  3. §1.4 test counts "Total 125" @ :122 and "123 host tests" @ :1113. Current function counts are about 151 across the same five suites (bringup 41, falcon 43, nvfw 14, vbios 31, rpc 22). The doc's two figures disagree with each other and with the fact sheet's 117. **L**
  4. The "Companion docs" list points to Jetson state in archived docs/archive/investigations/jetson-nvidia-support.md and jetson-el2-bringup.md @ :11. Jetson state is now docs/jetson-boot.md / deploy/jetson-uefi-direct.md. **L**
- Missing topics: a one-line current-state header (still blocked on #185 as of 2026-12; the kexec harness is lab-only until #185 per CLAUDE.md and ADR 0018).
- Overlap with: nvidia-gsp.md (blocker, GSP sequence); fact-sheets/gpu-inference.md x86 column.
- Numbers stated: 3/3 FWSEC runs, 865/1024 locked offsets, BSI DEVINIT 300 ms, test counts. Partial (test-pc, April 2026, no sha). The `make kexec-verify` "29-check" figure is cited by CLAUDE.md; targets exist (Makefile:662-838).
- Contradictions where code may be wrong: none.
- Verdict: **rewrite (M, about 2 h)**. Keep §1/§2/§5/§6 as the x86 reference; replace §0/§4.1 with "Jetson done by another path"; move the session diary (§3, §4.2.k-m, §7) to docs/archive/.

---

#### Model-performance numbers in docs/ (excluding docs/archive)

`grep -rn 'tok/s' docs --include=*.md` (archive excluded) returns 43 lines across 11 files. Each measured Qwen figure is listed below with its provenance. No doc measures any model other than Qwen2.5-1.5B Q4_K_M, apart from the tiny golden fixture (logit errors only). SmolLM2-135M is mentioned only as a sizing example (gpu-weights-pool.md:311). **No doc measures Ollama** (grep `ollama` finds 0 hits). **No doc measures TTFT at more than one context length**: every TTFT is on the 63-64-token prompts p1-p3 (bench/475/prompts). **Long-context decode** appears once, at slm-gpu-program.md:75-77 (1900-token generation at `--ctx 2048`: 51.8 tok/s vs 37.8 on main; positions about 1980-2040: 50.5 vs 29.5). Its provenance is partial (board and clocks only; no sha, date or prompt named). The GQA harness table (slm-gpu-program.md:63-71) gives per-layer attention µs at KV 64-4096 on JetPack, not end-to-end decode.

| # | Figure | Where | Board | Clocks | Image / sha | Date | Method / prompts / ctx | Path | Provenance | Invalidated by |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | llama.cpp CUDA decode 43.0 tok/s, prefill 63 tok 74 ms (MAXN_SUPER); 39.1 / 135 ms (25W) | ADR 0001:11-14 | jetson-nano-2 (JetPack) | 1020/3199; 918(~907)/3199 | llama.cpp ca89968a, CUDA 12.6 | not stated (results tgz bench/475/llama-results-ca89968a.tgz) | `-ngl 99 -t 4 -c 4096 -b 64 --temp 0`, p1-p3, median, run-llama.sh | Linux | complete except date | – |
| 2 | llama.cpp first-run JIT 1.16 tok/s, 57 s | ADR 0001:25 | same | – | ca89968a | – | first run | Linux | partial | – |
| 3 | SLM-OS 49.51-49.53 tok/s, prefill 72.4-72.7 ms, TTFT 75 ms | ADR 0003:34; slm-gpu-program.md:117-127 | jetson-nano-2 cold UEFI-direct | 1020/3199 | kernels 78105b51 (2026-11-07), CUDA 12.0 | 2026-11-07 (from git) | p1-p3 × 3, `--raw --max 256`, greedy, ctx default 2048 | GPU program | near complete (image sha missing) | #1167 / PR #1178 (GQA HMMA) |
| 4 | 49.42-49.44 tok/s, prefill 88.5 ms, TTFT 91-92 ms | slm-gpu-program.md:131-133 | same | same | 97d69f43 | 2026-11-07 | same | GPU program | partial | superseded by #3 |
| 5 | 49.4-49.5 tok/s, TTFT 78 ms; 49.8 tok/s / 49.4 GB/s = 48.31 %; 48.9 GB/s = 47.78 % | ADR 0005:26 | jetson-nano-2 UEFI-direct | 1020/3199 | 9697466a; 6c0735b7 | 2026-11-07 | `slm stats --gpu`, 256-token greedy | GPU program | partial (prompt not named) | #1167 |
| 6 | Profile on/off: 49.444/49.440/49.440 vs 49.402/49.396/49.409; 49.394 with reader | slm-integration.md:476-490 | jetson-nano-2 cold UEFI | 1020/3199 | not stated | 2026-11-07 | p1 `--raw --max 256` greedy | GPU program | partial (no sha) | #1167 |
| 7 | 53.0 tok/s, prefill 67.8 ms, TTFT 70 ms; long ctx 51.8 vs 37.8; 50.5 vs 29.5 | slm-gpu-program.md:73-78 | jetson-nano-2 UEFI | 1020/3199 | PR #1178 (d2bc4a46, 2026-11-08) | not stated | p1-p3; 1900-token gen at `--ctx 2048` | GPU program | partial | current-ish |
| 8 | Qwen 53.685-53.802 tok/s ("K4 production rows") | ADR 0018:453-454 | not restated here | not restated | not restated (Phase 3 entry #1352, 84aeed15) | ~2026-12-03/04 | not restated | GPU program | partial in docs/ (details in docs/archive/structural/, not audited) | **latest figure** |
| 9 | Recovery: 49.507 tok/s, TTFT 75 after 25 recoveries; gate boot 49.416-49.528, TTFT 75-76, prefill 72.4-73.1 | slm-gpu-program.md:175-176; ADR 0006:34 | jetson-nano-2 | not restated | 1c392ce5 (gate) | 2026-11-08 | p1 256 greedy; p1-p3 × 3 | GPU program | partial | #1167 |
| 10 | Under race: 48.92 tok/s | slm-gpu-program.md:161 | jetson-nano-2 | – | – | – | p1 + `nvgpu cold race 2000` | GPU program | partial | #1167 |
| 11 | q8_1 emulation cost 47.8 vs 49.4 tok/s | slm-gpu-program.md:261 | – | – | – | – | – | GPU program | none | #1167 |
| 12 | Default sampler: decode 40.4-42.8 tok/s, 30 runs | ADR 0004:27 | jetson-nano-2 cold UEFI | not stated | 7745382b (= c69438a2 tree) | 2026-11-08 | 10 prompts × 3 seeds, chat template, 256 cap, top-k 40/top-p 0.9/T 0.7 | GPU program | near complete (clocks missing) | #1167 |
| 13 | C3K native harness: decode 22.47 ms = 44.5 tok/s (44.2 with readback), prefill 63 tok 71.4 ms | slm-gpu-program.md:186-187 | Jetson JetPack | MAXN_SUPER 1020 | not stated | not stated | CUDA 12.6 graph of 479 ops, random 63-token prompt | native CUDA | partial | – |
| 14 | CPU path: TTFT 155.8 s, 0.400 tok/s (EMC 3199); 165.6 s / 0.384 tok/s (EMC 204) | deploy/jetson-uefi-direct.md:345-350 | not stated (Jetson) | EMC stated, CPU clock not | not stated | not stated | p1, greedy, `--gpu cpu`, 256 tokens, single-threaded | CPU | partial (no board, sha, date, CPU NDIV) | possibly predates #1053 NDIV sync (unverified) |
| 15 | CPU fallback "about 0.4 tok/s" | ADR 0006:5 | – | – | – | – | – | CPU | none | – |
| 16 | Design estimates: 25-35 / 10-14 / 45-60 / 8-12 tok/s; ~100 tok/s ceiling | slm-integration.md:29, :418-432 | – | – | – | – | – | estimate | none (not measurements) | measured #8, #14 |
| 17 | Example `decode=27.400 tok/s`, `ttft=312 ms` | slm-integration.md:305 | – | – | – | – | illustrative | – | none | – |
| 18 | slm-runner example `ttft_ms=42 decode_ms=180` (8 tok); `ttft_ms=3100 decode_ms=52000` (21 tok) | tutorials/slm-component.md:67, :183 | unstated | – | – | – | example output | – | none (out of my area; listed for completeness) | – |
| 19 | Tutorial templates `ttft=<ms> decode=<rate>` | tutorials/slm-prompt.md:58-64; slm-models.md:207 | – | – | – | – | format only | – | n/a | – |

Prefill throughput in GFLOP: ADR 0005:26 "about 197 GFLOP in 73 ms, about 2.7 TFLOPS" (pre-#1167). Board power: ADR 0001:33 "about 17.4 W (VDD_IN)" during the llama.cpp MAXN run. No SLM-OS power figure exists (`slm stats --power` prints n/a; slm-integration.md:462).

#### Unverified suspicions (no hard evidence collected)
- admin-telemetry-suite.md:229 says "`heuristic` (the default policy)". With AI_SCHED=ON (the default on Pi 5 and Jetson) the boot default policy may be an AI one. Not checked.
- deploy/jetson-uefi-direct.md:345-350 CPU-path numbers (0.400 tok/s) may predate the #1053 cluster-frequency sync or later NEON work; the date is not given.
- gpu-compute.md select_backend thresholds (4096/8192) not compared with runtime/src/inference/gpu.rs:116.
- fact-sheets/gpu-inference.md "17 GA10B blobs" vs 18 `.incbin` lines in nvidia_ga10b_firmware.S. One may be non-firmware.

#### Area summary
- Counts by verdict (11 docs): keep with edits 4 (slm-gpu-program, gpu-policy-models, gpu-weights-pool, nvidia-gsp); rewrite 5 (fact-sheets/gpu-inference, slm-integration, admin-telemetry-suite, gpu.md, x86-64-gpu-inference-status); merge 1 (gpu-compute.md → gpu.md); archive 1 (gpu-per-op-dispatch.md; the owner decides, alternative rewrite S). Deferred: none (no in-flight docs in this area; admin-telemetry item 7 touches #1365 preemption wording).
- 5 most harmful stale claims:
  1. Headline Qwen decode "49.5 tok/s vs llama.cpp 43.0" (ADR 0003:34, ADR 0005:26, slm-gpu-program.md:117-127, slm-integration.md:479-484) is the pre-#1167 figure. The current figure is about 53.7 tok/s (ADR 0018:454) and is in no doc with full provenance.
  2. fact-sheets/gpu-inference.md:35 and slm-integration.md:74/:77/:640 say the full Qwen forward chain (RoPE/SwiGLU/LM head) is not on the GPU. The GPU program runs all of it (gpu_program.rs:637-708; ADR 0003:25).
  3. docs/gpu.md:46-49 and :232-242 and gpu-compute.md:238-246 say bare-metal GPU compute needs GSP firmware / Linux / TensorRT and that Jetson inference is CPU-only. Contradicted by #1088 and the code in kernel/gpu/nvidia/ga10b_cold.c.
  4. slm-integration.md:274 documents a `slm bench` verb that does not exist (kernel/src/slm_shell.c:2149-2195). A benchmark campaign would plan around it.
  5. docs/gpu.md:229 states 68 GB/s memory bandwidth. The Super board at EMC 3199 is 102.37 GB/s (ADR 0005:5). The CPU-path design estimate "8-12 tok/s" (slm-integration.md:432) is 20-30x the measured 0.400 tok/s.
- Numbers target docs should state that no doc provides with complete provenance (gaps for the benchmark campaign):
  1. Current (post-#1167, post-ADR 0018) Qwen2.5-1.5B decode tok/s, TTFT and prefill ms on p1-p3. This needs image sha, board, CPU NDIV, GPC and EMC clocks, date, `--ctx`, and method in one place. The only current figure (ADR 0018:454) carries no clocks, prompt or method in docs/.
  2. llama.cpp CUDA re-run at the same build date (ADR 0001's ca89968a run is undated), and any **Ollama** baseline (none exists).
  3. TTFT against prompt length (for example 64 / 256 / 512 / 1024 / 2048 tokens). Nothing exists; all TTFTs are on 63-64-token prompts.
  4. Decode tok/s against context position (long-context decode), with provenance. One partial data point (slm-gpu-program.md:75-77).
  5. CPU-path decode and TTFT with board, CPU NDIV (after #1053), sha and date (deploy guide figure lacks them).
  6. Decode DRAM-bandwidth fraction after #1167 (ADR 0005's 47.8-48.1 % is pre-#1167).
  7. UEFI-direct eviction GPU dispatch cost (only the kexec 0.25 ms exists; #1358).
  8. Board power or energy per token for SLM-OS (none; only llama.cpp's 17.4 W in ADR 0001).
  9. Any second model (SmolLM, Qwen2.5-0.5B, Llama-3.2-1B). None is measured anywhere in docs/.

### Area B2b: models and SLM runtime

Auditor B2b. Repo HEAD a0f8ef54 (2026-12-06). Read-only audit; every stale claim below cites doc:line and code:line (or ADR / commit).
Paths are repo-relative to the worktree.

Method: read each doc in full; grepped every named function, struct, constant, shell verb, script, flag and path against
`runtime/src`, `kernel/include/slm_ffi.h`, `kernel/src/*.c`, `scripts/`, `models/`. MNIST facts computed from
`models/test/mnist.onnx` with the `onnx` Python package (12 nodes: Conv, Add, Relu, MaxPool, Conv, Add, Relu, MaxPool,
Reshape, Reshape, MatMul, Add; 8 initializers; 5,998 elements; 23,992 bytes as fp32 — no Softmax node).

API sampling counts: api/inference.md 31 names checked (functions, struct fields, enum variants, constants);
api/model-loader.md 27 checked; api/runtime.md 46 FFI functions checked (all 46 exist by name; signature/semantic drift
listed below).

---

##### docs/api/inference.md (655 lines, last touched 2026-04-27, 05d7989d inference: mark run_inference `pub unsafe fn`)
- Purpose / audience: reference for the ONNX inference engine FFI and Rust internals. developer.
- Stale or wrong claims:
  1. "MatMul, Gemm | > 4096 elements | GPU" / "Conv | > 8192 elements | GPU" @ inference.md:552-553 → thresholds are `>= 256` for both @ runtime/src/inference/gpu.rs:126-127. Severity M.
  2. `GpuError` lists four variants @ inference.md:575-580 → a fifth `DispatchFailed(i32)` exists @ gpu.rs:139. L.
  3. `Tensor` struct has three fields, "~44 bytes" @ inference.md:303-310 → also `elem_type: TensorElemType` and `quant: QuantParams` @ runtime/src/inference/tensor.rs:37-38; constructors `new_fp16`/`new_int8` @ tensor.rs:80,93 not listed. M.
  4. Add broadcasting table "General | a.len % b.len == 0 | b repeated cyclically" @ inference.md:391 → removed by #1086; non-broadcastable shapes are rejected and general broadcast is by shape @ runtime/src/inference/ops.rs:640-653 (doc comment: "the old fallback repeated b by flat index ... made the CPU MNIST path wrong (#1086)"). M (describes the bug as the behavior).
  5. conv2d "engine infers kernel size from the weight tensor shape and uses default parameters (stride=1, pad=0) matching MNIST-12" @ inference.md:444-446; maxpool "Default parameters (kernel=2x2, stride=2)" @ :463 → attributes are now parsed and honoured (`NodeAttrs` @ runtime/src/loader/graph.rs:246; GraphNode.attrs @ graph.rs:305); onnx-support.md:43-60 documents this. M.
  6. GPU section: "stub dispatch ... When GSP firmware loading is implemented" @ inference.md:487-488, 567-570; `DetectedNoCompute // ... (Jetson without GSP)` @ :495 → GA10B compute works (cold bring-up #1088), and the engine has a whole-graph MNIST GPU fastpath `run_mnist_gpu_fastpath` @ gpu.rs:171 that the doc never mentions; only per-op matmul is a stub. (The gpu.rs module comment @ gpu.rs:7-11 is itself stale in the same way.) H for a reader asking "does inference use the GPU".
  7. Example output "SLM-OS> model gpu ... Driver: stub ... No GPU detected" @ inference.md:646-650 and prompt `SLM-OS>` throughout → prompt is `slmos>` (kernel/src/shell_fs.c:1010; scripts/tools/slm-put.py default prompt "slmos> "). L.
  8. "Shell Commands" table lists 4 verbs and `model infer <index>` @ inference.md:613-618 → `model` has load/list/info/unload/pin/unpin/preload/preload-status/infer/infer-file/use-gpu/bench/stats/pools/gpu/engines/swap/profile @ kernel/src/help.c:718-745, kernel/src/shell_sys.c:4572-4720; names as well as indices accepted. L.
- Missing topics: batched inference `run_inference_batched` @ engine.rs:1295 and the batching FFI `rust_infer_batch_set_mode/_get_mode/_set_config/_status`, `rust_infer_stress_run`, `rust_batch_inference_test` @ kernel/include/slm_ffi.h:856-931; per-op profiler `rust_infer_profile_enable/_reset/_snapshot` @ slm_ffi.h:1054-1067; `model use-gpu` master/per-model GPU gating (help.c:740-745); transformer ops `layer_norm`, `rms_norm`, `gelu` @ ops.rs:1420,1491,1542, `quantize_fp32_to_int8` @ ops.rs:189, `ops_transformer.rs`, `quant.rs`, `gpu_slm.rs` (not listed in "Source files").
- Overlap with: api/runtime.md "Inference Engine" (duplicate FFI list), docs/ffi.md, onnx-support.md "Inference Engine".
- Numbers stated: `model bench` example Min 1.23 / Avg 1.45 / Max 2.01 ms, 100/100 @ :630-644 — provenance none (illustrative, no platform); `model infer` example probabilities @ :624-628 — none. 784-element / 64-element buffers @ :69-71 — correct (CLAUDE.md runtime note; lib.rs).
- Contradictions where code may be wrong: none (doc thresholds are older, code comment explains change).
- Verdict: rewrite (M) — core engine signatures are still right (run_inference, EngineError, BumpAllocator, InferenceEngine fields all match engine.rs:409-450, workspace.rs:33-100), but GPU, broadcasting, conv attributes and the FFI inventory are a year old.

##### docs/api/model-loader.md (479 lines, last touched 2026-04-08, ee2ed9ee Implement Phase 5 M7: Documentation and polish)
- Purpose / audience: ONNX loader + registry API reference. developer.
- Stale or wrong claims:
  1. `RustModelInfo` ends `uint32_t _reserved;` @ model-loader.md:161 → real struct has `uint8_t pinned; uint8_t _pad2[3]; uint32_t use_count; uint32_t last_used_ms;` @ kernel/include/slm_ffi.h:628-631 and runtime/src/loader/registry.rs:96-99. H for anyone writing C against the struct (layout differs).
  2. `GraphNode` has no `attrs` @ model-loader.md:362-370 → `pub attrs: NodeAttrs` @ graph.rs:305. M.
  3. "All variants except Unknown are considered supported for inference (OpType::is_supported() returns true)" @ :340-341 → is_supported is true (graph.rs:100-101) but the engine returns `UnsupportedOp` for LayerNorm, Transpose, Gather, Concat (engine.rs:742-771, `_ => Err(EngineError::UnsupportedOp)`). M.
  4. Error-code / LoadError list (4 variants; "ModelTooLarge -- No free registry slots") @ :434-438 → LoadError has AllocFailed, AllocStaleHandle, AllocInvalidHandle, AllocInternal, InvalidFormat, ModelTooLarge, CorruptedData, InvalidIndex, SwapNotSupported, ... @ runtime/src/loader/error.rs:7-32; a full registry evicts the LRU unpinned model and ModelTooLarge means all slots pinned @ registry.rs:486-522. M.
  5. "Marks all 8 registry slots as empty" / load "Store the model in the first available registry slot" @ :28, :46 → load evicts LRU when full (registry.rs:486-501). M.
  6. Example `model load /mnt/files/mnist.onnx` → `nodes=12 params=26506 weights=102KB` @ :456-471 → no code writes `/mnt/files/mnist.onnx` (grep of kernel/src, CMakeLists.txt, scripts finds none; only `/mnt/files/digits/*` via kernel/src/mnist_digit_init.c:90 and only with ENABLE_MNIST_DIGITS_EMBED); the built-in path is `model load mnist` @ kernel/src/shell_sys.c:3998 / runtime/src/lib.rs:4821-4823. Params are 5,998 and weights ~24 KB (computed from models/test/mnist.onnx). H (headline example fails on a stock boot, numbers wrong).
  7. FFI list stops at 7 functions @ :21-141 → also `rust_model_load_builtin_mnist`, `rust_model_pin/_unpin`, `rust_model_share_weights`, `rust_model_swap`, `rust_model_set_gpu_dispatch`, `rust_model_expected_input_floats`, `rust_model_swap_test` @ slm_ffi.h:644-821. M.
  8. Rust internal list omits `swap_model`, `touch_model`, `pin_model`, `unpin_model`, `set_gpu_dispatch_enabled`, `expected_input_floats`, `share_weights`, `WeightLease` @ registry.rs:565-871; `BackendKind` @ registry.rs:22. L.
- Missing topics: hot-swap (`model swap`, `rust_model_swap`); LRU + pinning; per-model GPU dispatch flag; the GGUF registry (`runtime/src/slm/registry.rs`, `rust_slm_load`) which is a separate parallel registry; `model preload` (help.c:729-730).
- Overlap with: model-memory.md "Model Loader (Phase 5)" (same FFI table and the same stale RustModelInfo), api/runtime.md "Model Loader", onnx-support.md.
- Numbers stated: MAX_MODELS 8, MODEL_NAME_LEN 32, MAX_GRAPH_NODES 12, MAX_NODE_INPUTS 4, MAX_NODE_OUTPUTS 2, MAX_GRAPH_IO 4, MAX_WEIGHT_ENTRIES 16, TENSOR_NAME_LEN 40, MAX_DIMS 8 @ :412-420 — all match registry.rs:15,76 and graph.rs:8-23,371 (complete, code-derived). Workspace "25% of weight size, minimum 64 KB" @ :45 — matches registry.rs:424. MNIST "26506 params, 102KB weights, 64KB workspace" @ :457-468 — wrong (see 6); provenance none.
- Contradictions where code may be wrong: see model-memory.md item C1 (ONNX weight copy can overrun the single 2 MB block).
- Verdict: rewrite (M) — merge with api/inference.md into one ONNX engine reference.

##### docs/api/runtime.md (384 lines, last touched 2026-05-05, 218f0576 M0.2 review: drive test pool consts from config + doc drift)
- Purpose / audience: index of every Rust `extern "C"` entry point. developer.
- Stale or wrong claims:
  1. Pool sizes "Jetson 2048/256" @ runtime.md:50 → Jetson is 1024/256 @ kernel/include/config.h:140-142 (capped at 1024 by _Static_assert @ config.h:169-170, #578). H (wrong number for headline platform).
  2. `component_type`: "0=ModelLoader, 1=InferenceEngine, 2=Preprocessor, 3=Custom" @ :233 → 0=Service, 1=Driver, 2=Application; 3 is rejected @ runtime/src/component/mod.rs:111,129-134 and component/state.rs:67-76. M.
  3. Component states "0=Loaded, 1=Initializing, 2=Ready, 3=Running, 4=Error, 5=Unloading" @ :258 → 0 Loaded, 1 Initializing, 2 Running, 3 Suspended, 4 Updating, 5 Terminating, 6 Unloaded @ component/state.rs:12-34. M.
  4. Message router "exchange 64-byte messages" @ :269, "Publish a 64-byte message" @ :284, `topic_out` "(32 bytes)" @ :298 → MAX_MSG_LEN 512 and TOPIC_NAME_LEN 16 @ runtime/src/msg_router.rs:24-25 (C side MSG_ROUTER_MAX_PAYLOAD 511 @ kernel/include/slm_runner.h:22). M.
  5. `msg_router_receive(component_idx, topic_out, data_out) -> i32` "Returns 1 if a message was received" @ :294-298 → signature is `(component_idx: i32, topic_out: *mut u8) -> *const u8`, returns data pointer or NULL @ msg_router.rs:1281-1285. M.
  6. `msg_router_get_subscriptions(component_idx, topic_names: *mut [u8; 32], max_topics: u32, count_out: *mut u32) -> i32` @ :311-313 → `(component_idx: i32, topic_names: *mut [u8; TOPIC_NAME_LEN], count_out: *mut i32, max_topics: i32)` returning `()` (argument order swapped) @ msg_router.rs:1477-1482. M.
  7. "the former C file kernel/src/msg_router.c was removed in commit 8c53ada" @ :269 — historical, fine; but publish semantics omit the ack-wait and flow-control behavior (runtime/CLAUDE.md §"Single-slot mailbox flow control"). L.
  8. Inference "Supports MatMul, Add, Relu, Softmax, Conv, MaxPool, Reshape, and Flatten" @ :165 → also Gemm (engine.rs:761) and no-op Shape/Constant/Cast/Unsqueeze (engine.rs:766). L.
- Missing topics (all exported, none documented in any api/ doc): the whole SLM FFI — 53 `rust_slm_*` declarations in kernel/include/slm_ffi.h (rust_slm_load, rust_slm_session_open/_configure/_close/_reset, rust_slm_prompt/_ex, rust_slm_stop, rust_slm_stats, rust_slm_telemetry, rust_slm_session_gpu_info, rust_slm_gpu_golden, rust_slm_fixture_check, ...); `msg_router_publish_nowait` @ msg_router.rs:1254, `msg_router_publish_reliable` @ :1179, `msg_router_max_payload` @ :1157, `msg_router_flow_control_*` @ :1595; batching, profiler, hot-swap FFI (see above); eviction-policy and scheduler-model FFI (runtime/src/mm/eviction, runtime/src/sched).
- Overlap with: api/inference.md, api/model-loader.md, model-memory.md, docs/ffi.md, tutorials/component.md.
- Numbers stated: `rust_init` returns 42 @ :17 — correct (lib.rs:443-454). Pool sizes @ :50 — Pi 5 512/256 and QEMU/x86 256/128 correct (config.h:143-148), Jetson wrong.
- Contradictions where code may be wrong: none.
- Verdict: rewrite (L) — needs an SLM section and fixed component/msg_router signatures; consider generating the function list from slm_ffi.h.

##### docs/model-memory.md (348 lines, last touched 2026-11-06, fe44eff3 Remove the unused ModelLoader skeleton; keep LoadError in loader/ (#1155))
- Purpose / audience: design of the two-pool 2 MB-block model allocator, plus a Phase-5 loader appendix. developer / historical.
- Stale or wrong claims:
  1. Initialization "Calculate total pages needed: (weight_mb + workspace_mb) * 512; Call slm_alloc_pages() to get contiguous physical memory; Initialize workspace pool after weight pool" @ model-memory.md:221-224 → two separate PMM allocations of `mb * 256` pages each @ runtime/src/mm/model_mem.rs:722-735; `model_mem_init` returns `Result<(), AllocError>` not `InitError` @ model_mem.rs:704 vs doc :217. M.
  2. `AllocError` has 5 variants @ :233-239 → also `PmmFailed`, `Oversized` @ model_mem.rs:57-64. L.
  3. `MemoryPool` / `BlockMeta` structs @ :104-130 → pool has `peak_usage`, `evictions_total`, `base_addr: usize`, `blocks: [BlockSlot; MAX_BLOCKS_PER_POOL]` @ model_mem.rs:220-230; per-slot eviction tracking fields. L.
  4. `PoolStats` 5 fields @ :175-181 → also `evictions_total: u64` @ model_mem.rs:547. L.
  5. Inference engine "Static 10KB workspace buffer ... fixed-size 10KB buffer for intermediate tensors" @ :328 → engine's BumpAllocator is built over the model's workspace-pool block (`registry::get_workspace` → `mm::get_ptr/get_size` → `BumpAllocator::new`) @ runtime/src/inference/engine.rs:527-538. M.
  6. `RustModelInfo` with `_reserved` @ :303-316 → see model-loader item 1 (slm_ffi.h:618-632). H (duplicate of wrong struct).
  7. "Future Extensions: LRU eviction ... Hot-swap ... FP16/INT8 quantized weight support" @ :342-344 → all three shipped: LRU @ registry.rs:486-501, hot-swap `swap_model` @ registry.rs:565, FP16→FP32 at load @ registry.rs:345-416, INT8 tensors @ tensor.rs:93. M.
  8. `ParsedOnnx` "Constants ... max 16 nodes, max 16 initializers, 24-char names", "32KB kernel task stack" @ :320 → NAME_LEN is 40 @ runtime/src/loader/onnx_parser.rs:93 (the parser comment @ onnx_parser.rs:73 still says "16KB stack"; stack size itself not verified). L.
  9. Status "Complete (December 2025)" and "Phase 3, Milestone 1" header @ :3-5 — historical framing. L.
- Missing topics: the eviction-policy subsystem that now lives on top of the pools (`runtime/src/mm/eviction/` — lru, lfu, arc, cacheus, mlp, xgboost, slm_heuristic; `alloc_with_eviction` @ model_mem.rs:860); `weight_cache.rs`; that GGUF/SLM weights bypass the pools and come straight from the PMM (runtime/src/slm/registry.rs:109-110, 561-566) or are borrowed from UEFI-delivered pages (ADR 0002); Rust heap holds the KV cache (`RUST_HEAP_MB` @ config.h:208-212).
- Overlap with: fact-sheets/memory.md, api/runtime.md "Model Memory", api/model-loader.md (Phase-5 appendix duplicates it), onnx-support.md.
- Numbers stated: pool table Jetson 1024/256, Pi 5 512/256, QEMU/x86 256/128 MB @ :52-54 — correct, code-derived (complete). "2 MB block", "max 8 models" — correct.
- Contradictions where the code may be wrong:
  - C1 (possible memory-safety bug, file an issue): the doc's API says `alloc_weights(size)` allocates "model memory from the weight pool" sized for the model (@ :139-141, and :194 "size_blocks ... Contiguous blocks"), and the loader steps say weights are copied into it. The code ignores `size` and always returns ONE 2 MB block (`pub fn alloc_weights(_size: usize)` → `alloc_with_eviction(POOL_WEIGHT)` @ model_mem.rs:841-842; `size_blocks = 1` @ model_mem.rs:278; `get_size` = size_blocks × 2 MB @ :389). `prepare_onnx_payload` then copies every initializer into that block, bounds-checking only against `total_weight_size` (the requested size), not the 2 MB block @ runtime/src/loader/registry.rs:280-286, 388-393. An ONNX file whose expanded weights exceed 2 MB would write past its block into the neighbouring pool block. The SLM registry comment acknowledges the single-block limit ("`mm::alloc_weights` is single-block-only (fixed 2 MB) and would silently truncate any real-sized GGUF" @ runtime/src/slm/registry.rs:563-564) but the ONNX path has no guard. Either the code needs a `total_weight_size > BLOCK_SIZE → ModelTooLarge` check (or multi-block allocation), or the docs must state a 2 MB ONNX weight cap. Not reproduced; read from code only.
- Verdict: rewrite (M) — split: keep the allocator design (updated structs, eviction hook), drop the Phase-5 loader appendix (it duplicates api/model-loader.md).

##### docs/onnx-support.md (205 lines, last touched 2026-11-03, 86e1bc41 CPU ONNX engine: honour Conv/MaxPool attributes and broadcast Add by shape (#1086) (#1099))
- Purpose / audience: what ONNX subset loads and runs. developer.
- Stale or wrong claims:
  1. Limits "Maximum graph nodes | 16 (parse), 32 (graph)" @ onnx-support.md:136 → graph cap is 12 (`MAX_GRAPH_NODES = 12` @ runtime/src/loader/graph.rs:8); parse cap 16 @ onnx_parser.rs:77. M (graph value 32 is wrong, and effective limit is 12).
  2. "Name length | 24 bytes (parse), 32 bytes (graph)" @ :141 and "fixed-size TensorName buffers (32 bytes)" @ :127 → both 40 (onnx_parser.rs:93, graph.rs:20). L.
  3. Data types "FLOAT16 ... Defined, not yet used for inference" @ :90 → FP16 initializers are converted to FP32 at load @ runtime/src/loader/registry.rs:345-416; INT8 tensors exist @ tensor.rs:93. Also "Weight tensors are loaded as raw bytes regardless of declared type" @ :95 → FP16 converted, INT64 shape data decoded from varints @ registry.rs:320-341. M.
  4. Test model "Graph: 12 operator nodes (Reshape, MatMul, Add, Relu, Softmax)" @ :158 → nodes are Conv, Add, Relu, MaxPool ×2, Reshape ×2, MatMul, Add (models/test/mnist.onnx); and line 187 says "Conv, MaxPool, Reshape, MatMul, Add, Relu, and Softmax" → there is no Softmax node. Internal contradiction. M.
  5. "Weights: ... ~26KB total weight data; Parameters: ~26,000" @ :159-160 → 23,992 bytes / 5,998 elements (26 KB is the file size, 26,143 bytes). M.
  6. "The model file is stored in VFS at /mnt/files/mnist.onnx" @ :162-166 → nothing writes it (see model-loader item 6); built-in `model load mnist` @ shell_sys.c:3998, embedded via `include_bytes!("../../models/test/mnist.onnx")` @ runtime/src/lib.rs:4822. H (first command in the doc fails).
  7. "16KB kernel task stack" @ :148 vs "32KB kernel task stack" @ :11 — internal contradiction; neither verified against code. L.
  8. "Intermediate tensors are allocated from a static workspace buffer" @ :185 → per-model workspace-pool block (engine.rs:527-538). L.
  9. "An Unknown operator does not prevent loading but would block inference once the execution engine is implemented" @ :80 → engine exists; Unknown and LayerNorm/Transpose/Gather/Concat return UnsupportedOp (engine.rs:771). L.
  10. Future Work "GGUF format -- ... loading is not [implemented]" and "SIMD optimization -- Use NEON/SSE intrinsics" @ :200-201 → GGUF loader is `runtime/src/slm/gguf.rs` + `rust_slm_load`; NEON SIMD in ops.rs (CLAUDE.md runtime §SIMD). M.
  11. "See docs/ffi.md for the inference FFI functions" @ :191 — fine (file exists).
- Missing topics: GPU MNIST fastpath on Jetson (`model use-gpu`, `gpu use inference`, gpu.rs:171); `model infer-file` with digit fixtures; Hailo path (ADR 0017) if it applies to ONNX models.
- Overlap with: tutorials/models.md (operator + limits tables duplicated nearly verbatim), api/model-loader.md, model-memory.md appendix.
- Numbers stated: "every logit within 5e-3 of onnxruntime 1.24", "GPU ... about 1e-3" @ :189 — test-derived; the 5e-3 test exists (runtime/src/inference/engine.rs:1405, runtime/src/lib.rs:9514); the 1e-3 GPU figure has no cited test/board/date — partial. "~26KB file" — correct (26,143 B).
- Contradictions where code may be wrong: none beyond model-memory C1.
- Verdict: rewrite (S-M) — keep as the canonical ONNX page; fold tutorials/models.md's reference tables into it.

##### docs/tutorials/models.md (296 lines, last touched 2026-04-27, 18b75d33 Doc sweep + buf-variant success-path test for PR #501)
- Purpose / audience: walkthrough for loading and running an ONNX model. developer / new-reader.
- Stale or wrong claims:
  1. "The MNIST test model is available at /mnt/files/mnist.onnx" / `model load /mnt/files/mnist.onnx` @ models.md:85, 94 → not written by any code (see above); use `model load mnist` (shell_sys.c:3998). H (step 2 of the tutorial fails). Note: kernel/src/component_runtime.c:391,402 prints the same stale path.
  2. Operator notes "Conv ... default stride=1, pad=0", "MaxPool ... Default kernel=2x2, stride=2" @ :37-38 → attributes honoured since #1086 (onnx-support.md:43-60; graph.rs:246). M.
  3. Size table "16 (parse) / 32 (graph)" nodes and "24 bytes (parse) / 32 bytes (graph)" names @ :60, :65 → 12 graph nodes, 40-byte names (graph.rs:8,20; onnx_parser.rs:93). M.
  4. MNIST reference "Graph nodes 12 (Conv, MaxPool, Reshape, MatMul, Add, Relu, Softmax)", "Weight data ~26 KB", "Parameters ~26,000" @ :226-229, and the operator-flow diagram with two FC layers + Relu + Softmax @ :235-252 → the model has one MatMul (256→10), Relu after both convs, no Softmax (models/test/mnist.onnx); 5,998 params, ~24 KB. M.
  5. `model info` example "Parameters: ~26,000 / Weight size: 26 KB" @ :154-155 → see 4. L.
  6. "Weight data type: FP32" requirement @ :23 → FP16 accepted and converted (registry.rs:345). L.
  7. Troubleshooting "real input data must be provided via the rust_infer() FFI function from a component" @ :274 → `model infer-file` (documented at :171-180 of the same doc) does this from the shell. L.
  8. "LayerNorm | Recognized but not yet executed" @ :41 — correct (engine.rs:771); Transpose/Gather/Concat "Recognized during parsing" — correct but should say "not executed". L.
  9. Second person: "If the master is OFF when you flip a model ON" @ :194. L (style rule).
- Missing topics: `/mnt/files/digits/digit_<n>.bin` exists only with ENABLE_MNIST_DIGITS_EMBED (kernel/src/mnist_digit_init.c:1-12) — tutorial uses it at :176 without saying so; GPU dispatch on Jetson needs the master flag `gpu use inference` (help.c:740-745).
- Overlap with: onnx-support.md (tables duplicated), api/model-loader.md shell section.
- Numbers stated: `model infer-file` "predicted: 3 (62341 us)" @ :177 — provenance none (no platform; 62 ms is implausibly slow for the GPU path and unexplained for CPU). MNIST input 784 fp32 = 3,136 bytes @ :180 — correct.
- Contradictions where code may be wrong: none.
- Verdict: rewrite (S) — keep as the task-oriented tutorial, drop duplicated reference tables, fix the load path.

##### docs/tutorials/slm-models.md (221 lines, last touched 2026-12-06, 14e0120b slm-xload: keep bytes after each awaited reply (#1339) (#1382))
- Purpose / audience: fetch, verify, stage and load a GGUF. lab-operator / developer.
- Stale or wrong claims:
  1. Staging recommendation "On Jetson the recommended path is `slm xload`" and "SD-card staging isn't viable for Qwen-class models on this platform" @ slm-models.md:137-144; "Verifying End-to-End" uses `slm xload` @ :202 → ADR 0002 delivers `\slmos\models\*.gguf` from the NVMe/SD ext4 at boot to `/boot/models`, zero-copy `slm load` in 346 ms, and lists `slm xload` as the rejected alternative (docs/adr/0002-uefi-model-delivery.md:14-24, 35, 58-60); docs/deploy/jetson-uefi-direct.md:330-331 and docs/setup.md:291 ("Jetson Models After a UEFI-Direct Boot") already describe it. H (the tutorial omits the primary path).
  2. Pool table "Jetson Orin Nano | 2 048 MB | 256 MB | ~512 MB (carved from workspace)" @ :73 → 1024/256 @ kernel/include/config.h:140-142; no KV sub-pool exists. H.
  3. "The Rust runtime stores weights in the weight pool" and the M5 KV-cache sub-pool plan @ :58-63, :76-84 → GGUF weights are allocated straight from the PMM, not `mm::alloc_weights` (runtime/src/slm/registry.rs:109-110, 561-566), or borrowed from UEFI-reserved pages (ADR 0002:21-23); KV cache lives on the Rust heap (fact-sheets/slm-integration.md:16; RUST_HEAP_MB config.h:208). "Pool utilization is visible via `model pools` after `slm load`" @ :86-87 is therefore meaningless for GGUF. M.
  4. Load example "source=1014 MB" @ :181, "weights=1014 MB load=412 ms", "[slm] parsed gguf v3: 339 tensors, q4_K_M, vocab=152064" @ :189-190 → no `[slm] parsed gguf` line is printed anywhere (grep of kernel/src for `"[slm]` shows only loaded/session/ttft/stream lines, slm_shell.c:295-1227); the real file is 1.04 GiB = 1065 MiB (ADR 0002:58; slm-prompt.md:34); load measured 346 ms (ADR 0002:61). M.
  5. Vocab "vocab size 152 064" @ :133 and "vocab=152064" @ :181,189 → Qwen2.5-1.5B vocab is 151,936 (runtime/src/slm/golden.rs:2023 `assert_eq!(tok.vocab_size(), 151_936)`; gpu_program.rs:2616; ADR 0005:26). Contradicts slm-prompt.md:34. M.
  6. "Optional support for Q4_0 may be added during bring-up" @ :34-35 → multi-quant dispatch Q4_0/Q4_K/Q5_0/Q6_K/Q8_0 shipped (fact-sheets/slm-integration.md:14; runtime/src/inference/quant.rs). L.
  7. SHA gate: "Pin that hash ... and commit before relying on the file for a demo run" @ :113-117 → both registry entries are still `TBD-PIN-AFTER-FIRST-DOWNLOAD` @ scripts/fetch-slm.sh:58-59, so the documented integrity gate has never been closed. (Doc is accurate about the script; the gap is in the script — see contradictions.)
  8. "Jetson's 8 GB system can produce only one order-19 (2 GB) buddy" @ :140 — PMM_MAX_ORDER 19 = 2 GB @ kernel/include/pmm.h:55, consistent; but the slm registry comment says "order 18 = 1 GiB on Jetson" @ runtime/src/slm/registry.rs:566 — code comment stale, not doc.
  9. Links `docs/archive/plans/slm-integration-plan.md` presented as the live milestone breakdown @ :24, :216 — archived. L.
- Missing topics: ADR 0002 boot delivery (`ls /boot/models`, NVMe-first, 180 s cap, SD fallback 68 s); ADR 0015 (why GGUF); `scripts/jetson-uefi-deploy.sh` / SD-Linux steps to place the GGUF on the APP partition; `MAX_PLAUSIBLE_GGUF_BYTES` (`rust_slm_max_gguf_bytes` @ runtime/src/lib.rs:6334).
- Overlap with: docs/setup.md §"Jetson Models After a UEFI-Direct Boot" and §"Jetson SD-Card Layout", docs/deploy/jetson-uefi-direct.md, slm-prompt.md (same xload flow), design/slm-integration.md.
- Numbers stated: model sizes ~1.0 GB / ~0.8 GB @ :48-49 — partial (fetch-slm.sh has 808 MB for Llama @ :64; Qwen exact size 1.04 GiB in ADR 0002); KV "~230 MB per session at 4K" @ :61 — none (design estimate); `load=412 ms` @ :190 — none, contradicts ADR 0002's measured 346 ms; Qwen architecture constants 28/1536/12/2 @ :131-133 — correct per slm_shell output in slm-prompt.md (vocab wrong).
- Contradictions where code may be wrong: `scripts/fetch-slm.sh:58-59` never pinned SHA256 for either model, though this doc (and the script's own refusal logic @ fetch-slm.sh:144-149) treats the pin as the gate before a demo. Issue candidate: pin the SHA of the GGUF actually used on jetson-nano-2 (ADR 0002 says the stub hashes the file, so a known hash likely exists).
- Verdict: rewrite (M) — lead with ADR 0002 boot delivery; keep xload as the host fallback; fix pools/vocab/sizes.

##### docs/tutorials/slm-prompt.md (244 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: user walkthrough of `slm` verbs, sessions, sampling, telemetry. developer / new-reader / researcher.
- Stale or wrong claims:
  1. Prerequisite "On Jetson the recommended path is `slm xload`" @ slm-prompt.md:12-18 and flow @ :25-34 → ADR 0002 `/boot/models` delivery is the Jetson path (adr/0002:14-24; deploy/jetson-uefi-direct.md:330-331). H.
  2. "Jetson's defaults (2 GB weight, 256 MB workspace)" @ :19-20 → 1024/256 (config.h:140-142), and GGUF does not use the weight pool (slm/registry.rs:109). M.
  3. Launch banner example on Jetson with `--gpu auto` shows `backend=CPU(no GPU ops available)` @ :54, :70 → on a UEFI-direct Jetson boot `--gpu auto` builds the GPU program and the banner prints `backend=GPU program(launches=... barriers=... batch=... arena=...MB ...)` @ kernel/src/slm_shell.c:662 (ADR 0003:20 "A UEFI-direct session runs every token in the program"). H (the example tells a reader the headline GPU path is not running).
  4. slm-runner section: "`component run slm-runner` opens the same session machinery" and "A short Lua publisher example lives at scripts/slm-chat-demo.lua (if shipped)" @ :222-234 → primary start is `slm runner start` (kernel/src/slm_shell.c:2020, tutorials/slm-component.md:132-154); `scripts/slm-chat-demo.lua` does not exist (ls). Topic table omits `/slm/stop` @ kernel/include/slm_runner.h:73. M.
  5. Verb reference table omits `xload`, `outcheck`, `gpu ops [reset]`, `runner`, `ask`, `golden` @ :79-93 → present @ kernel/src/slm_shell.c:2114-2142. L.
  6. Second person: "when you need bit-stable output" @ :195. L.
- Missing topics: `slm outcheck <handle>` (GPU program vs CPU, 16 greedy tokens; CLAUDE.md, slm_shell.c:2139); ADR 0004 FP16 activations note is present; ADR 0006 channel recovery (what a user sees on a step timeout).
- Overlap with: slm-models.md (load flow), slm-component.md (runner), design/slm-integration.md "CLI Surface", kernel/src/help.c:1516-1560.
- Numbers stated: all `<ms>` placeholders — none to verify; `source=1065 MB`, `vocab=151936`, `tensor_count 339`, `ff_length 8960`, `rope_freq 1000000.0` @ :34-51 — consistent with code/ADRs (vocab 151936 @ golden.rs:2023; 1.04 GiB @ ADR 0002:58), provenance partial (no sha/date). `--max` default 256 @ :160 — correct (slm_shell.c:1058). `--threads` 1-64 default 4, single-threaded @ :130-132 — correct (slm_shell.c:845, runtime/src/slm/session.rs:220). 16-word limit @ :140 — tied to SHELL_MAX_ARGS (shell.c:507), value not verified.
- Contradictions where code may be wrong: none.
- Verdict: rewrite (S) — the verb/telemetry/sampler sections are current and good; fix the prerequisites, the example banner, and the runner paragraph (or point to slm-component.md).

##### docs/tutorials/slm-component.md (275 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (ADR 0018, #1252) (#1360))
- Purpose / audience: `slm-runner` bus service. developer.
- Stale or wrong claims:
  1. "Real Qwen on Jetson after a cold UEFI-direct boot | ☐ integration stage of #475" @ slm-component.md:25 → #475 closed 2026-11-14 (`gh issue view 475`), and commit c69438a2 "Qwen2.5-1.5B end to end on Jetson after a UEFI-direct boot (#475)" lists "slm-runner on the message bus". Status row stale; whether the runner itself was exercised with real Qwen on hardware is not recorded anywhere — needs a 🎫/✅ decision. M.
  2. Step 1 still offers `slm xload` + `slm load /mnt/files/...gguf` as "Otherwise" @ :119-121 — acceptable as fallback; fine.
  3. Fact-checked and correct: topics (slm_runner.h:70-73), 511-byte payload (slm_runner.h:22), 30 s / 1 s publish timeouts (kernel/src/slm_runner.c:54-56), `msg_router_publish_reliable` (msg_router.rs:1179), `component run slm-runner` (slm_runner.c:757-795), source file list (all exist), fixture scripts/fixtures/slm/tiny_qwen2.gguf (exists).
- Missing topics: none significant.
- Overlap with: slm-prompt.md "The slm-runner component path" (older, contradicting copy), fact-sheets/slm-integration.md row 27, tutorials/component.md.
- Numbers stated: `/slm/done` examples `ttft_ms=42 decode_ms=180` @ :67 and `ttft_ms=3100 decode_ms=52000` (21 tokens) @ :183 — provenance none; the second implies ~0.4 tok/s, a CPU-path figure on an unnamed board, inconsistent with the 49.5 tok/s GPU program (ADR 0003:31) — should be labelled or replaced with a measured run.
- Contradictions where code may be wrong: none.
- Verdict: keep (S edit: fix row 25, label example numbers).

##### docs/deploy/slm-modelctl.md (189 lines, last touched 2026-05-08, 9eaea99b docs: rename specs/ to fact-sheets/, split out design/ and contracts/ (#743))
- Purpose / audience: operator wrapper for scheduler/eviction policy blobs (not SLMs, despite the name). lab-operator / researcher.
- Stale or wrong claims:
  1. Accurate against code: all 12 subcommands exist (scripts/tools/slm-modelctl.py:322-398); flags --transport, --protocol, --labctl, --clear-first, --autoload, --http-url, --sha256, --tryboot, --expect-raw, --probe-raw, --probe-policy, --probe-sleep-ms, --debug exist (slm-modelctl.py:226-337); shell verbs it drives (`<domain> model status|activate|rollback|clear`, `http get`, `lua-admin`, `put`, `truncate`, `sched policy`) exist (slm-modelctl.py:756-1108; kernel/src/shell.c:103,109,130,137; shell_sys.c:8247,9071).
  2. Missing flags in the doc: `--port`, `--timeout`, `--connect-retries`, `--retry-delay`, `--chunk-bytes`, `--prompt`, `--sleep-ms` (slm-modelctl.py:238-307). L.
  3. Workflow conflicts with current lab policy: the tool shells out to the labctl CLI (`labctl info`, `labctl connect`, `labctl ssh`) @ slm-modelctl.py:136,547 and slm-put.py:136,460; CLAUDE.md "All of it goes through the labctl MCP server; never the labctl CLI". Doc presents `--labctl` / `--tryboot` as the normal path @ :106,111,134-136. M (policy, not code truth — flag for owner decision).
  4. `--tryboot` "dual-boot Pi maintenance workflows such as pi-5-2 ... password expected in the lab [redacted]" @ :134-136 — embeds a lab credential in a public doc; pi-5-2's current boot default is not evidenced in-repo (unverified). L.
- Missing topics: name collision — "slm-" prefix here means SLM-OS, not the SLM (language model); a reader looking for GGUF upload lands here. Say so in the first line.
- Overlap with: deploy/slm-put.md (transport flags), contracts/device-file-contract.md, contracts/runtime-blob-formats.md.
- Numbers stated: none (raw actions 7 / 13 are test fixtures).
- Contradictions where code may be wrong: none.
- Verdict: keep (S: add missing flags, rename note, labctl-CLI caveat). Last validation dates (pi-5-2) are undated — note April 2026 (script last changed 2026-04-25 a9fe5f05).

##### docs/deploy/slm-put.md (129 lines, last touched 2026-05-08, 9eaea99b docs: rename specs/ ... (#743))
- Purpose / audience: host→device file upload over telnet/serial. lab-operator.
- Stale or wrong claims:
  1. Flags all present and none missing except `--prompt` (scripts/tools/slm-put.py; grep of "--" options); default port 2323 matches kernel/include/telnetd_config.h:38. Accurate.
  2. Serial transport "opens the shell through `labctl connect <target>`" @ slm-put.md:95-96 and `--labctl` via `labctl info` @ :92-93 → uses the labctl CLI, against CLAUDE.md "never the labctl CLI" (same as modelctl item 3). M (policy).
  3. "first host-side tool ... first dynamic-model staging path" @ :3, :126-127 — dated framing; `slm-xload.py`, `slm-put-image.py`, `slm-get.py` and an SSH server (#1355, commit e0053987) now exist. L.
  4. Duplicate sentence "The target must already have: / For --transport telnet, the target must already have:" @ :76-78. L.
- Missing topics: relation to `xput-bin` / `slm xload` (binary, faster) — kernel/src/help.c:209-233; whether telnetd is unauthenticated vs the new sshd.
- Overlap with: slm-modelctl.md, docs/networking.md (telnetd), tutorials/slm-models.md (xload).
- Numbers stated: none.
- Contradictions where code may be wrong: none.
- Verdict: keep (S).

##### docs/contracts/runtime-blob-formats.md (430 lines, last touched 2026-05-15, abbc8c6b xgb-sched: follow-up tests + docs after #58 merge (#906))
- Purpose / audience: wire format spec for policy blobs (SEMB wrapper, XGB1, MLP1, CCFG, SML1, SCF1, STH1, SRB1, XGBC). developer / researcher. This is a spec; code was checked against it.
- Stale or wrong claims: none found. Verified: SEMB magic, version 1, 24-byte header @ runtime/src/mm/eviction/blob.rs:9-11; scheduler kind ids 0x1001-0x1006 @ kernel/sched/ai/runtime_model.h:9-18; SML1/SCF1/STH1/SRB1 magic checks @ kernel/sched/ai/runtime_model.c:208,261,298,336; XGB1/MLP1/CCFG @ runtime/src/ml/xgb_tree.rs:25, runtime/src/mm/eviction/runtime_mlp.rs:11, runtime_cacheus.rs:3; MLP 64/32/16 @ runtime_mlp.rs:16-18; 27 features @ runtime/src/mm/eviction/mlp.rs:121; XGBC caps MAX_NODES_SINGLE 65,535, MAX_TREES_CASCADE 16,384, MAX_NODES_CASCADE 2,000,000, MAX_CLASSIFIERS 8, MAX_LABEL_CLASSES 64, 128 MB payload @ xgb_tree.rs:84-91,243; CASCADE_MAX_FEATURE_IDX @ runtime/src/sched/xgb.rs:87.
- Missing topics: GGUF/ONNX are not runtime blobs — one line saying model files are out of scope would stop confusion with the SLM docs.
- Overlap with: deploy/slm-modelctl.md, docs/design/gpu-policy-models.md (if it covers blob paths).
- Numbers stated: "trained cascade is ~9 MB", "core_clf flattens to ~450 K nodes" @ :330, :199 — provenance none (no model sha/date). Limits — code-derived, complete.
- Contradictions where code may be wrong: none.
- Verdict: keep (S: add provenance for the 9 MB / 450 K figures).

##### docs/fact-sheets/slm-integration.md (42 lines, last touched 2026-11-07, c69438a2 Qwen2.5-1.5B end to end on Jetson after a UEFI-direct boot (#475))
- Purpose / audience: one-page capability matrix per platform. new-reader / researcher.
- Stale or wrong claims:
  1. "GPU-accelerated transformer ops (HMMA FP16) | ✅ partial — RMSNORM, GQA_ATTN, EMBEDDING.Q4K, HMMA matmul, MNIST MLP" and "GPU-resident full transformer chain | 🟡 RoPE, SwiGLU down-projection, LM-head still CPU" @ slm-integration.md:21-22 → ADR 0003 runs the whole forward pass as one GPU program; "A UEFI-direct session runs every token in the program", tensor cores carry 99.47 % of MACs, decode 49.5 tok/s (docs/adr/0003-slm-gpu-graph.md:9-20, 28-31). H (the headline result is reported as partial).
  2. "GGUF model upload via VFS / `slm xload` | ... Jetson ✅ primary target" @ :11 → primary Jetson path is UEFI boot delivery to `/boot/models` (ADR 0002:14-24); row should name it. M.
  3. "slm-runner ... Pi 5 ☐ | Jetson ☐" @ :27 — see slm-component item 1 (#475 closed). L.
  4. "Pi 5 ✅" for GGUF upload, decode, sampler etc. @ :11-25 — no evidence in-repo of a real GGUF run on Pi 5 (only QEMU tests with scripts/fixtures/slm/tiny_qwen2.gguf); unverified, see suspicions.
- Missing topics: performance row (decode/prefill/TTFT vs llama.cpp, ADR 0001/0003/0005); GPU program vs per-op vs CPU paths (`choose_path`, ADR 0003 note 2026-12-04); `slm outcheck`; ADR 0004 FP16 activations; ADR 0006 recovery; Llama-3.2 status.
- Overlap with: design/slm-integration.md:62 (same 3.3× row), slm-prompt.md, slm-component.md.
- Numbers stated: "NEON SDOT, 3.3× scalar" @ :13 — provenance none (no board, sha, method; same figure at design/slm-integration.md:62 also unsourced).
- Contradictions where code may be wrong: none.
- Verdict: rewrite (S) — update rows 11, 21, 22, 27, add a measured-performance row citing ADR 0003/0005.

---

#### Models the docs say SLM-OS runs (benchmark campaign must measure each)

| Model | Format | Platforms claimed | Backend(s) claimed | Where claimed | Evidence status |
|---|---|---|---|---|---|
| Qwen2.5-1.5B-Instruct Q4_K_M (~1.04 GiB, vocab 151,936) | GGUF v3 | Jetson Orin Nano (primary) | GPU program (HMMA Q4_K/Q6_K, whole forward pass, `--gpu auto|on`); per-op hybrid (RMSNorm/GQA on GPU via cold oplib, ADR 0003 note); CPU NEON fallback (`--gpu cpu`) | slm-models.md, slm-prompt.md, fact-sheets/slm-integration.md, ADR 0003/0005 | GPU program measured (ADR 0003:31, ADR 0005:26: 49.4-49.53 tok/s decode, 72.4-72.7 ms prefill, 75-78 ms TTFT, jetson-nano-2, GPC 1020 / EMC 3199 MHz, sha 9697466a / 6c0735b7). CPU-path and per-op-path tok/s on Jetson: no doc gives a figure with provenance. |
| Qwen2.5-1.5B (same file) | GGUF | Pi 5, QEMU ARM64 (fact sheet ✅), x86-64 (🟡) | CPU NEON / SSE scalar | fact-sheets/slm-integration.md:11-25 | No measurement or run log in any audited doc; QEMU coverage is the tiny fixture only. |
| Llama-3.2-1B-Instruct Q4_K_M (~808 MB) | GGUF | Jetson ("optional fallback") | unspecified | slm-models.md:20-21, 49; scripts/fetch-slm.sh:54,64 | Loader handles `llama` arch (runtime/src/slm/gguf.rs:522, test shape @ gguf.rs:1949); no doc records a real run; SHA unpinned. |
| tiny_qwen2.gguf fixture | GGUF | QEMU ARM64 (`make test`) | CPU (and scripted GPU ops in tests) | slm-component.md:21 | Test fixture, not a benchmark target. |
| MNIST-12 (ONNX zoo; 12 nodes, 5,998 params) | ONNX | all four platforms | CPU NEON/scalar engine; Jetson GA10B whole-graph GPU fastpath (`model use-gpu` + `gpu use inference`) | onnx-support.md, tutorials/models.md, api/inference.md | CPU accuracy vs onnxruntime tested (5e-3); GPU ~1e-3 claim unsourced; no latency figure with provenance on any platform. |
| SmolLM2-135M | GGUF | — | — | not in audited docs; only code comments (kernel/include/config.h:186, runtime/src/slm/forward.rs:398-693) and docs/design/gpu-weights-pool.md:311 | Dev fixture mention only. |

#### Performance / size numbers recorded (all audited docs)

| Number | Doc:line | Provenance |
|---|---|---|
| model bench Min 1.23 / Avg 1.45 / Max 2.01 ms | api/inference.md:630-644 | none (illustrative) |
| MNIST "26506 params, 102KB weights, 64KB workspace" | api/model-loader.md:457-468 | none; params/weights wrong (5,998 / ~24 KB) |
| MNIST "~26,000 params, ~26 KB weights" | onnx-support.md:159-160; tutorials/models.md:154-155,228-229 | none; wrong |
| CPU logits within 5e-3 of onnxruntime 1.24 | onnx-support.md:189 | partial (test named, no board/sha) |
| GPU MNIST within ~1e-3 | onnx-support.md:189 | none |
| infer-file "62341 us" | tutorials/models.md:177 | none |
| Qwen ~1.0 GB, Llama ~0.8 GB | slm-models.md:48-49 | partial (fetch-slm.sh:64 has 808 MB; ADR 0002 has 1.04 GiB) |
| KV ~230 MB / session at 4K; ~512 MB sub-pool | slm-models.md:60-62 | none (design estimate; sub-pool never built) |
| `load=412 ms`, `weights=1014 MB` | slm-models.md:190 | none; contradicts ADR 0002 (346 ms, 1.04 GiB) |
| `source=1065 MB` | slm-prompt.md:34 | partial (consistent with ADR 0002) |
| `/slm/done ttft_ms=42 decode_ms=180` | slm-component.md:67 | none |
| `ttft_ms=3100 decode_ms=52000` (21 tokens) | slm-component.md:183 | none (implies ~0.4 tok/s; platform/backend unstated) |
| NEON SDOT 3.3× scalar | fact-sheets/slm-integration.md:13 | none |
| XGBC cascade ~9 MB, core_clf ~450 K nodes | contracts/runtime-blob-formats.md:330,199 | none |
| Pool sizes per platform | model-memory.md:52-54 (correct); api/runtime.md:50, slm-models.md:73, slm-prompt.md:19-20 (Jetson 2048 wrong) | code-derived (config.h:140-148) |

No audited doc states a figure measured on a kexec boot, so none is invalidated by ADR 0018; the problem is absent provenance, not stale provenance.

#### Unverified suspicions (no conclusive evidence found)
- Fact sheet's Pi 5 ✅ for running a real GGUF (fact-sheets/slm-integration.md:11-25): no Pi 5 SLM run is recorded in the audited docs; Pi 5 RUST_HEAP_MB / PMM headroom for a 1.04 GiB GGUF not checked.
- Kernel task stack size ("32KB" model-memory.md:320, onnx-support.md:11; "16KB" onnx-support.md:148): could not find the task stack define quickly; not listed as stale.
- `slm-modelctl --tryboot` assumes pi-5-2 boots Pi OS by default; auto-memory says pi-5-2 now boots SLM-OS by default (autoboot disabled), but nothing in the repo confirms either.
- `kernel/src/help.c:1516-1560` `help slm` text omits `xload`, `outcheck`, `runner`, `ask`, `gpu ops` (code-side help drift, outside this doc set).
- runtime/src/slm/registry.rs:566 comment says "order 18 = 1 GiB on Jetson"; pmm.h:55 says max order 19 (2 GB). Code comment drift.

#### Area summary
- Counts by verdict (13 docs): keep 4 (slm-component, slm-modelctl, slm-put, runtime-blob-formats); rewrite 9 (api/inference, api/model-loader, api/runtime, model-memory, onnx-support, tutorials/models, slm-models, slm-prompt, fact-sheets/slm-integration); merge candidates: api/inference + api/model-loader into one ONNX engine reference; tutorials/models reference tables into onnx-support; model-memory's Phase-5 loader appendix into api/model-loader. archive 0; deferred 0.
- 5 most harmful stale claims:
  1. fact-sheets/slm-integration.md:21-22 reports the GPU path as "partial — RoPE, SwiGLU, LM-head still CPU"; ADR 0003 runs the whole forward pass on the GPU at 49.5 tok/s.
  2. slm-prompt.md:54/70 example shows `backend=CPU(no GPU ops available)` for `--gpu auto` on Jetson; the real UEFI-direct banner is `backend=GPU program(...)` (slm_shell.c:662).
  3. slm-models.md:137-144 / slm-prompt.md:12-18 make `slm xload` the recommended Jetson path; ADR 0002 boot delivery to `/boot/models` is the real path (xload was the rejected alternative).
  4. Jetson weight pool "2048 MB" (api/runtime.md:50, slm-models.md:73, slm-prompt.md:19-20) vs 1024 MB in config.h:140-142, plus the false claim that GGUF weights live in that pool.
  5. `model load /mnt/files/mnist.onnx` (onnx-support.md:162-166, tutorials/models.md:85-94, api/model-loader.md:456) — no code puts the file there; plus wrong MNIST facts (Softmax node, ~26,000 params) and the wrong RustModelInfo layout (model-loader.md:161, model-memory.md:314).
- Issue candidates from this area: (a) ONNX weight copy can overrun the single 2 MB weight block for models >2 MB (runtime/src/loader/registry.rs:280-393 vs model_mem.rs:841) — memory-safety; (b) scripts/fetch-slm.sh:58-59 SHA256 never pinned; (c) kernel/src/component_runtime.c:391,402 and onnx_parser.rs:73 carry the same stale path/stack text; (d) gpu.rs:1-11 module comment still says "GSP not loaded".
- Numbers target docs should state that NO doc provides with complete provenance (benchmark gaps):
  - Qwen2.5-1.5B decode/prefill/TTFT on the Jetson CPU path (`--gpu cpu`) and on the per-op hybrid path, same prompts and clocks as ADR 0003.
  - Qwen2.5-1.5B (or a smaller GGUF) on Pi 5 CPU, and on QEMU if claimed — or remove the ✅.
  - Llama-3.2-1B on Jetson (any backend) — or drop it from the docs.
  - MNIST single-inference latency: CPU on QEMU, Pi 5, Jetson, x86-64; GPU fastpath on Jetson; plus `infer batch` throughput (`bench infer-stress`).
  - Model load times: `slm load /boot/models/...` (ADR 0002 has 346 ms, one board), `slm xload` throughput, ONNX `model load mnist`.
  - GPU MNIST accuracy vs onnxruntime (the ~1e-3 claim), with test name and board.
  - NEON SDOT Q4_K vec_dot speedup vs scalar (the 3.3× claim), with method.
  - Peak memory per Qwen session (weights + KV + GPU arena, `slm stats` "peak mem") at ctx 4096.

### Area C1: kernel core

Repo HEAD a0f8ef54. All paths relative to the repo root. Evidence checked by grep/read against kernel/, linker scripts, Makefile, CMakeLists.txt, ADRs and `gh` issue state.

---

##### docs/boot-sequence.md (510 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: early research notes (December 2025) on Jetson boot ROM chain, ARM exception levels, QEMU boot, DTB parsing; partly patched for UEFI-direct. Audience: developer, with a large historical/tutorial part.
- Stale or wrong claims:
  1. SMP boot diagram puts `pmm_init()` before `vmm_init()` @ docs/boot-sequence.md:365-366 → on ARM64 `vmm_init()` runs first, unconditionally ("ARM64: vmm_init MUST run before pmm_init") @ kernel/src/main.c:437,460,478. Severity M (boot order is the doc's subject).
  2. `platform.h` fallback sample: Jetson `#define UART_BASE 0x03100000` @ docs/boot-sequence.md:484 → `UART_BASE 0x0C280000UL /* UARTC (EL2 accessible) */` @ kernel/include/platform.h:103 (UARTA blocked by CBB, platform.h:93-100). Severity M.
  3. "Based on TODO.md recommendations ... defer Jetson to Month 2-3" @ :283,287 and "Additional for Jetson (later): 1. UEFI-compatible kernel image ..." @ :299-302 → Jetson boots UEFI-direct today (ADR 0018, docs/adr/0018-jetson-uefi-direct-only.md; `efi_stub_entry` @ kernel/arch/arm64/efi_stub.c:646). Severity L (plainly historical framing, but presented as plan).
  4. "Real hardware bootloaders (U-Boot, UEFI) should pass valid DTB" @ :468 → no U-Boot path exists; Pi 5 firmware passes x0 (with a NULL-x0 fallback scan, kernel/src/main.c:287-300), Jetson's EFI stub hands the configuration-table DTB to boot.S. Severity L.
  5. Jetson boot chain diagram ends "Operating System (SLM-OS) - Kernel entry point" with no mention of the EFI stub, ExitBootServices, relocation to the 0x80000000 link address (kernel/kernel-jetson.ld:28) or the unsupported-entry refusal (`jetson_refuse_unsupported_entry` @ kernel/src/main.c:128,278). Not wrong, but the only Jetson-specific SLM-OS step is missing. Severity M (see Missing).
  6. "Boot Order Customization ... UEFI menu (press ESCAPE)" / `BootOrderNvme.dtbo` @ :103-107 → the lab's actual mechanism is one-shot BootNext from `scripts/jetson-uefi-deploy.sh`, and BootOrder `0009,...` on nano-2 (CLAUDE.md "Boot: UEFI-direct only"; docs/deploy/jetson-uefi-direct.md). Severity L.
  7. Footer "Last updated: December 2025" @ :509 while the file was edited 2026-12-04. Severity L.
- Verified correct: `ccmp x18, #0, #0xd, pl` + `b real_start` (kernel/arch/arm64/boot.S:41-47); QEMU link address 0x40000000, ENTRY(real_start) (kernel/kernel.ld:19,33); x0→x19 (boot.S:299,910); `daifset #0xF` at primary_cpu (boot.S:958); `kernel_main(dtb)` call (boot.S:1045-1046); `cpu_stacks[]`/`STACK_SIZE` 256 KB (kernel/include/config.h:27, kernel/sched/smp.c:41); `secondary_entry` (kernel/arch/arm64/smp_boot.S:21); secondary path timer_percpu_init → scheduler_init_secondary → scheduler_start (smp.c:356,402,406); FDT magic/version ≥17 (kernel/include/dtb.h:24); `pmm_carve_reserves` (kernel/include/pmm_internal.h:48); `lwip_rand_seed` (kernel/net/sys_arch.c:75); `dtb` shell command (kernel/src/shell.c:119); `boot_media_allow_creates` after scheduler_init (main.c:981,988); QEMU platform.h values (platform.h:45-59); EL2+VHE gate (boot.S:843-849, HCR_EL2 |= E2H|RW|TGE); docs/archive/investigations/jetson-uefi-direct-result.md exists.
- Missing topics: Pi 5 boot chain (custom TF-A `armstub8-2712.bin` at EL3, `kernel_2712.img` loaded at 0x80000, entry at EL2; deploy/pi5/config.txt, kernel/kernel-raspi5.ld:32, kernel/arch/arm64/armstub8-2712.S); x86-64 boot (multiboot2 via GRUB ISO, kernel/kernel-x86_64.ld; kexec lab harness kernel-x86_64-kexec.ld); Jetson EFI stub flow (efi_stub.c: memory-map check, ExitBootServices, pre-relocation with `efi_prereloc_allowed`, `prerelocated flag`, model file loading ADR 0002); the Jetson refusal line and `make check-jetson-entry-order`; DAIF unmask sequence after vmm_init (main.c:463-472, #1198); the Jetson post-bpmp_init cold bring-up hooks (EMC floor, GA10B, PCIe C8, cam I2C) that are now part of every Jetson boot.
- Overlap with: docs/memory-map.md (QEMU memory layout, :344-353 and :494-505 duplicate memory-map.md:36-91); docs/platform-abstraction.md (PE/COFF header :316-340 duplicates platform-abstraction.md:521-539; DTB parser :420-469 duplicates platform-abstraction.md:181-308); docs/smp.md (SMP sequence); docs/jetson-boot.md and docs/deploy/jetson-uefi-direct.md (Jetson boot).
- Numbers stated: 256 KB per-CPU stack @ :390 (matches config.h:27, provenance n/a); 50 ms Pi 5 EMMC2 settle @ :380 (code comment kernel/src/boot_media.c:45,99 says "~50 ms"; provenance none); RAM 1 GB QEMU @ :479. No performance figures. No boot-time figure anywhere.
- Contradictions where the code may be the wrong side: none.
- Verdict: rewrite (M) — keep the EL/QEMU tutorial material only if trimmed; restructure into a per-platform "how SLM-OS boots" doc (QEMU, Pi 5, Jetson UEFI-direct, x86-64) with the real kernel_main order; move ARM tutorial parts to an appendix or drop.

---

##### docs/memory-map.md (416 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360))
- Purpose / audience: physical memory map per platform plus PMM (buddy allocator) design and #1207 free-list rules. Audience: developer.
- Stale or wrong claims:
  1. Jetson UART "UARTA | 0x03100000 | Debug console" @ docs/memory-map.md:144 and diagram "UART at 0x03100000" @ :107 → console is UARTC 0x0C280000 (kernel/include/platform.h:103); UARTA is blocked by CBB (platform.h:93-100). Severity H (wrong console address).
  2. Pi 5 "PL011 UART0 | 0x107D001000" @ :205,219 → console is RP1 UART0 at 0x1F00030000 (`UART_BASE 0x1F00030000UL /* UART0 via RP1 */` @ platform.h:594). Severity H.
  3. Buddy "Orders 0-18: Blocks from 4KB to 1GB (2^18 pages)" @ :305 → `PMM_MAX_ORDER 19 /* 2^19 = 524288 pages (2 GB) */` @ kernel/include/pmm.h:55, kernel/mm/pmm.c:41. Severity M.
  4. Interface `void pmm_init(const struct platform_memory *mem);` @ :377 → `void pmm_init(void);` @ pmm.h:71. `pmm_alloc_aligned(size_t, size_t)` @ :382 does not exist (grep of kernel/ finds no definition); real extras are `pmm_alloc_pages_low` (pmm.h:179), `pmm_get_stats` (pmm.h:206), `pmm_user_reserve_*` (pmm.h:102-138), `pmm_verify_*` (pmm.h:259-261). Severity M.
  5. "Memory Map Abstraction" `struct mem_region` / `struct platform_memory` / `extern struct platform_memory mem_info` @ :241-277 presented as the structure → no such types in tree (grep `struct platform_memory\|mem_info` in kernel/ finds nothing); docs/platform-abstraction.md:106-116 itself says the descriptor is not implemented. Severity M.
  6. Jetson diagram/table "Bootloader reserved (~16 MB) / TrustZone / GPU carveout (1-2 GB) / Video codec / Camera ISP / Display" @ :115-159 and "CUDA runtime ~100 MB ... Allocated via NVIDIA's memory APIs ... CPU cannot directly access GPU carveout" @ :163-175 → SLM-OS hard-codes three RAM regions: 0x80000000-0xBDE00000 (minus the 4 MB IMX219 frame buffer at 0xA1000000), OP-TEE carve-out 0xBE000000-0xC1FFFFFF skipped, 0xC2000000-0xFFFE0000, 0x100000000-0x240000000 (kernel/mm/pmm.c:1636-1665); 2 MB NC DMA block at 0xBDE00000 (kernel/include/ncmem.h:33-35); no CUDA, GPU memory comes from SLM-OS's own GA10B driver (#1088, kernel/gpu/nvidia/). Severity H (describes a Linux/CUDA world SLM-OS does not use).
  7. Jetson diagram places GICD 0x0F400000 / GICR 0x0F440000 between 0x03000000 and 0x04000000 @ :105-112 (addresses out of order) → GICD/GICR values right (platform.h:147-149) but the diagram ordering is wrong. Severity L.
  8. QEMU "Reserved Regions: None" @ :91 → the PMM carves the DTB blob and firmware memreserves on every path that parses a DTB (docs/platform-abstraction.md:226-249, `pmm_collect_reserves`), and model pages reserved by `boot_models_reserve()` (main.c:477) on UEFI boots. Severity L for QEMU (ELF boot has no DTB), but the "None" framing is misleading generally.
  9. Pi 5 reserved regions table "VideoCore firmware 1 MB / GPU memory 64-512 MB configurable via config.txt" @ :223-235 → the PMM's reservation is the firmware `memreserve` property (4 MB at 0x3fc00000 on pi-5-1, docs/platform-abstraction.md:210-215; kernel/mm/pmm.c:1246-1251) plus the 2 MB NC block at 0xFFE00000 (ncmem.h:31); deploy/pi5/config.txt sets no gpu_mem. Severity M.
  10. "Seen on hardware (#1207 ...) On jetson-nano-2 after kexec, 1 to 2 suite boots in 10 still end with a count without a list" @ :358-371 — present tense about a removed boot path; #1207 is CLOSED (`gh issue view 1207`). Severity L (history should move to an evidence/archive note).
- Missing topics: x86-64 memory map (RAM_BASE 0x00200000, RAM_SIZE cap 20 GB, platform.h:530-531; ECAM etc.); per-platform NC DMA blocks (ncmem.h); Jetson camera frame-buffer carve-out (pmm.c:1652-1662); firmware DTB above RAM mapped read-only by `vmm_map_firmware_dtb` (CLAUDE.md, vmm.c:1431-1468); UEFI model-file page reservation (ADR 0002, `boot_models_reserve`); kernel heap start `__kernel_end` and `image_size` guard; `pmm_alloc_pages_low`; PMM_CHECK and verifier are mentioned only by pointer.
- Overlap with: docs/platform-abstraction.md (Memory Map tables :44-52 and :552-560 repeat this doc); docs/boot-sequence.md (QEMU layout); docs/mmu.md (none in PA terms); docs/testing.md (PMM verification sections 465, 503).
- Numbers stated: DRAM sizes "4-8 GB" @ :25 (platform.h: Jetson 8 GB, Pi 5 4 GB constants); 128 MB flash, GIC 64 KB etc. (hardware constants, fine); "3 of 20 kexec suite boots" @ :336, "1 to 2 suite boots in 10" @ :358 — provenance partial (board named, no sha/date/method beyond #1207) and measured on the removed kexec path, so invalidated as a current figure.
- Contradictions where the code may be the wrong side: none (the platform_memory struct is a never-built design; platform-abstraction.md already calls it future work).
- Verdict: rewrite (M) — keep the #1207 free-list rules section (accurate: `BLOCK_FREE_HEAD` pmm.c:63, `free_list_add` checks pmm.c:308-322); replace the three platform maps with the regions the code actually uses; add x86-64; drop CUDA/Linux carve-out material.

---

##### docs/mmu.md (638 lines, last touched 2026-11-02, 983bc127 vmm: invalidate the TLB before freeing unmapped user pages (#1070) (#1080))
- Purpose / audience: ARMv8 MMU tutorial plus SLM-OS's MAIR/TCR choices, page-fault handler, TLB API. Audience: developer.
- Stale or wrong claims:
  1. "SLM-OS runs at EL1 (kernel mode)" @ docs/mmu.md:16 and register table naming only *_EL1 @ :22-28 → Pi 5 and Jetson run at EL2 with VHE, where the EL1 names alias EL2 registers (HCR_EL2 |= E2H|RW|TGE @ kernel/arch/arm64/boot.S:695,846-849; ADR 0009). Severity M.
  2. "SLM-OS approach: Phase 2: Use TTBR1 only (kernel-only, no user space yet); Future: Add TTBR0 for user space" @ :64-66 → user space exists: per-task L1 tables in TTBR0 with ASIDs (`vmm_create_user_l1`, `vmm_user_addrspace_switch`, `vmm_user_map_page` @ kernel/include/vmm.h:400-537; `VMM_USER_ASID_MAX 255` vmm.h:448); kernel runs in a shared TTBR0=TTBR1 L1 (vmm.c:2066-2071). Severity H.
  3. TCR sample includes `TCR_EPD0_DISABLE` ("TTBR0 disabled initially") @ :297,309,322 → real `TCR_EL1_VALUE` does not set EPD0 ("Note: EPD0 NOT set - need TTBR0 for identity mapping") and adds `TCR_AS` (16-bit ASIDs) @ kernel/include/vmm.h:198,202-213. Severity M.
  4. "Post-Enable Transition: 1. Jump to high kernel address (e.g. 0xFFFF_0000_4000_0000) 2. Remove identity mapping" @ :384-389 and VA layout "Kernel image 0xFFFF_FF80_0000_0000 ... Maps to PA 0x4000_0000", heap at 0xFFFF_FF80_0200_0000, MMIO window @ :395-423 → the kernel stays at low VA (identity); the high alias is `KERNEL_VA_BASE | PA` (so PA 0x40000000 appears at 0xFFFFFF8040000000) and is not where code runs ("SLM-OS keeps the kernel running at low VA in a shared TTBR0=TTBR1 mapping" @ vmm.h:50; `PA_TO_KVA` vmm.h:41-45; "PMM returns identity-mapped VAs; VA == PA" vmm.c:670). User VA is L1[256..511] (256 GB up), vmm.h:62-65. Severity H (the layout diagram is wrong).
  5. "Initial Mappings Required" table (QEMU only, "Kernel stack 64KB", GIC nGnRnE) @ :425-434 → kernel boot stack is 16 KB in the linker script (kernel/kernel.ld:125) and per-CPU stacks 256 KB (config.h:27); mappings are 1 GB/2 MB blocks for all platforms (vmm.c `vmm_init`). Severity L.
  6. "Page-table writes are also cleaned to PoC ... because per-core caches on Pi 5 and Jetson aren't coherent" @ :596-599 → ADR 0007 (docs/adr/0007-cross-cpu-coherency.md:15) "Inner Shareable Write-Back memory is coherent across all CPUs on both boards"; PR #1225 merged; cleaning remains only for page tables read with the MMU off / DMA. Severity M.
  7. TLB API sample `vmm_invalidate_tlb_asid(uint64_t virt, uint8_t asid)` / `vmm_invalidate_tlb_asid_all(uint8_t asid)` "for future user space" @ :534-535 → `uint16_t asid`, in use for user tasks (vmm.h:600,610). Severity L.
  8. "Phase 5+ may implement demand paging" @ :511, "Last updated: December 2025" @ :638 — planning-era phase labels. Severity L.
- Verified correct: MAIR slots/values (vmm.h:162-177); TCR field constants other than EPD0/AS (vmm.h:185-197); 39-bit VA (vmm.h:22); page-fault banner and `decode_fault_status` (kernel/arch/arm64/exceptions.c:60,138,151); TLB tests 1-7 exist (kernel/tests/test_vmm.c:104,159,198,243,302,532,725); `vmm_user_unmap_range` / #1070 order (vmm.h:537); range fallback >32 pages (vmm.c:1119,1133).
- Missing topics: user address-space model (USER_VA_BASE/LIMIT, USER_TEXT_VA, mmap window USER_MMAP_VA_START, PTE_SW_PMM_OWNED, ASID allocator and recycling with `tlbi aside1is`, vmm.h:62-98,425-485); EL2/VHE register aliasing; secondary MMU bring-up via `secondary_mmu_ttbr` (vmm.c:43,2157); `vmm_map_firmware_dtb`; `VMM_FLAG_NONSHARE` (vmm.h:271); `mmu_enable` invalidating the image by VA before SCTLR.C (#1197, boot.S comment); x86-64 paging (no coverage at all). PAN/user-pointer policy (#29, #1079) belongs here or in syscalls.md.
- Overlap with: docs/api/kernel.md VMM section (:556-629); docs/memory-map.md (none of substance).
- Numbers stated: "50 rapid remap cycles" @ :609 (test parameter, fine); no performance numbers.
- Contradictions where the code may be the wrong side: none.
- Verdict: rewrite (M) — keep the TLB/#1070 section and the attribute tables; replace the VA-layout, TTBR and enable-sequence material with the real identity + high-alias + per-task-TTBR0 design; trim the generic ARM tutorial.

---

##### docs/platform-abstraction.md (655 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360))
- Purpose / audience: how platform differences are handled (compile-time selection, DTB), per-platform tables, adding a platform, QEMU vs Jetson and Pi 5 notes. Audience: developer.
- Stale or wrong claims:
  1. Jetson UART base 0x03100000 / UARTA in three tables @ docs/platform-abstraction.md:59, :545, :560 → UARTC 0x0C280000 (kernel/include/platform.h:103). Severity H.
  2. Jetson UART "Notes: BPMP clock enable" @ :62, "Clock init: BPMP clock enable required" @ :547, "BPMP IPC: Required for UART, GPIO" @ :578 → `uart_tegra.c` runs `UART_INIT_MODE 3` (raw: no register or BPMP access; "UEFI ... leaves UARTC clocked and configured, so no BPMP communication is needed") @ kernel/drivers/uart_tegra.c:110-114. Severity M.
  3. "Jetson bring-up: Requires serial console via 40-pin header UART" @ :588 and "Debug port: USB-C (TCU) or 40-pin header" @ :546 → 40-pin UARTA is blocked by CBB; console is USB-C TCU only (platform.h:93-100, :111-113). Severity H.
  4. Jetson Timer IRQ "30" @ :567 and QEMU "30 (virtual timer PPI)" → Jetson default `JETSON_HW_TICK` uses `TIMER_IRQ 26` (CNTHP), 30 only with HW tick off (platform.h:170-174); QEMU 30 is the NS physical timer, not the virtual timer (platform.h:59). Severity M.
  5. Jetson UART IRQ "Configured via BPMP" / "Platform-specific" @ :548,:568 → `UART_IRQ (32 + 114)` (platform.h:106). Severity L.
  6. Supported Platforms table: Jetson "Status: Target" @ :24 and x86-64 absent @ :21-25 → Jetson is working (boots UEFI-direct to shell, CLAUDE.md "Status: Working"); x86-64 is a supported PLATFORM (Makefile:248-249, platform.h:524-548, CMakeLists.txt:794). Severity M.
  7. Strategy 1 sample uses `PLATFORM_RPI5`, `PLATFORM_JETSON`, `UART_TYPE_NS16550` @ :82-85 → real macros `PLATFORM_RASPI5`, `PLATFORM_JETSON_ORIN_NANO`, `UART_TYPE_TEGRA`, `UART_TYPE_RP1`, `UART_TYPE_16550` (platform.h:29,102,534,593). Severity L.
  8. Pi 5 UART "Register layout: ARM standard (no flag reads)" @ :60 and Known limitation "Reading UART_FR causes data abort. The driver uses blind writes with delay" @ :635 → the driver polls FR (TXFF/RXFE) @ kernel/drivers/uart_rp1.c:222-226,257-259,284-285; the same doc says so at :648-649 (internal contradiction). Severity M.
  9. "Clock and Power Management ... See `kernel/drivers/bpmp.c`" @ :580 → file is `kernel/drivers/bpmp/bpmp.c`. Severity L.
  10. Directory tree `gpu/ gpu.c cache.c gpu_nvidia.c gpu_stub.c` labelled "GPU HAL" @ :409-413 → files exist, but the GA10B driver that actually runs lives in `kernel/gpu/nvidia/` plus oplib_*, slm_prog.c (ls kernel/gpu). Severity L.
  11. Strategy 3 / Decision record "GPU abstraction: HAL with function pointers ... (future)" @ :152-177, :500 and `submit_inference(struct model*, ...)` sketch → GPU access today is the GA10B driver + `gpu_consumer`/`inference_device` layers and the whole-forward-pass GPU program (ADR 0003, docs/design/slm-gpu-program.md); the doc should point there instead of a speculative vtable. Severity L.
  12. Step 4 "Create `docs/platforms/new_platform.md`" @ :462 → no docs/platforms/ directory exists. Severity L.
  13. "Future Work: Once hardware testing confirms DTB parsing works on real hardware: 1. Remove hardcoded values from platform.h" @ :341-346 → DTB parsing has run on Pi 5 and Jetson for months; the plan is stale either way. Severity L.
  14. "Real hardware: Bootloaders (U-Boot, UEFI) pass valid DTB pointer" @ :307 → no U-Boot; Jetson DTB arrives via the EFI stub, not x0 (the same doc says so at :516). Severity L.
  15. Spinlocks-before-MMU paragraph @ :637 — content matches CLAUDE.md (`spinlock_hw_enabled`), deferred (#1365); not judged.
- Verified correct: DTB API list (kernel/include/dtb.h:165-231); `dtb-dump` command (kernel/src/shell.c:169); CMake UART selection generator expressions (CMakeLists.txt:788-794); `CPU_MAX` macro used in platform blocks (platform.h:62,177,546,843); flat driver files uart_pl011/rp1/tegra/x86, gic.c, timer.c (ls kernel/drivers); RP1 address table (uart_rp1.c:36); Pi 5 config.txt keys present (deploy/pi5/config.txt); GIC versions (platform.h:146,808; gic.c:18-19 default 2 for QEMU); DTB #1244 reservation text; docs/jetson-tcu.md and docs/pi5-baremetal-status.md exist.
- Missing topics: x86-64 column everywhere; Pi 5 custom TF-A armstub (`armstub=armstub8-2712.bin`, deploy/pi5/config.txt last line; tools/tfa-patches/); Jetson patched-BL31 vs stock (`JETSON_HW_TICK`, platform.h:170); EL per platform; per-platform build-option defaults (AI_SCHED, SETWAY_INVAL); `boot_source.h` / `boot_entry_supported`.
- Overlap with: docs/memory-map.md (memory tables), docs/uart-hardware.md (UART tables, Pi 5 UART notes :600-651 duplicate uart-hardware.md:257-363), docs/boot-sequence.md (PE header, DTB parser), docs/jetson-tcu.md, docs/pi5-baremetal-status.md.
- Numbers stated: "~80 bytes per boot" firmware entropy @ :251; `rng-seed=64 B, kaslr-seed=8 B` sample @ :328; DTB_MAX_BLOB_SIZE 2 MB @ :239; pi-5-1 memreserve 4 MB at 0x3fc00000 @ :215. Provenance partial (board named, no date/sha/firmware version beyond EEPROM name). None are performance numbers.
- Contradictions where the code may be the wrong side: none.
- Verdict: rewrite (M) — the DTB section (:181-308) is current and valuable; the per-platform tables, QEMU-vs-Jetson section and Pi 5 notes are stale or duplicated. Make this the single "platform matrix" doc (4 platforms × EL, entry, console, GIC, timer IRQ, RAM regions) and drop the duplicate tables in memory-map/uart-hardware/boot-sequence.

---

##### docs/uart-hardware.md (440 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360))
- Purpose / audience: UART register references and per-platform driver notes. Audience: developer.
- Stale or wrong claims:
  1. Pi 5 driver `uart_rp1_bitbang.c` @ docs/uart-hardware.md:22, :357, :423 → file does not exist (`ls kernel/drivers/uart_rp1_bitbang.c` fails); driver is `kernel/drivers/uart_rp1.c`, selected at CMakeLists.txt:789. Severity H (wrong file in a build snippet).
  2. "RX is bit-banged via GPIO RIO for reliability" @ :357 → RX polls PL011 FR.RXFE and reads DR (uart_rp1.c:257-285). Severity M.
  3. Jetson "Tegra186-UART | 0x03100000 | UARTA (debug console)" @ :23, :142, "debug console (UARTA) is exposed via USB-to-serial" @ :147, platform.h sample `UART_TYPE_NS16550`, `UART_BASE 0x03100000` @ :411-412 → `UART_TYPE_TEGRA`, `UART_BASE 0x0C280000` UARTC, TX direct, RX via TCU HSP mailbox 0x03C10000 (platform.h:102-103,134-135); UARTA on the 40-pin header is CBB-blocked (platform.h:99). Severity H.
  4. "Flag register reads crash: Reading UART_FR ... causes a data abort. The driver uses blind writes with a fixed delay" @ :313 and "Transmit (No Flag Polling)" code with 15000-iteration delay @ :345-353 → `uart_putc` polls `FR_TXFF` with a timeout (uart_rp1.c:222-226). Severity M.
  5. "FIFOs unreliable ... The driver disables FIFOs (LCR_H bit 4 = 0)" @ :315 and init sample `*uart_lcr = (3 << 5); // 8-bit, no FEN` @ :339 → `*uart_lcr = LCR_WLEN_8 | LCR_FEN;` (uart_rp1.c:200). Severity M.
  6. Pi 5 init sample writes GPIO15 FUNCSEL 4 directly @ :325-326 → contradicts the doc's own FUNCSEL sequencing section; the driver writes SYS_RIO (5), busy-waits 1000 iterations, then UART (4) (uart_rp1.c:175-187). Severity L.
  7. File Structure "uart_pl011.c # PL011 driver (QEMU, Pi 5)" with only two drivers @ :374-380 → four drivers: uart_pl011.c (QEMU), uart_rp1.c (Pi 5), uart_tegra.c (Jetson), uart_x86.c (x86-64) (CMakeLists.txt:788-794). Severity M.
  8. `UART_TYPE_RP1_BITBANG` @ :408 → `UART_TYPE_RP1` (platform.h:593). Severity L.
  9. Common interface listing (5 functions) @ :384-397 → uart.h also has `uart_try_getc`, `uart_irq_init`, `uart_irq_handler`, `*_unlocked`, `uart_vprintf`, `uart_snprintf`, `uart_vsnprintf` (kernel/include/uart.h:27-130). Severity L.
  10. Jetson "Minimal Initialization (Tegra/NS16550)" programs divisor and LCR @ :210-232 → Jetson build uses `UART_INIT_MODE 3` (raw; does not touch registers, uses the firmware's configuration) @ kernel/drivers/uart_tegra.c:107-114. Severity M.
  11. Section title "Tegra186-UART" and the claim that Jetson DLAB init is needed — fine as hardware reference, but "UARTC | Available" @ :144 is backwards (it is the only usable console). Severity M (same root as 3).
- Verified correct: PL011 register offsets and bits (match uart_rp1.c:49-79 and PL011 TRM); `dsb sy` before LSR reads, TCU branch `#ifdef TCU_RX_MBOX` (uart_tegra.c:214-216,228,254,276,293); RP1 GPIO addresses and FUNCSEL values (uart_rp1.c:36,78-79); FUNCSEL sequencing section @ :297-309 matches uart_rp1.c:167-187; Pi 5 IBRD 27 / FBRD 8 (uart_rp1.c:193).
- Missing topics: x86-64 16550 at I/O port 0x3F8 (kernel/drivers/uart_x86.c:1-6, platform.h:535); Jetson TCU RX mailbox protocol (platform.h:115-135; docs/jetson-tcu.md); UART IRQ numbers per platform (platform.h:52,106,536,611); UART RX IRQ path (`uart_irq_init/handler`); shell-over-telnet/TCP I/O is in shell_io_*, not UART (pointer only).
- Unverified suspicion: UARTD address. Doc says 0x03130000 @ :145; platform.h:110 comment says "UARTD: 0x031D0000". One of them is wrong; not resolved from code (neither is used).
- Overlap with: docs/platform-abstraction.md (UART tables and the whole "Raspberry Pi 5: Platform Notes" section), docs/pi5-baremetal-status.md (Pi 5 UART status), docs/jetson-tcu.md (Jetson console).
- Numbers stated: 50 MHz clock / 115200 baud @ :334; 1000-iteration FUNCSEL delay @ :304 (matches uart_rp1.c:186); 15000-iteration TX delay @ :351 (no longer in code). No performance figures.
- Contradictions where the code may be the wrong side: none.
- Verdict: rewrite (S-M) — register references are fine; every driver/file/behaviour statement for Pi 5 and Jetson must be redone from uart_rp1.c / uart_tegra.c; add x86. Could be merged with the platform matrix in platform-abstraction.md, keeping register tables here.

---

##### docs/pmu-bringup.md (124 lines, last touched 2026-05-15, e9c94d26 pmu: pmu probe shell + Jetson EL2 verification doc (#875) (#910))
- Purpose / audience: per-platform ARM PMU access status, `pmu probe` command, NSH/HPMN findings. Audience: developer / researcher.
- Stale or wrong claims:
  1. "Read by the per-op profile harness (`runtime/src/inference/engine.rs` after #871 lands) and the AI scheduler `cache_pressure` slot (`kernel/sched/ai/ai_state.c` after #872 lands)" @ docs/pmu-bringup.md:4-7 → both landed: engine.rs reads `slm_pmu_read_cycles` / `slm_pmu_read_event` (runtime/src/inference/engine.rs:282-309); ai_state.c feeds `pmu_get_cache_pressure_q16` into slot [c*6+2] (kernel/sched/ai/ai_state.c:70-71,100-106); #871 and #872 are CLOSED. Severity L.
  2. Jetson verification "hardware-verified 2026-05-15 ... jetson-nano-1" @ :38,44 and "stock NVIDIA BL31 ... on the BL31 revision present 2026-05-15" @ :107-124 → measured on the kexec-from-Linux boot (UEFI-direct arrived with PR #1085 / #26, later in 2026; ADR 0018). The verdict has not been re-stated for the UEFI-direct entry, where MDCR_EL2 starts from UEFI rather than Linux state. Severity M (claim may still hold; provenance predates the only supported boot path).
  3. "Per-CPU init: ... from `secondary_init` on each secondary after `timer_percpu_init`" @ :21-23 → call is in `secondary_init` (kernel/sched/smp.c:356 timer_percpu_init, :367 pmu_enable_self) — correct; primary at kernel/src/main.c:523 after timer_init — correct. No issue.
  4. "Both fixed in commit `1fa7aac2` on the #874 branch" @ :103 — a branch commit sha, not a main sha; minor provenance gap. Severity L.
- Verified correct: six event encodings (kernel/include/pmu.h:50-55); HPMN/NSH/LC sequence (pmu.h:61-76); `pmu` command `pmu [probe [<iters>]]` (kernel/src/shell.c:202); kernel/tests/test_pmu.c exists; tools/tfa-patches/0004-SLM-OS-Jetson-IRQ-routing-patches.patch exists.
- Missing topics: the `slm_pmu_*` FFI used by the profile harness and the per-op profile output (#871); the cache_pressure EWMA (#872) and its consumers; x86-64 (no PMU support, should say so).
- Overlap with: help text in kernel/src/help.c:1643 (pmu); docs on the AI scheduler state vector.
- Numbers stated: Pi 5 cycle delta 551536, INST_RETIRED 600108, MEM_ACCESS 200021, BR_MIS_PRED 9 @ :58-61; Jetson cycle delta 500340, INST_RETIRED 600036, MEM_ACCESS 199990, STALL_BACKEND 416794 vs Pi 5 213855 @ :76-79; "~10% fewer cycles", "2× more backend-stall" @ :83-85. Provenance partial: date (2026-05-15) and board given; missing sha/image, clocks (Jetson cluster NDIV not pinned before #1053; nano-1 is the non-Super flash), boot path (kexec). The Pi 5 STALL_BACKEND 213855 figure is cited but absent from the Pi 5 output block. These are microbenchmark sanity numbers, not headline numbers.
- Contradictions where the code may be the wrong side: none.
- Verdict: keep (S edit) — update the "after #871/#872 lands" wording, mark the Jetson verification as kexec-era and re-run `pmu probe` on a UEFI-direct boot to restate it.

---

##### docs/api/kernel.md (849 lines, last touched 2026-04-26, 9c056bb0 shell: group + alphabetize `help` output, fix kprintf %llu)
- Purpose / audience: C kernel API reference (tasks, scheduler, policies, IPC, timer, SMP, PMM, VMM, UART, FFI, components). Audience: developer.
- Sampling: all 128 function names in the doc's code blocks were checked against kernel/include (script); every one is declared. Signatures sampled in detail (≥25): task_create, task_create_with_priority, task_create_user (task.h:398,410,484), task_set_affinity/get_affinity/set_priority/get_priority/get_effective_priority/set_deadline/get_deadline/destroy/set_cleanup (task.h:620-709), scheduler_* (sched.h:80-204), sched_isolate_core etc. (sched.h:257-292), sched_* policy functions (sched_policy.h:103-143), msg_queue_*/msg_send*/msg_recv/ipc_* (ipc.h:168-389), shared_buffer_* (ipc.h:315-376), timer_* and sleep_* (timer.h:28-101), smp_init/psci_* /secondary_init (smp.h:138-186), pmm_* (pmm.h:71-229), vmm_* (vmm.h:301-636), uart_* (uart.h), slm_* FFI (slm_ffi.h:41-221,1143,1209), component_* (component.h:117-300). Constants checked: CPU_AFFINITY_ANY and priority values (task.h:17-24), task states (task.h:57-60), IPC_* codes (ipc.h:30-36), MSG_PRIO_* and starvation threshold 8 (ipc.h:61-72), SHM_* flags (ipc.h:272-277), VMM_FLAG_* / VMM_FLAGS_* (vmm.h:237-280), struct per_cpu (smp.h:53-67), 2 MB shared-buffer rounding (ipc.h:307), >32-page TLB fallback (vmm.c:1119). All match except:
- Stale or wrong claims:
  1. "Block sizes ... from 4 KB (order 0) to 1 GB (order 18)" @ docs/api/kernel.md:502 → order 19, 2 GB (kernel/include/pmm.h:55). Severity M.
  2. `extern void switch_to(struct task *old, struct task *new);` @ :200 → `extern struct task *switch_to(struct task *old, struct task *new);` returning the task switched away from (kernel/include/sched.h:224-233). Severity M.
  3. `struct sched_policy_ops` listing @ :213-219 lacks `bool has_gpu_backend` (kernel/include/sched_policy.h:30-97); `init`/`shutdown` documented as plain hooks but header says "May be NULL". Severity L.
  4. "Built-in policy: sched_policy_heuristic ... AI policies (MLP, PPO)" @ :258 → header names ai_hailo as a shipped policy too (sched_policy.h comment at has_gpu_backend: "heuristic, ai_ppo, ai_hailo"); `CONFIG_AI_SCHEDULER` is on by default for Pi 5 and Jetson (CLAUDE.md build section). Severity L. Scheduler section is in-flight with #1365/scheduler.md — deferred.
  5. VMM: "2-level tables (L1 -> L2 blocks) for 2 MB mappings" @ :558 and "vmm_init ... After this call, all code runs at virtual addresses" @ :563 → kernel stays identity-mapped at low VA (vmm.h:50; vmm.c:2066-2071); user pages are 4 KB L3 leaves (`vmm_user_map_page`, vmm.h:512). Severity M.
  6. `cpu_logical_id` listed under `smp.h` @ :468-471 → declared in kernel/include/preempt.h:109. Severity L.
  7. UART "Implementation selected at compile time: PL011 (QEMU, Pi 5) or Tegra186-UART (Jetson Orin Nano)" @ :635 → Pi 5 uses uart_rp1.c (`UART_TYPE_RP1`), x86-64 uses uart_x86.c (CMakeLists.txt:788-794). Severity L.
  8. `slm_gpu_sync_for_cpu` "Invalidate CPU caches ... (DC IVAC)" @ :771 — per docs/memory-map.md:369 the tree records A76/A78AE execute DC IVAC as DC CIVAC; not verified against the implementation, listed as a suspicion only.
  9. "Output functions are spinlock-synchronized" @ :635 — lock statement, deferred (#1365).
- Missing topics: user-space VMM API (`vmm_create_user_l1`, `vmm_destroy_user_l1`, `vmm_user_addrspace_switch`, `vmm_user_map_page`, `vmm_user_unmap_range`, ASID alloc/free; vmm.h:400-549); PMM additions (`pmm_alloc_pages_low`, `pmm_user_reserve_*`, `pmm_verify_free_lists`, pmm.h:102-261); task sleep queue/wake API (task.h:536-590); `vmm_invalidate_tlb_asid*`; spinlock.h / pi_mutex.h (deferred #1365); ncmem.h, kbuf.h, cache.h (DMA maintenance), preempt.h, boot_source.h, shell registration API; x86-64 notes beyond `cpu_id`.
- Overlap with: docs/mmu.md (VMM/TLB), docs/memory-map.md (PMM), docs/scheduler.md and docs/smp.md (scheduler, SMP), docs/api/syscalls.md (task_create_user), runtime FFI docs (slm_ffi.h section).
- Numbers stated: none performance-related (2 s direct-send ack timeout @ :832, 256-byte swap state @ :815 — interface constants).
- Contradictions where the code may be the wrong side: none found.
- Verdict: keep with S-M edit (accurate for ~95% of entries; fix the listed items, add the user-VMM and PMM additions); scheduler/policy/lock subsections deferred (#1365).

---

##### docs/api/syscalls.md (356 lines, last touched 2026-11-05, 3f87a2e9 Jetson: don't inherit PAN from Linux across kexec (#1123))
- Purpose / audience: EL0 syscall ABI, table, handlers, trap frame, pointer validation. Audience: developer.
- Sampling: all syscall numbers 0-9 checked against kernel/include/syscall.h:22-32 and the dispatch table kernel/src/syscall.c:357-367; every handler body read (syscall.c:47-390); user stubs (kernel/include/user_syscall.h:16-129); trap frame (kernel/include/trap.h:17-63); dispatch path (kernel/arch/arm64/exceptions.c:564-580, vectors.S:481); SPSR_EL0T (syscall.h:52).
- Stale or wrong claims:
  1. "The current implementation defines 7 syscalls" @ docs/api/syscalls.md:5, "x8 | Syscall number (0--6)" @ :21, table 0-6 @ :38-46, "`SYS_MAX` (7)" @ :48, :310, dispatch table with 7 entries @ :321-329 → 10 syscalls: `SYS_TOUCH_BLOCK 7` (#123), `SYS_MMAP 8`, `SYS_MUNMAP 9`, `SYS_MAX 10` (syscall.h:29-32; syscall.c:365-367). Severity H.
  2. Stub signature list @ :228-237 lacks `void *sys_mmap(void *hint, uint64_t len, int prot, int flags)` and `int sys_munmap(void *addr, uint64_t len)` (user_syscall.h:68,82); no user stub for SYS_TOUCH_BLOCK. Severity M.
  3. SYS_SEND: "Validates the topic and data pointers, then calls msg_router_publish()" @ :105-106 → topic must have a NUL within `MSG_ROUTER_TOPIC_LEN`, and data must be non-empty with `data[len-1] == '\0'` (syscall.c:106-117). The usage example `sys_send("status", "ready", 5)` @ :217 therefore returns -1 ('y' is not NUL); correct call passes 6. Severity M (example fails as written).
  4. SYS_RECV: "Validates the `buf` pointer" @ :127 → also validates `topic_out` over MSG_ROUTER_TOPIC_LEN (syscall.c:134-135). Severity L.
  5. SYS_INFER: "Run inference on a loaded ONNX model" — validation also rejects `in_len/out_len > UINT32_MAX/4` (syscall.c:170-171); otherwise matches. Severity L.
  6. Trap frame "The assembly allocates 272 bytes on the stack (`TRAP_FRAME_ALLOC`)" @ :268-269 → `TRAP_FRAME_ALLOC 800` (GPRs + ELR/SPSR + pad + q-regs + FPCR/FPSR; kernel/include/trap.h:29-33, vectors.S:146). Severity M.
  7. "transitions from EL0 to EL1 ... ESR_EL1 ... ELR_EL1" @ :25-32, :257, :347 → on Pi 5 and Jetson exceptions are taken to EL2 (HCR_EL2.TGE=1, boot.S:695,846-849); user_entry.S uses `KERN_ELR/KERN_SPSR` which resolve to elr_el2/spsr_el2 there (kernel/arch/arm64/user_entry.S:9). EL1 is right only on QEMU. Severity M.
  8. Fault Handling: "If a syscall handler triggers a synchronous fault (e.g. accessing an unmapped address from a bad user pointer) ... The kernel logs the fault and terminates the offending task" @ :336-338 → a fault inside a syscall handler is taken at the kernel EL by `el1_sync_handler`, which states "Every EL1 synchronous exception ends in a dump and a halt" (kernel/arch/arm64/exceptions.c:279-321, halt at :266) — the CPU halts or PSCI-offlines; only faults raised at EL0 go to `handle_user_fault` (exceptions.c:530,579). Severity H (misstates the safety property; with `validate_user_ptr` accepting any address, a bad pointer stops the CPU).
  9. "Last updated: April 2026" @ :356 while edited 2026-11-05. Severity L.
- Verified correct: validate_user_ptr behaviour list @ :285-295 (syscall.c:40-65, #29 OPEN); SYS_EXIT/YIELD/SLEEP/LOG semantics, 256-char log cap (syscall.c:71-95,182-202); invalid-number diagnostic print (syscall.c:374-378); struct trap_frame field list and 264-byte C size (trap.h:32,47-60); SPSR_EL0T 0x0 (syscall.h:52); EC 0x15 dispatch (exceptions.c:572).
- Missing topics: SYS_TOUCH_BLOCK (x0 block_index, x1 pool_id, x2 generation → `rust_model_touch`, syscall.c:330-352); SYS_MMAP/SYS_MUNMAP (PROT_* flags, MAP_ANONYMOUS, 64 MB per-call cap `SYS_MMAP_MAX_LEN_BYTES`, user mmap window, unmap-invalidate-free order from #1070; syscall.h:33-49, syscall.c:221-320); PAN state and direct user-pointer reads (#1079, #29; CLAUDE.md "SPAN/PAN Boot Invariant") — the commit that last touched this doc was about PAN but the doc does not explain it; FP/SIMD state saved in the trap frame; x86-64 (no EL0 syscalls; user_syscall.h is aarch64-only — state it); the user/ directory (user/hello, user/user.ld) as the example program.
- Overlap with: docs/api/kernel.md (task_create_user), docs/mmu.md (#1070 unmap order).
- Numbers stated: none performance-related.
- Contradictions where the code may be the wrong side: claim 8 — the doc states the intended property (bad user pointer in a syscall kills the task, not the kernel). The code halts the CPU. Candidate issue (related to open #29 "User/Kernel Privilege Separation"); either the doc must say "halts" or an exception-fixup path for syscall user accesses is needed.
- Verdict: rewrite (M) — table, stubs, frame size, EL and fault sections all need redoing; descriptions of syscalls 0-6 can be kept with small fixes.

---

#### Lock-related sections (deferred, #1365)
- docs/platform-abstraction.md:637 (spinlocks before MMU, `spinlock_hw_enabled`): consistent with CLAUDE.md; not re-verified.
- docs/api/kernel.md:635,645,655,667 (UART output "spinlock-synchronized", unlocked variants): `uart_puts_unlocked`/`uart_printf_unlocked` exist (uart.h:78,104); lock semantics not judged.
- docs/api/kernel.md has no spinlock.h / pi_mutex.h section at all (missing, deferred).

#### Area summary
- Counts by verdict: keep 2 (pmu-bringup.md S edit; api/kernel.md S-M edit, scheduler/lock parts deferred #1365); rewrite 6 (boot-sequence.md M, memory-map.md M, mmu.md M, platform-abstraction.md M, uart-hardware.md S-M, api/syscalls.md M); merge candidates: the platform tables in memory-map/uart-hardware/boot-sequence into one platform matrix in platform-abstraction.md; archive 0.
- Five most harmful stale claims:
  1. Jetson console given as UARTA 0x03100000 (40-pin header, "debug console") in boot-sequence.md:484, memory-map.md:107,144, platform-abstraction.md:59,545,560,588, uart-hardware.md:23,142,147,412 → UARTC 0x0C280000 via USB-C TCU; UARTA is CBB-blocked (platform.h:93-103).
  2. syscalls.md says 7 syscalls (0-6, SYS_MAX 7) → 10 with SYS_TOUCH_BLOCK/SYS_MMAP/SYS_MUNMAP (syscall.h:29-32); plus "a faulting syscall terminates the task" when the kernel actually halts the CPU (exceptions.c:287).
  3. mmu.md VA layout (kernel running at 0xFFFF_FF80_..., TTBR1-only, "no user space yet", EPD0 set) → kernel runs identity-mapped in shared TTBR0=TTBR1, per-task TTBR0 user space with ASIDs (vmm.h:50-65,198-213,400-485).
  4. uart-hardware.md's Pi 5 driver `uart_rp1_bitbang.c` with bit-banged RX, no FR polling and FIFOs disabled → `uart_rp1.c`, FR polling, FIFOs enabled (uart_rp1.c:200,222-285).
  5. memory-map.md Jetson/Pi 5 maps (CUDA GPU carve-out, NVIDIA memory APIs; Pi 5 UART at 0x107D001000) → hard-coded three Jetson RAM regions around OP-TEE (pmm.c:1636-1665), SLM-OS's own GA10B driver, Pi 5 console at 0x1F00030000 (platform.h:594).
- Numbers the target docs should state that no doc in this area provides with complete provenance (benchmark-campaign gaps):
  - Boot time per platform (power-on/firmware handoff → `slmos>` prompt, and kernel_main → shell) for QEMU, Pi 5, Jetson UEFI-direct (with and without the cold GA10B/PCIe C8/camera bring-up), x86-64. None anywhere in these docs.
  - Jetson EFI stub costs: pre-relocation copy + BSS clear with caches on vs the caches-off fallback (CLAUDE.md says the fallback "takes seconds"; no measured figure with sha/board).
  - Usable RAM / PMM free pages after boot per platform (`pmm_dump_stats` output) — memory-map.md gives only "4-8 GB" estimates; CLAUDE.md's "~6.7 GB usable across 3 regions" for Jetson has no measured provenance in docs.
  - PMU probe figures re-measured on UEFI-direct Jetson with pinned NDIV (#1053) and image sha; Pi 5 STALL_BACKEND with output shown.
  - Syscall round-trip latency (SVC → handler → ERET) and context-switch cost per platform — no figure in api/ docs.
  - TLB shootdown / `vmm_invalidate_tlb_range` cost vs full flush (the 32-page threshold at vmm.c:1133 is a heuristic with no measurement).
  - Pi 5 EMMC2 ~50 ms settle (boot-sequence.md:380) — a code-comment figure with no measurement record.

### Area C2: kernel services

Repo HEAD a0f8ef54 (2026-12-06). All line numbers below are at that HEAD.
Read-only audit; nothing in the repo was changed.

---

##### docs/ipc.md (461 lines, last touched 2026-11-04, 60698898 Retire the Capstone milestone from planning; point issue tracking at Backlog/Icebox (#1102))
- Purpose / audience: C IPC API (message queues, shared buffers) plus the Rust message router contract. Developer.
- Stale or wrong claims:
  1. "Message queues support 8 priority levels (0-7)" @ docs/ipc.md:136, the 0..7 diagram @ :139-150, "each queue maintains 8 separate ring buffers" @ :189-193 → there are 4 levels: `MSG_PRIO_LOW 0 … MSG_PRIO_URGENT 3`, `MSG_PRIO_COUNT 4` @ kernel/include/ipc.h:61-65. **H** (API misdescribed).
  2. Priority constant table `MSG_PRIORITY_HIGHEST/HIGH/NORMAL/LOW/LOWEST` with values 7/6/4/2/0 @ docs/ipc.md:169-175, "Standard msg_send() uses default priority (4)" @ :160-161 → constants are `MSG_PRIO_LOW/NORMAL/HIGH/URGENT` = 0/1/2/3 and msg_send uses `MSG_PRIO_NORMAL` (=1) @ kernel/include/ipc.h:61-65, :111-112. Code written from the doc will not compile. **H**.
  3. Starvation threshold "After 16 consecutive high-priority messages" @ docs/ipc.md:181 and "If starvation_counter >= 16" @ :203 → `MSG_STARVATION_THRESHOLD 8` @ kernel/include/ipc.h:72. **M**.
  4. Internal struct sketch `struct ring_buffer priority_rings[8]; total_pending; starvation_counter` @ docs/ipc.md:192-196 → real struct has one `buffer` of `total_capacity * msg_size`, `struct prio_buffer` per level, `total_count`, capacity split `capacity/MSG_PRIO_COUNT` @ kernel/include/ipc.h:102-130. **M**.
  5. Flags `SHM_GPU_ACCESSIBLE` "(future)" @ docs/ipc.md:265 and Phase 4+ "GPU buffer sharing (`SHM_GPU_ACCESSIBLE` fully implemented)" @ :455 → shared_buffer_create already routes `SHM_GPU_ACCESSIBLE` to `gpu_alloc()` when `gpu_available()`, sets `gpu_backed` @ kernel/ipc/ipc.c:631-648, kernel/include/ipc.h:301. **M**.
  6. "Blocking semantics — Sleep/wake for efficiency (no busy-waiting)" @ docs/ipc.md:46 → only infinite waits block; timed waits poll with `yield()` @ kernel/ipc/ipc.c:95-99. **L**.
  7. Limitation 1 "Kernel address space only — All tasks share kernel mappings. Future phases may add per-task user space." @ docs/ipc.md:351 → EL0 user tasks with per-task mappings exist (`SYS_MMAP`/`SYS_MUNMAP` @ kernel/include/syscall.h:30-31; `usertest`/`userelf`/`mmaptest` shell verbs @ kernel/src/shell.c:150-155). Whether shared buffers map into EL0 is unverified; the blanket statement is stale. **L**.
  8. Footer "Last updated: December 2025" @ docs/ipc.md:461 while the router section cites #948/#867 (2026). **L**.
- Missing topics: `msg_queue_stats()` / `ipc_get_stats()` (kernel/include/ipc.h:249-257); `shared_buffer_phys_addr()` (:376); `MSG_QUEUE_MAX_CAPACITY 65536` (kernel/ipc/ipc.c:21); pi_mutex lives beside it (kernel/ipc/pi_mutex.c) with no doc pointer; the `ipc` shell verb and `/sys/ipc`.
- Overlap with: docs/shell.md "Message Router Command"; docs/ffi.md "Message Router (Rust → C FFI)"; docs/component-isolation.md (SYS_SEND/RECV).
- Numbers stated: 64-byte default message (:11, matches config.h:58); 2 MB shared-buffer rounding (:216, matches ipc.c:619-620); config table @ :361-364 all match kernel/include/config.h:58-63; ACK_TIMEOUT_SECS 5 s (:426, matches runtime/src/msg_router.rs:32). Spec constants, not measurements; no performance numbers.
- Contradictions where the code may be wrong: none found; the doc's 8-level design reads as an earlier design, not a spec the code missed.
- Verdict: **rewrite** (M, 1-2 h) — priority section is wrong end to end; router section is current and can stay.

##### docs/vfs.md (366 lines, last touched 2026-11-07, c69438a2 Qwen2.5-1.5B end to end on Jetson after a UEFI-direct boot (#475))
- Purpose / audience: VFS namespace, virtual files and mount API. Developer.
- Stale or wrong claims:
  1. `int vfs_mount(const char *path, const struct vfs_fs_ops *ops, void *ctx);` / `int vfs_unmount(const char *path);` @ docs/vfs.md:209-210 → `struct vfs_node *vfs_mount(...)` returning the node (NULL on error) and `int vfs_unmount(struct vfs_node *mnt)` @ kernel/include/vfs.h:227-238. **M**.
  2. Directory tree @ docs/vfs.md:17-33 omits `/sys/model` (listed later @ :70) and the second mount `/boot/models` → `vfs_mount(BOOT_MODELS_VFS_DIR …)` @ kernel/src/boot_models.c:251, `BOOT_MODELS_VFS_DIR "/boot/models"` @ kernel/include/boot_models.h:35. **M** (the SLM model path readers need is missing).
  3. `/sys/cpus` sample "cores: 4" @ :54 → field is `count:` @ kernel/src/vfs.c (read_sys_cpus). `/sys/ipc` sample "total_sent/total_recv" @ :66-67 → `msgs_sent:`/`msgs_recv:` (read_sys_ipc). **L**.
  4. `vfs_init` "Creates root directory and standard mount points (`/sys/`, `/proc/`, `/components/`)" @ :149 — those are virtual dirs, not mount points; `/mnt/files` is mounted from main.c:580-607. **L**.
  5. Test command `make BUILD_DIR=/c/temp/slmos-build test` @ :361 → Windows-host path from the old build host; the Makefile default is `BUILD_DIR := build` @ Makefile:202 and the documented command is `make test` (CLAUDE.md). **L**.
  6. "Status: Implemented (Phase 4)" @ :13; "Created: December 2025" with no update line @ :366. **L**.
- Missing topics: `/boot/models` (ADR 0002, kernel/src/boot_models.c); `vfs_get_mount_ctx()` used for writes (kernel/include/vfs.h:309) — the doc says nothing about how writes reach LittleFS; `VFS_MAX_*` table is correct (vfs.h:15-26).
- Overlap with: docs/filesystem.md (Mount API, Directory Structure, Shell Access all repeated nearly verbatim); docs/shell.md "Filesystem Commands" (same `/sys` example).
- Numbers stated: VFS_MAX_PATH 128 / NAME 64 / CHILDREN 16 / OPEN_FILES 8 @ :136-139 — match vfs.h. Sample memory figures (1048576 kB) are illustrative, no provenance needed.
- Contradictions where the code may be wrong: none.
- Verdict: **merge into docs/filesystem.md** (S-M) — one storage doc (VFS + LittleFS + /boot/models) removes the triplicated mount/shell sections.

##### docs/filesystem.md (533 lines, last touched 2026-04-26, 9ad83d6d Update filesystem persistence documentation)
- Purpose / audience: block device layer, RAM disk, LittleFS wrapper, persistence on boot FAT. Developer.
- Stale or wrong claims:
  1. RAM disk default "Block count 256 | 1MB total capacity" @ docs/filesystem.md:113-118 and "Create a 1MB RAM disk" @ :106 → `RAMDISK_DEFAULT_BLOCK_COUNT = RAMDISK_DEFAULT_MB * 256` @ kernel/include/ramdisk.h:25-26 with `RAMDISK_DEFAULT_MB` 64 on Jetson, 32 elsewhere @ kernel/include/config.h:251-256. **H** (Jetson's `/mnt/files` is this RAM disk; capacity off by 64x).
  2. `LFS_SLM_CACHE_SIZE 256` and `LFS_SLM_LOOKAHEAD_SIZE 16 (tracks 128 blocks)` @ :158-159 → 4096 and 1024 (tracks 8192 blocks) @ kernel/include/littlefs_slm.h:38,46. **M**.
  3. `int littlefs_mount_at(...)` and the int-returning `vfs_mount`/`vfs_unmount(const char *path)` @ :242-246 → `struct lfs_mount *littlefs_mount_at(...)` @ kernel/include/littlefs_vfs.h:42; vfs_mount/unmount as in vfs.md item 1 (kernel/include/vfs.h:227-238). **M**.
  4. "Future Extensions — eMMC/SD Card Support … Example for Jetson eMMC" @ :480-494 → an SD driver exists and backs the persistent store: `sdhci_create_bcm2712()` (Pi 5) / `sdhci_create_qemu_pci()` (QEMU) @ kernel/src/boot_media.c:35-40, kernel/drivers/sdhci.c. **M**.
  5. Persistence described as platform-neutral ("preferably from 0:/slmstore/files.lfs") @ :362-369 → boot media exists only on Pi 5 and QEMU; every other platform (Jetson, x86-64) returns NULL @ kernel/src/boot_media.c:35-41, so `/mnt/files` on Jetson is always the RAM disk and nothing persists. **H** for lab operators (files uploaded to a Jetson vanish at reboot; the doc never says so).
  6. df sample "256 blocks / 1024K" @ :310-313 → persistent image default is 8 MB (`PERSISTENT_LFS_DEFAULT_BYTES` @ kernel/drivers/persistent_lfs_store.c:24 = 2048 blocks). **L**.
  7. Expected test output "Tests: 15 Passed: 15" @ :436-456 → test_littlefs.c now has 35 `test_*` functions (grep count). **L**.
  8. Build command `make BUILD_DIR=/c/temp/slmos-build test` @ :433 (as vfs.md item 5). **L**.
  9. "Last updated: April 2026 — file paths and APIs verified against current source" @ :533 — the verification claim is false for the items above. **L**.
- Missing topics: delta/backup/tmp files of the persistent store (`files.lfs.delta`, `.bak`, `.tmp` @ kernel/drivers/persistent_lfs_store.c:17-21); `persistent_lfs_store_suspend_sync/resume_sync` (main.c:665-669); `/boot/models` (boot_models.c); per-platform availability table; `blkdev_dump_info()` (blkdev.h:162).
- Overlap with: docs/vfs.md (Mount API, vfs_fs_ops, directory tree, shell examples); docs/contracts/device-file-contract.md (persistence semantics and autoload store repeated @ :360-384); docs/shell.md file-command examples.
- Numbers stated: RAM disk 1 MB (wrong, item 1); LittleFS "~10KB code size" @ :140 (no provenance, none); cache/lookahead (wrong, item 2); 15 tests (stale). No measurements.
- Contradictions where the code may be wrong: none.
- Verdict: **rewrite** (M) and absorb vfs.md — storage doc with a per-platform table (Pi 5/QEMU persistent, Jetson/x86 RAM).

##### docs/ffi.md (787 lines, last touched 2026-12-05, 5e95d1b1 SLM: hybrid ops record their backend; sessions open through choose_path (#1349, #1362) (#1370))
- Purpose / audience: C/Rust FFI boundary, conventions and function catalog. Developer.
- Stale or wrong claims:
  1. Overview "Rust runtime: Higher-level components (future: model loading, inference scheduling)" @ docs/ffi.md:9 → Rust already does model loading, inference, batching, eviction and the SLM engine (`rust_model_load`, `rust_slm_load`, `rust_slm_prompt`… exported from runtime/src; 247 `extern "C" fn` definitions in runtime/src). **M** (misleads a new reader about what Rust does).
  2. Function catalog covers a fraction of the boundary: of 247 `extern "C" fn` symbols defined under runtime/src, 174 do not appear anywhere in ffi.md, including the whole SLM engine family (`rust_slm_load`, `rust_slm_session_open`, `rust_slm_prompt_ex`, `rust_slm_stop`, `rust_slm_gpu_*`, `rust_slm_golden_*` …), the eviction family (`rust_eviction_policy_set`, `rust_eviction_blob_*` …), model lifecycle (`rust_model_pin/unpin/swap/share_weights` …), `msg_router_publish_nowait/_priority/_reliable/_from`, `msg_router_flow_control_stats/reset`, and the GPU-program `slm_prog_*` calls. **H** (the doc presents itself as "Available FFI Functions").
  3. Syscall section "Seven syscalls are defined (SYS_EXIT through SYS_LOG)" @ :775 → ten: adds `SYS_TOUCH_BLOCK 7`, `SYS_MMAP 8`, `SYS_MUNMAP 9`, `SYS_MAX 10` @ kernel/include/syscall.h:22-32. **M**.
  4. "Future Extensions: GPU command submission (requires GSP firmware); Inference scheduling (request queuing, batching)" @ :779-781 → GA10B command submission works without GSP (cold bring-up #1088, `slm_prog_*`, `slm_gpu_run_mnist` exports) and batching is already documented in the same file @ :404 ("Dynamic Batching FFI"). **M**.
  5. `slm_gpu_sync_for_cpu` "Invalidate CPU caches (DC IVAC)" @ :763 → it calls the GPU driver's sync with a `gpu_buffer_t` (kernel/src/slm_ffi.c:232-240); the cache helpers it reaches use DC CIVAC for invalidate (kernel/CLAUDE.md "cache.h helpers", kernel/include/cache.h). The DC IVAC wording is unverified at minimum. **L**.
  6. "These map directly to C `#define` constants in `vmm.h`" @ ~:172 (Flags section end) — flags table; not re-verified line by line. Listed as unverified suspicion below rather than here.
  7. Footer "Last updated: April 2026" @ :787 although #1349 content (Dec 2026) is present. **L**.
- Missing topics: SLM engine FFI (runtime/src/slm, `rust_slm_*`); GPU program FFI (`slm_prog_*`, ADR 0003, docs/design/slm-gpu-program.md); eviction FFI; PMU/irq helpers `slm_pmu_read_cycles`, `slm_irq_save/restore`; x86 SSE helpers `slm_sse_*`; `slm_vfs_pread`. Recommendation: generate the catalog from `kernel/include/slm_ffi.h` and the Rust exports, or point to the headers instead of listing.
- Overlap with: docs/component-isolation.md (syscalls); docs/ipc.md (router); docs/design/slm-integration.md (SLM FFI, not audited here); docs/contracts/runtime-blob-formats.md (XGB wire format).
- Numbers stated: `RustGpuInfo` offsets 112 / size 128 @ :545-549 (layout facts, pinned by const asserts per the doc; not re-verified); "rust_init returns 42" (:229). No performance numbers.
- Contradictions where the code may be wrong: none.
- Verdict: **rewrite** (L, >3 h if the catalog is kept by hand; M if the catalog is replaced by header pointers plus conventions).

##### docs/lua.md (472 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: Lua REPL and `slm.*` bindings. Developer / researcher (scripting experiments).
- Stale or wrong claims:
  1. Script size "~16 KB (… the buffer lives on the shell task's 64 KB stack)" @ docs/lua.md:84-85 and Limitation "~16 KB script size limit … on-stack buffer (16 KB today)" @ :445 → the script buffer is a 32768-byte PMM allocation (limit 32767 bytes), moved off the stack for #601 @ kernel/src/lua_slm.c:5080-5106; task stacks are 256 KB (`STACK_SIZE 0x40000UL` @ kernel/include/config.h:27). **M**.
  2. Limitation "No `msg_subscribe` yet … cannot register a Lua callback" @ :454-457 → `msg_subscribe`/`msg_unsubscribe`/`msg_drain` are registered @ kernel/src/lua_slm.c:4752-4832 (slm_lib_safe) and documented in the table @ :137-139 of the same doc. **M** (self-contradiction).
  3. Limitation "No Lua-defined tasks … `slm.task_create(fn)` / `slm.task_kill(id)` … not been implemented" @ :458-461 → `task_create`, `task_kill`, `task_set_priority`, `task_pin`, `task_migrate` registered in slm_lib_admin @ kernel/src/lua_slm.c:4833-4905, and documented @ :157-161. **M**.
  4. Future "`slm.model_load(path, name)` … today only the built-in MNIST model can be loaded from Lua" @ :468-469 → `model_load`, `model_swap` registered (slm_lib_admin) and documented @ :201-202. **M**.
  5. `slm.sched_model_stage(kind, path)` @ :153 → the registered name is `sched_model_load` (no `sched_model_stage` in kernel/src/lua_slm.c:4833-4905). A script following the doc gets "attempt to call a nil value". **H** for script authors.
  6. `slm.sched_model_status(kind)` @ :152 and `slm.eviction_model_status(kind)` @ :184 carry no "Admin surface only" note → both are registered only in `slm_lib_admin` (kernel/src/lua_slm.c:4833-4905), so they are nil under plain `lua`. **M**.
  7. Future "`slm.msg_subscribe` … `slm.task_*` … `slm.model_load`" @ :465-469 — all three exist (items 2-4). **L**.
- Missing topics (registered in kernel/src/lua_slm.c:4752-4905 but absent from lua.md and shell.md): `uptime_us`, `sched_decision_rate`, `latency_histogram`, `gpu_use_get`, `gpu_use_status`, `gpu_use_set`, `eviction_decision_rate`, `inference_rate`, `telemetry_publish`, `telemetry_subscribe`, `telemetry_unsubscribe`, `telemetry_stats`, `model_engines`, `model_meta`, `model_infer_file`, `model_launch`, `model_preload`, `model_preload_wait`, `gpu_run_mnist`, `gpu_set_mnist_input`, `gpu_set_mnist_input_fill`, `sched_model_load` (doc calls it stage), `sched_aitrace_start/stop/clear/dump/stats` (documented only in docs/sched-trace-format.md), `shell_exec`, `http_get`, `telemetryd_start/stop/kick/status/sessions`. `read_line` is mentioned in prose but has no table row. `slm.telnetd_*` are documented only in docs/shell.md:874-887. There are no Lua bindings for the language model (`slm prompt` etc.) — worth stating explicitly given the module is named `slm`.
- Overlap with: docs/shell.md "Lua bindings" (telnetd); docs/sched-trace-format.md "Lua control"; docs/jetson-camera-imx219-driver-notes.md (camera); docs/demo.md (Hailo demo).
- Numbers stated: Lua heap 1 MB @ :431 (matches `LUA_HEAP_SIZE` kernel/src/lua_stubs.c:279); MNIST ONNX 26 KB @ :195 (models/test/mnist.onnx is 26143 B, matches); camera frame 1640×1232 RAW10, 2.5 MB @ :327; Hailo slots 4; batch defaults 8 / 5000 µs. Specs, not measurements; none need benchmark provenance.
- Contradictions where the code may be wrong: inverse-trig stubs return 0.0 (`asin/acos/atan` @ kernel/src/lua_stubs.c:898-901) — documented honestly @ :450-453 as a limitation; flag as an issue candidate (silent wrong math), not a doc error.
- Verdict: **rewrite** (M) — tables are mostly right; Limitations/Future sections contradict the tables and the binding list is ~35 entries short.

##### docs/shell.md (1030 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: shell command reference, multi-session TCP shell, implementation notes. Developer / lab-operator.
- Command-table diff (source: `builtin_commands[]` @ kernel/src/shell.c:85-235 with platform gates; externals: net_commands[] @ kernel/src/net_shell.c:1112-1130, lua_commands[] @ kernel/src/lua_shell.c:121-125, kernel_commands[] @ kernel/src/kernel_cmd.c:500-509, hailo @ kernel/ai_accel/hailo/hailo_shell.c:2007, x86 `pci` @ kernel/arch/x86_64/pci.c:485, x86 `gpu` @ kernel/arch/x86_64/nvidia_gpu.c:650). 104 registered command names in total across all platform builds.
  - **Documented but not registered:** none. Every command name in shell.md exists.
  - **Registered but absent from shell.md entirely (31):** `xget-bin`, `xput-bin`, `canary`, `rng`, `mmaptest` (non-x86), `slm` (the SLM command; only a passing mention of `slm stream`/`slm xload` @ :840), `userelf`, `usertest` (non-x86), `dtb-dump`, `emmc-bringup` (Pi 5), `imx219`, `nvcsi`, `c8`, `pmu` (non-x86), `rcediag`, `csidiag`, `camstate`, `clocks`, `cdcdiag` (Jetson), `mboxclk` (Pi 5), `bulk`, `iperf3`, `iperf3d`, `adduser`, `deluser`, `passwd`, `sshd`, `whoami` (NET_SSHD), `admin`, `pci` (x86-64). (`infer` has table rows but is missing from the help listing.)
  - **Only a one-line help-listing entry, no description or subcommands (18):** `put`, `xput`, `eviction`, `sleep`, `bpmp`, `diag`, `hspdiag`, `macbdiag`, `pcietrain`, `peek`, `poke`, `rtldiag`, `rtl`, `thermal`, `xhci`, `xhcidiag`, `http`, `hailo`.
  - **Subcommands present in code but undocumented:** `model swap|profile|pin|unpin|preload|preload-wait|preload-status|engines|meta|launch` (kernel/src/shell_sys.c:4584-4961); `sched model …|trace …|ai-prio|compare|aitrace|stats per-cpu` (:8143-8566); `eviction policy|model|trajectory|pressure|features|stats gpu-reset` (:8946-9285); `gpu tier|debug|qmd-selftest|read` (:5375-5524); `nvgpu cold|recover|check|oplib|…` (:7150-7779; help listing @ shell.md:118 still says `<prepare|run|info>`); `bench` verbs beyond context/irq/ipc/stats/all (smp, deadline, isolate, matmul, conv, stealing, quant, gpu, sched-policy, xgb-equiv… @ :2699-3305); `telemetry stats|list-topics` (:5613-5627); `msg` has no `stats` verb although runtime/src/msg_router.rs:462 says one exposes flow-control stats.
- Stale or wrong claims:
  1. "SSH (§4 / #199) is deferred" @ docs/shell.md:13-14, "Phase 4 (SSH, #199) is deferred" @ :760-761, "Do not expose the port … until Phase 4 SSH (#199) lands" @ :895-896 → SSH daemon is built with `NET_SSHD=ON` (CMakeLists.txt:531-533; Makefile:160-168) and registers `sshd/adduser/deluser/passwd/whoami` @ kernel/src/net_shell.c:1121-1127. **H** (security guidance points readers at a feature as missing).
  2. "Network commands are available on QEMU (VirtIO-Net)" @ :635 → drivers registered for QEMU virtio-net, x86-64 virtio-net-pci, Pi 5 MACB, Jetson CDC-ECM (`usb0`) and RTL8168 (`eth0`) @ kernel/src/main.c:920-952. **H**.
  3. Prompt shown as `SLM-OS>` throughout (e.g. :39, :251, :290-330, :346-683) → `SHELL_PROMPT "slmos> "` @ kernel/include/shell.h:17 (later examples @ :766-787 use the right prompt). **L** but pervasive.
  4. Help listing @ :38-128 omits 31 commands (above) and miscategorizes `telemetry` under Network with help "(stats / server start|stop|...)" @ :105 → registered `SHELL_CAT_SYSINFO`, help "Admin telemetry feed (telemetry [stats|list-topics])" @ kernel/src/shell.c:136. `model` help @ :83 lacks `swap` (code @ shell.c:143); `sched` help @ :84 differs from shell.c:144. **M**.
  5. Security section "Pi 5 lab/demo images currently auto-start telnetd …; other platforms still require explicit enablement" @ :892-895 → Jetson also defaults `NET_TELNETD_AUTOSTART ON` @ CMakeLists.txt:487-490 (and shell.md:858 says so — internal contradiction). **M** (an unauthenticated shell auto-starts on Jetson).
  6. Component builtins example "Built-in Components (5 available)" @ :587-594 → six, `slm-runner` added @ kernel/src/component_runtime.c:470-560. **L**.
  7. `sched policy` example "Available policies (3): heuristic, ai_mlp, ai_ppo" @ :535-538 and note "ai_mlp and ai_ppo … only with -DENABLE_AI_SCHEDULER=ON" @ :564 → registered policies also include `ai_hailo` and `ai_xgb` (kernel/sched/ai/sched_ai.c:682, kernel/sched/ai/sched_xgb.c:153); AI_SCHED is ON by default on Pi 5 and Jetson (CLAUDE.md build section). **M**.
  8. Coherency section: "The Linux harness in `scripts/coherency/` runs the same patterns" @ :689-690 → `scripts/coherency` does not exist at HEAD (ls; no git history under that path in this branch). **M**.
  9. "Commands that mutate global state (`run`, `kill`, `sched policy`, `model load`, etc.) serialize" @ :835-838 — correct, but omits that `slm` registers `mutates=false` and locks per verb (kernel/src/shell.c:146-148). **L**.
  10. Overview "The industrial IoT deployment doesn't involve humans typing commands" @ :22 — leftover from the December 2025 original design framing. **L**.
  11. "`top` will use these once #191 lands" @ :814-815 — unverified whether #191 landed; listed under suspicions.
  12. Footer "Last updated: April 2026 (multi-session Phase 1)" @ :1030 though the file was edited 2026-12-04. **L**.
- Verified correct (sampled): help files under `/mnt/files/help/` (kernel/src/help.c:1821, main.c:655); `MAX_TCP_SHELL_SESSIONS 16` (kernel/include/shell_session.h:35); history 32×128 (shell.h:211-212); `shell_read_command` (shell.c:1148); tree depth 5 (shell_fs.c:1946); hexdump 256 B (shell_fs.c:2074); ping count 4 (net_shell.c:64); `cat <path> [offset] [length]` (shell_fs.c:367); `cpu ndiv` 9..135 (shell_sys.c:300-330); `cpu resurrect` (:330); `coherency … rowtime` (kernel/src/coherency.c, 11 hits); `/etc/telnetd.conf` keys (telnetd_config.c:159-179); `kernel` verbs; all archive/doc paths cited exist except scripts/coherency.
- Missing topics: `slm` command reference (load/list/info/launch/prompt/ask/stream/xload/stop/stats/status/gpu/golden/outcheck/runner/reset/close/unload @ kernel/src/slm_shell.c) — today only in tutorials/design docs; file transfer verbs (`xput`, `xput-bin`, `xget-bin`, `put`); SSH user verbs; Jetson hardware verbs (`c8`, `rtl`, `clocks`, `thermal`, `camstate`, `nvgpu cold`); `rng`, `pmu`, `canary`.
- Overlap with: docs/networking.md (network commands, telnetd, iperf3, bulk); docs/ssh.md (sshd); docs/vfs.md + docs/filesystem.md (filesystem examples); docs/sched-trace-format.md (`sched aitrace`); docs/design/slm-integration.md and docs/tutorials/slm-*.md (`slm`); docs/deploy/jetson-uefi-direct.md (`slm outcheck`, `nvgpu cold`).
- Numbers stated: coherency iteration counts and timeouts @ :698-700 (spec values); `cpu ndiv` MHz table @ :152 (12.8 MHz/step, matches CLAUDE.md); batch defaults 8/5000 µs @ :170; telemetry port 2325, telnet port 2323. No performance results, so no provenance gaps.
- Contradictions where the code may be wrong:
  - `/etc/telnetd.conf` "in the VFS can flip that on/off at runtime" @ :860-861: the code reads `vfs_read_path("/etc/telnetd.conf")` @ kernel/src/telnetd_autostart.c:20,35, but `vfs_init` creates only `/sys`, `/proc`, `/components` (kernel/src/vfs.c:383-401) and the only mounts are `/mnt/files` and `/boot/models` (littlefs_vfs.c:197, boot_models.c:251). LittleFS's `/etc` (created by kernel/net/ssh/passwd.c:141) is reachable only as `/mnt/files/etc`. So the config file as documented looks unreachable; either the code should read `/mnt/files/etc/telnetd.conf` or the doc is aspirational. Needs a quick hardware/QEMU check before filing (marked medium confidence).
- Verdict: **rewrite** (L) — generate the command list from the tables (or add a host check that every registered name appears), add the `slm`, SSH, transfer and Jetson hardware sections, drop the multi-session plan history.

##### docs/contracts/device-file-contract.md (78 lines, last touched 2026-05-08, 9eaea99b docs: rename specs/ to fact-sheets/, split out design/ and contracts/ (#743))
- Purpose / audience: standard writable layout under `/mnt/files` and autoload store. Lab-operator / developer (host tooling).
- Stale or wrong claims: none found. Verified: boot creates `/policies`, `/models`, `/autoload` (kernel/src/main.c:624-626) and `/help` (kernel/src/help.c:1821); autoload store `0:/slmstore/autoload` and `blob_autoload.conf` (kernel/src/blob_autoload.c:25-35); `slm-modelctl.py` roots (`/mnt/files/models`, `/mnt/files/autoload`, default `/mnt/files/policies/<filename>` @ scripts/tools/slm-modelctl.py:210-286); `sched|eviction model autoload set` verbs (kernel/src/shell_sys.c:8060, 8215, 8899, 9030).
- Missing topics: per-platform persistence — boot FAT exists only on Pi 5 and QEMU (kernel/src/boot_media.c:35-41), so on Jetson and x86-64 `/mnt/files` is RAM-backed and the autoload store always uses the `/mnt/files/autoload` fallback, which is itself RAM and lost at reboot. The doc's "when boot FAT storage is available" never names where it is not. `/boot/models` (read-only firmware-delivered GGUFs, ADR 0002) is a second ingress the contract does not mention.
- Overlap with: docs/filesystem.md "Persistence Behavior" (:360-384, near-identical text).
- Numbers stated: none.
- Contradictions where the code may be wrong: none.
- Verdict: **keep** (S edit: add the platform table and `/boot/models`).

##### docs/net-dma-coherence.md (282 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: investigation hook for #203 (virtio-net cache maintenance vs real hardware). Historical / developer.
- Stale or wrong claims:
  1. Scope "platforms where secondary-CPU caches don't participate in coherency (Pi 5, Jetson)" @ docs/net-dma-coherence.md:4-5 → CPU caches are coherent on both (docs/adr/0007-cross-cpu-coherency.md; kernel/CLAUDE.md "Cross-CPU Coherency"). Line 77-78 of the same doc already says so. **M**.
  2. Status "investigation / follow-on hardening … verification plan for the next real-hardware networking transport PR" @ :11-18 and "remaining Jetson internal-Ethernet follow-on (#25)" @ :8-9 → #203 and #25 are both CLOSED (`gh issue view`), and the RTL8168 driver shipped (kernel/drivers/eth_rtl8169.c). **H** (presents finished work as open).
  3. Targets "Pi 5 + GENET" @ :89-93 and "Jetson + EQOS" @ :95-96, Q6 EQOS stream IDs @ :192-195, references to bcm_genet.c / stmmac @ :262, :271-275 → Pi 5 uses Cadence MACB/GEM (kernel/drivers/macb.c) and Jetson uses USB CDC-ECM plus RTL8168 on PCIe C8 (kernel/drivers/eth_rtl8169.c; CLAUDE.md "onboard RJ45 … RTL8168H on PCIe C8 (not EQOS)"). **M**.
  4. "Neither driver currently allocates DMA buffers from `ncmem.h`" @ :67-69 → `ncmem_alloc` is used by kernel/drivers/macb.c, kernel/drivers/eth_rtl8169.c and the xHCI ring code (kernel/drivers/usb/xhci/*.c). **M**.
  5. "NC-memory budget is tight: 2 MB total, most consumed by the scheduler" @ :148-149 → scheduler state left the NC block in #1193; `kernel/tests/test_nc_axis.c` asserts run queues/task table are outside it (kernel/CLAUDE.md "Non-Cacheable DMA Memory"). **M**.
  6. Q2 framing "CPU A is reading an RX buffer that CPU B wrote … B's write still in B's L1" @ :100-105 → with coherent CPU caches (ADR 0007) the CPU-vs-CPU hazard does not exist; only the device-vs-CPU dirty-line hazard does. **L**.
- Missing topics: what the shipped drivers actually do (NC rings/buffers in MACB/RTL8168, bounce buffers in CDC-ECM) — this lives in docs/networking.md (:503 MACB, :903 RTL8168).
- Overlap with: docs/networking.md §"Descriptor Ring Cache Maintenance" (:697-722, which links here); docs/net-driver-checklist.md (:96-102 links here); docs/fact-sheets/networking.md:129.
- Numbers stated: CACHE_LINE_SIZE 64 (:37); NC block 2 MB at 0xFFE00000 / 0xBDE00000 (:136-137, match kernel/CLAUDE.md); "~10× slower than L1" for NC @ :145 (no provenance, none); test targets 10,000 packets (plan, not a result).
- Contradictions where the code may be wrong: none.
- Verdict: **archive**. Ground under the archive rule: it is built on the incoherent-cache model that ADR 0007 removed and on NICs that were never built (GENET, EQOS); (investigation closed with #203/#25; the questions were answered by the shipped drivers). Move any still-true DMA rule (DC CIVAC writes back first; clean before handing to device) into docs/networking.md §"Descriptor Ring Cache Maintenance" and fix the two inbound links.

##### docs/net-driver-checklist.md (187 lines, last touched 2026-11-11, 98e17440 Remove the CPU-sharing NC axis on Pi 5 and Jetson (#1193) (#1225))
- Purpose / audience: reviewer checklist for new NIC drivers. Developer (reviewers).
- Stale or wrong claims:
  1. Example drivers "future `bcm_genet.c` for Pi 5, `eqos.c` for Jetson" @ docs/net-driver-checklist.md:4 and "e.g. `bcm_genet_register`" @ :21 → shipped drivers are kernel/drivers/macb.c (`macb_register`) and kernel/drivers/eth_rtl8169.c (`rtl8169_register`) plus CDC-ECM (`cdc_ecm_probe_and_register`) @ kernel/src/main.c:928-952. **M**.
  2. "with all six ops (`name`, `init`, `send`, `recv`, `get_mac`, `link_status`)" @ :18-20, then a separate `tx_reap` item @ :30 → `struct net_driver` has seven members including `tx_reap` @ kernel/include/net_driver.h:166-187. **L**.
  3. `send()` "test_net_send_returns_quickly enforces a 10 ms upper bound" @ :28-29 vs "returns in <50 ms" @ :79 (internal contradiction) → test asserts `elapsed < 50` @ kernel/tests/test_net.c:1711-1727. **L**.
  4. "All twelve tests below must pass" @ :57 → thirteen are listed (:61-86). **L**.
  5. "Polling-only is acceptable when the platform's IRQ path is blocked (e.g. Pi 5 — tracked in #134)" @ :108-114 → Pi 5 hardware IRQ delivery works via the patched BL31 and EL2/VHE (kernel/CLAUDE.md "ARM64 Hardware Timer IRQs"; Pi 5 default `SECONDARY_PREEMPT=ON` since #777); MACB still has `.tx_reap = NULL` (kernel/drivers/macb.c:1375) but the stated reason is stale. **M**.
  6. Watchdog "Threshold is `TX_STALL_THRESHOLD_MS = 5000`" @ :136 → constant is `VIRTIO_NET_TX_STALL_THRESHOLD_MS 5000` @ kernel/include/virtio.h:191 (value right, name wrong). **L**.
  7. Docs step "docs/archive/plans/networking-expansion-plan.md — mark Phase LANDED" @ :159-160 and "docs/archive/snapshots/pi5-platform-audit.md" @ :163 → both are archived documents; a new driver PR should not edit archive files (CLAUDE.md "Ignore files under docs/archive/"). **L**.
  8. Smoke test prompt `SLM-OS>` @ :174-177 → `slmos> ` (kernel/include/shell.h:17). **L**.
- Verified correct: every test name listed exists in kernel/tests/test_net.c (or test_net_skip.h for `test_net_init_live`); `net_stats_rx_no_buffers_inc()` @ kernel/include/net.h:472.
- Missing topics: the C8 access guard rules any PCIe NIC on Jetson must follow (`tegra_pcie_c8_access_begin/_end`, `make check-c8-guard`; CLAUDE.md Jetson RJ45 bullet); lwIP core-lock rule (kernel/CLAUDE.md "lwIP core lock"); IRQ-safe Rust lock rule for paths reached from `net_pump` (#1093).
- Overlap with: docs/networking.md (driver sections, cache maintenance); docs/code-review-standards.md:45 links here; docs/fact-sheets/networking.md:128.
- Numbers stated: 10 ms vs 50 ms (item 3); 5000 ms watchdog; ≥8 TX buffers; 1514-byte max frame. Spec values.
- Contradictions where the code may be wrong: none.
- Verdict: **keep** (S-M edit: driver names, op count, test count/limit, IRQ reason, archive targets, Jetson guard rules). Deferral note: networking docs are in-flight (networking follow-up); coordinate edits with that owner.

##### docs/sched-trace-format.md (189 lines, last touched 2026-11-11, 98e17440 Remove the CPU-sharing NC axis on Pi 5 and Jetson (#1193) (#1225))
- Purpose / audience: on-disk byte layout of the AI-scheduler decision trace (#880). Researcher / developer (training-pipeline ingester).
- Stale or wrong claims:
  1. Cross-reference "the cross-CPU dispatch tracer documented in `docs/scheduler.md` §"Trace" (`sched_trace.h`)" @ docs/sched-trace-format.md:14-17 → docs/scheduler.md has no "Trace" section (grep of headings and body finds only SLOT_TRACE/steal-trace mentions); `kernel/include/sched_trace.h` exists but is undocumented there. **L** (broken link).
- Verified correct: magic `0x53544C53`, version 1, record 480, header 32 B with static asserts (kernel/include/sched_trace_ai.h:33-34, :92, :108); state dim 108 (`AI_STATE_DIM` kernel/sched/ai/ai_types.h:26; assert kernel/sched/ai/sched_trace_ai.c:41); DECISION written after `assign_cpu` in `scheduler_add_task` (kernel/sched/sched.c:1347-1356); COMPLETION from `task_exit` (kernel/sched/task.c:720); `dispatch_ns` always 0 (sched_trace_ai.c:314); shell verbs `sched aitrace start|stop|stats|clear|dump <path>` (kernel/src/shell_sys.c:8566-8579 → `sched_aitrace_cli`); `bench sched-policy --workload … --all` flags (shell_sys.c:1736-1740); Lua `sched_aitrace_*` (stats on the safe surface, start/stop/clear/dump admin-only — the doc does not say dump etc. need `lua-admin`, **L**).
- Missing topics: admin-surface requirement for the Lua control functions (kernel/src/lua_slm.c:4833-4905, inside `#if defined(CONFIG_AI_SCHEDULER)`); ring size (`SCHED_TRACE_AI_RING_ENTRIES`, sched_trace_ai.c:48); that the feature exists only in AI_SCHED builds.
- Overlap with: docs/scheduler.md (in-flight, #1365); docs/lua.md (missing these bindings).
- Numbers stated: "AI MLP decision-latency of ~42 µs on Pi 5" and "budget ~2 µs per decision" @ :131-135 — provenance **none** (no sha, clocks, date, method); "≤5% overhead target" (#880 acceptance, a target not a measurement). The ~42 µs predates the EL2/VHE + hardware-preempt defaults and #1193 cache changes, so it may be invalid.
- Contradictions where the code may be wrong: none.
- Verdict: **keep** (S: fix the scheduler.md link, mark Lua admin requirement, attach provenance or drop the 42 µs figure).

---

#### Unverified suspicions (not counted as stale)
- docs/shell.md:814-815 "`top` will use these [NAWS] once #191 lands" — did not check #191 state or `cmd_top` use of `window_cols`.
- docs/ffi.md "map directly to C `#define` constants in `vmm.h`" (Flags section) — not checked flag by flag.
- docs/ffi.md:763 DC IVAC vs DC CIVAC for `slm_gpu_sync_for_cpu` — depends on the GA10B driver's sync op, not traced.
- docs/ipc.md:351 whether shared buffers can be mapped into EL0 tasks — not traced.
- `/etc/telnetd.conf` reachability (see shell.md "code may be wrong") — reasoning from vfs_init and mount list only; not run.

#### Area summary
- Counts by verdict (10 docs): keep 3 (device-file-contract, net-driver-checklist, sched-trace-format); rewrite 5 (ipc, filesystem, ffi, lua, shell); merge 1 (vfs → filesystem); archive 1 (net-dma-coherence). net-driver-checklist and net-dma-coherence touch the in-flight networking docs: coordinate with the networking follow-up owner; sched-trace-format links into scheduler.md (in-flight, #1365).
- Five most harmful stale claims:
  1. docs/shell.md:13-14, :760-761, :895-896 — SSH "deferred"/"until SSH lands", while `NET_SSHD` and `sshd`/`adduser`/`passwd` ship (net_shell.c:1121-1127); combined with :892-895 claiming only Pi 5 auto-starts the unauthenticated telnetd (Jetson does too, CMakeLists.txt:487-490).
  2. docs/shell.md command reference — 31 registered commands absent, including `slm` (the headline SLM feature), file transfer (`xput-bin`/`xget-bin`) and all Jetson NIC/clock/camera verbs; :635 says networking is QEMU-only.
  3. docs/ipc.md:136-203 — 8 priority levels, `MSG_PRIORITY_*` constants and threshold 16; code has 4 levels, `MSG_PRIO_*`, threshold 8 (kernel/include/ipc.h:61-72). Code written from the doc does not compile.
  4. docs/filesystem.md:113-118, :362-369 — 1 MB RAM disk and platform-neutral persistence; Jetson actually gets a 64 MB RAM disk and nothing under `/mnt/files` persists (boot_media.c:35-41, config.h:251-256).
  5. docs/net-dma-coherence.md:8-18 — presents #203 and #25 (both closed, drivers shipped) as open work, with the wrong NICs (GENET/EQOS) and pre-#1193 incoherent-cache framing.
  (Runner-up: docs/lua.md:153 `slm.sched_model_stage` does not exist — registered name is `sched_model_load`.)
- Numbers the target docs should state that no doc in this area provides with complete provenance (benchmark-campaign gaps):
  - AI-scheduler decision latency per policy (ai_mlp CPU vs GA10B, ai_xgb, heuristic) on Pi 5 and Jetson UEFI-direct, and the aitrace capture overhead (sched-trace-format.md:131-135 has only an unsourced ~42 µs).
  - IPC costs: `msg_send`/`msg_recv` round trip same-CPU and cross-CPU, msg_router publish→receive latency and the worst-case 10 s flow-control stall in practice (`bench ipc` exists, no recorded result in ipc.md).
  - Storage: persistent LittleFS write/sync throughput and boot-time mount/recovery cost on Pi 5 and QEMU; `/boot/models` load time (CLAUDE.md quotes NVMe 780 ms / SD 68 s without sha/date in these docs).
  - Shell transfer throughput: `xput-bin`/`xget-bin`/`slm xload` MB/s over telnet/eth0/usb0 per board.
  - Lua: interpreter overhead per binding call and the effective heap ceiling (1 MB shared) under concurrent sessions.
  - NIC DMA path: per-driver TX/RX throughput with the cache maintenance actually used (the numbers live in networking.md; net-dma-coherence.md has only plans).

### Area D1a: Jetson hardware investigations

Auditor D1a. Repo HEAD a0f8ef54. Every file in this area was last touched by
2e612e48 (2026-12-04, "Kexec sunset Phase 3: Jetson boots UEFI-direct only
(ADR 0018, #1252) (#1360)"). That commit added kexec "history" banners and
inline notes but did not restructure any doc. Most of the stale text below is
left over from April 2026 and survived that banner pass.

Classification asked for in the task:

| Doc | Class | Proposed action |
|---|---|---|
| jetson-camera-imx219-driver-notes.md | (c) mixed, but mostly current | Becomes the **single camera driver reference** (rename to `docs/jetson-camera.md`) |
| jetson-camera-imx219-plan.md | (b)/(c) completed plan plus as-built task log | archive (move #1298 and the measured numbers into the reference) |
| jetson-camera-nvcsi-driver-notes.md | (c) L4T code-read; NVCSI direct path is a dead end | archive (a few facts go into the reference) |
| jetson-camera-vi-driver-notes.md | (c) L4T code-read plus an April status block | archive (TL;DR facts go into the reference) |
| jetson-camera-rtcpu-ivc-driver-notes.md | (c) L4T code-read, kexec HELLO log, and as-built wire-format notes | split: wire format and gotchas into the reference, the rest to archive |
| jetson-camera-tegra-gpio-notes.md | (a)-ish register reference for one small driver | merge the facts into the reference, archive the rest |
| jetson-cbb-report.md | (c) April report under a December banner | rewrite (M) into a short current "EL2 peripheral reachability" doc; archive the April body |
| jetson-pcie-investigation.md | (c) current Resolution (~280 lines) plus kexec log (~640 lines) | split: keep the Resolution as the C8 reference, archive the History |
| jetson-tcu.md | (b) dead-end log (Dec 2025) with a contradictory resolved banner | split: HSP/mailbox reference into jetson-boot.md, log archived (revised after critic round 1) |

**Proposed single camera driver reference:** `docs/jetson-camera.md`, made by
renaming and rewriting `docs/jetson-camera-imx219-driver-notes.md`. That file's
"SLM-OS driver (as built)" half (lines 445-810) is already the most accurate
current camera text in the repo. It is checked against code below. Add to it:
- a pipeline overview: cam_i2c I2C3 -> IMX219 -> NVCSI port B -> VI, both driven
  by RCE over IVC -> frame carveout 0xA1000000 -> preprocess -> MNIST;
- from the RTCPU notes: the RCE power-on, the IVC gotchas (half-zero the
  headers, rate-limit SYNC), the NC region layout (0xBDFE0000 CH_SETUP,
  0xBDFD0000 VI requests), the memoryinfo-ring surface IOVA, the chansel
  encoding and the CAPTURE_STATUS codes;
- from the GPIO notes: the PH.06 / PCC.03 pin facts and the mux polarity;
- from the plan: the summary of measured numbers and open #1298.
- Keep the Linux code-read half (mode-table derivation, quirks) as an appendix,
  or move it to archive.

Today `docs/lua.md:272` and `docs/deploy/jetson-uefi-direct.md:682` point
readers at two or three of these files. After the merge they should point only
at `jetson-camera.md`.

---

##### docs/jetson-camera-imx219-driver-notes.md (867 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: developer. Part 1 is a Linux imx219.c code-read
  (register contract, mode-table derivation). Part 2 is "SLM-OS driver (as
  built)": cam_i2c is I2C3, the T194/T234 HSI2C register set, bring-up order,
  the bus guard, session state and locking, the register-write funnel, metrics.
- Stale or wrong claims:
  1. "The repository has no top-level `LICENSE` / `COPYING` file at the time of this read" @ doc:43, and open question 4 "currently absent" @ doc:845. Truth: `LICENSE` (MIT) exists, added f841f293 on 2026-05-14 ("Add MIT License to the project"). Severity L.
  2. "Tegra HSI2C controller (cached for context) ... the SLM-OS Tegra HSI2C controller driver (`kernel/drivers/i2c/`) was written from ..." @ doc:50-60. Accurate. Noted only because the section sits in the "code-read" half although it describes SLM-OS code. Not stale.
  3. Kexec references (doc:465-470, 518-521, 542-543, 556-558, 569-573, 862-867) are all marked "removed kexec path". Correct, but noisy for a current reference. Severity L.
  4. Verified correct against code: I2C3 clock 50 / parent 102 / reset 30 / 136 MHz (`kernel/include/i2c_tegra.h:151-154`, static asserts `kernel/drivers/i2c/i2c_tegra.c:49-51`); the boot log line (`kernel/drivers/i2c/i2c_tegra_cold.c:206`); the "controller left unpowered, no MMIO touched" WARN (`i2c_tegra_cold.c:56`); -6 / -7 codes (`kernel/include/imx219.h:57,66`); `make check-cam-i2c-cold-order` (`Makefile:1737`) and `check-imx219-session` (exists); `camstate`, `imx219` and `csidiag` shell commands (`kernel/src/shell.c:186,207,214`); mux select 0 = connector A (`kernel/drivers/camera/imx219.c:81-86`); NVCSI port B / stream 1 (`imx219.c:926-927`).
- Missing topics: the RCE transport and VI wire format it depends on (now spread over the RTCPU and VI notes); the frame carveout (`kernel/include/camrtc_layout.h:52-67`); the mock camera backend and its MD5 test (only in plan:865-885); the shell diagnostics `nvcsi` and `rcediag` (`shell.c:195,206`).
- Overlap with: plan "UEFI-Direct Support" (plan:889-962, almost the same text); deploy/jetson-uefi-direct.md "IMX219 camera (#1235)" (deploy:682+, bring-up order repeated); lua.md:260-325 (error codes repeated, which is fine); vi-notes and rtcpu-notes (capture path).
- Numbers stated:
  - doc:785-790 57/57 captures, 20/20, 5/5, SOF to EOF 23.279 ms sd 38 ns, SOF spacing 66.65 ms, ~53 ms wall per capture. Provenance partial: sha 6c8b7dba, jetson-nano-1, UEFI-direct, dark scene; missing date, clocks/nvpmodel.
  - doc:792-797 green means 366/658/914, 793/940/965, 460/790/940. Provenance partial: sha 31c64b4d, two boots, lit grey card; missing date.
  - doc:799-805 3,696 zero samples per Gb/B channel, columns 1616-1639. Provenance partial (no sha in the paragraph; the run is the 31c64b4d one).
  - doc:404-444 Linux link frequency 456 MHz / 912 Mbps per lane: a datasheet/code fact.
- Contradictions where the CODE may be wrong:
  - Frame rate. The doc heading "1640 x 1232 binned RAW10 @ 30 fps (target mode)" @ doc:286 and the code comment "VTS — binning-mode 30 fps frame timing" @ `kernel/drivers/camera/imx219.c:608` (also :1029 "One full frame at 30 fps") both say 30 fps. The doc's own measurement, "SOF spacing 66.65 ms" @ doc:789, is 15 fps. Either the PLL/line-length programming differs from Linux's 30 fps mode, or the RCE/VI capture cadence halves it. Cause not established; worth an issue (camera runs at half the intended frame rate).
  - The `csidiag` help string says "Open NVCSI port A via CAPTURE_PHY_STREAM_OPEN (RCE IVC)" @ `kernel/src/shell.c:207`. The command is now a full `camera_open("imx219-0")` capture (`kernel/src/shell_sys.c:11775-11795`) on NVCSI port B (`imx219.c:926`). The code-side help text is stale (S fix).
- Verdict: **rewrite (M)** into `docs/jetson-camera.md`, the single camera reference. Fix the LICENSE claim, pull in the RCE/VI wire-format essentials and the GPIO pin facts, and put the Linux code-read in an appendix.

##### docs/jetson-camera-imx219-plan.md (1082 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: historical/developer. The April 2026 plan (architecture, effort, risks, fallbacks) plus as-built task lists. The status block at the top carries the current headline numbers.
- Stale or wrong claims:
  1. The progress table says "29 / 33 tasks complete" and "UEFI-Direct Support (#1235) | 6 | 3", total 29 done / 3 open @ doc:31-41. Truth: the UEFI section's own bullets are 9 ✅ and 1 ☐🎫 (doc:901-962; count by marker), so 32 done / 1 open. The table also sums to 32, not 33. Severity M.
  2. "**Tracking:** 🎫 #1235 (UEFI-direct)" @ doc:3. Truth: #1235 is CLOSED (`gh issue view 1235`). The only open item is #1298 (OPEN). Severity L.
  3. Phase 0 says "CBB does not block any of them at NS EL2 ... NVCSI Option A (direct MMIO)" and "**NVCSI MMIO is reachable from NS EL2.**" @ doc:597-612, with "The plan proceeds with NVCSI Option A" @ doc:631-634. The Fallback header repeats "Phase 0 found every camera block reachable" @ doc:966-967. Truth: `docs/jetson-camera-nvcsi-driver-notes.md:328-352` ("Update — 2026-04-26: Option A is blocked ... Phase 0's 'NVCSI MMIO reachable' was a false positive ... NVCSI is RTCPU-exclusive on T234"). The shipped capture path uses RCE IVC only (`kernel/drivers/camera/imx219.c:967-990` calls `camrtc_capture_phy_stream_open` / `_channel_setup`), and `nvcsi.c` is reached only from the `nvcsi` diagnostic (`kernel/src/shell_sys.c:11630`). Severity M (misleads about how the camera works).
  4. Phase 0 says SLM-OS "would inherit a live and quiescent RCE — no firmware load required, no R5 reset required" @ doc:627-629. Truth: `camrtc_init` enables three RCE clocks and deasserts RESET_RCE_ALL before HELLO (`kernel/drivers/camrtc/camrtc.c:284-304`). Labelled kexec-era, but the conclusion is wrong on both paths. Severity L.
  5. "Demo script: `scripts/camera_mnist_demo.lua`" @ doc:330 (and the goal snippet @ doc:57). Truth: the script is `scripts/demo_imx219_mnist.lua` (CMakeLists.txt:1604; the plan's own task table @ doc:854 says so). Severity L (inside the "April plan kept as written" section).
  6. Fallback B cites `docs/jetson-usb-networking-plan.md` §8 @ doc:991-992. Truth: the file does not exist there; it is `docs/archive/plans/jetson-usb-networking-plan.md`. USB networking shipped (#266, #1084 closed). Severity L.
  7. Architecture §1: "Greenfield. No I²C bus master exists in SLM-OS today" and "Pinmux is inherited from Linux pre-kexec" @ doc:181,193. These are April statements in a section the header says is kept as written (doc:29-30), so they are history, not errors. They show why the plan should be archived rather than kept as a top-level doc.
- Missing topics: none. It is a plan.
- Overlap with: driver-notes "SLM-OS driver" (UEFI section ~90% repeated); deploy/jetson-uefi-direct.md "IMX219 camera"; lua.md camera section.
- Numbers stated:
  - doc:15-25 CHIP_ID, 57/57, 20/20, 5/5, SOF-EOF 23.279 ms ± 18-45 ns, green means, vignette 44.0/44.4 %, demo open 327 ms cold / 47 ms warm, capture 65 ms, preprocess 47 ms, inference 2 ms, boot_test 10/10. Provenance partial: sha 31c64b4d, jetson-nano-1, UEFI-direct, two boots, lit grey card; missing date, clocks/nvpmodel, and whether inference ran on GPU or CPU.
  - doc:22-24 kexec bars (vignette ~41 %; 390/188/191/4 ms from #818). Measured on the removed kexec boot; labelled as such; not comparable.
  - doc:936-941 the 6c8b7dba dark-scene run (superseded, labelled).
  - doc:224 frame size ~2.5 MB and doc:279-281 3,136 bytes: arithmetic, fine.
- Contradictions where the CODE may be wrong: none beyond the 30/15 fps point (see driver notes).
- Verdict: **archive** (to docs/archive/plans/). Ground under the archive rule: the plan's approach was abandoned (direct NVCSI/VI MMIO, RCE inherited from kexec); the camera shipped by another path (RCE only). Before moving it, put the status-block numbers and #1298 into `docs/jetson-camera.md`, and fix the progress table if it stays anywhere.

##### docs/jetson-camera-nvcsi-driver-notes.md (454 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: developer/historical. L4T NVCSI code-read: register map, the 20-step direct-MMIO sequence, the RTCPU dependency. The 2026-04-26 update records that direct MMIO is blocked.
- Stale or wrong claims:
  1. Open question "**CBB firewall on `0x15A00000`.** Phase 0 recon must answer ..." @ doc:428-431. Truth: answered by the same doc @ doc:328-352 (all-ones from both SLM-OS and Linux; RTCPU-exclusive). Severity L.
  2. "Recommendation: target Option A first" @ doc:320-326. Superseded by doc:328 but not struck through. Severity L.
  3. "What SLM-OS must recreate": "If Option B (RTCPU IVC), allocation and registration of IVC channels with the camera RTCPU — substantial new code, not currently anywhere in SLM-OS" @ doc:419-424. Truth: `kernel/drivers/camrtc/camrtc.c`, `camrtc_ivc.c` and `camrtc_capture.c` exist and work (#1235). Severity M.
  4. "What's left out: ... the next `cam:capture()` call performs a full re-init" @ doc:406-408. Truth: the session cache keeps the channel and picks one of four plans (`kernel/drivers/camera/imx219_session.c`; driver-notes:686-694). Severity L.
  5. "Frame-done interrupt sourcing ... need to confirm which GIC SPI fires" @ doc:436-440. Answered in VI notes TL;DR item 5 (vi-notes:105-112): completion is an IVC CAPTURE_STATUS_IND. Severity L.
- Missing topics: none needed, since this should be archived.
- Overlap with: VI notes (RTCPU dependency, same conclusion); plan §3; rtcpu notes.
- Numbers stated: doc:120 912 Mbps/lane; ~1.5 Gbps deskew threshold. Code-read facts; no measurement provenance needed.
- Contradictions where the CODE may be wrong: `kernel/drivers/camera/nvcsi.c:1-8` still describes itself as the "Direct-MMIO bring-up" and the `nvcsi` shell help says "Bring up NVCSI receiver for IMX219-A" (`kernel/src/shell.c:195`). The doc (doc:353-359) says both are kept only as a diagnostic that shows the all-ones failure. The help string should say so (S code fix, low priority).
- Verdict: **archive** (docs/archive/investigations/). In the reference, keep one paragraph: "NVCSI is RTCPU-exclusive on T234; direct MMIO reads all-ones; `nvcsi` is a diagnostic only."

##### docs/jetson-camera-vi-driver-notes.md (576 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: developer/historical. L4T VI5 code-read (no AP MMIO, RTCPU mandatory, IOVA through the RCE SMMU domain), plus an April 27 status block.
- Stale or wrong claims:
  1. "**Remaining blocker** (separate PR): the IMX219 sensor needs the full mode-table register init ... SLM-OS currently only writes MODE_SELECT." @ doc:68-72. Truth: the full common table, binning table and VTS are written (`kernel/drivers/camera/imx219.c:533-608`, mode-init in the session plans); first light PR #813, and capture works (#1235). Severity H (says the camera does not capture).
  2. "Hardware result on jetson-nano-1: ... status=14 (FALCON_ERROR) ... the IMX219 sensor never produced one" @ doc:60-64. A dated April result presented as the doc's status section. Truth: `csidiag` status=1 (plan:15-17). Severity M.
  3. The verified chain shows "PHY_STREAM_OPEN ... (stream 0 / port A / D-PHY)" @ doc:36. Truth: the shipped path is stream 1 / NVCSI port B (`kernel/drivers/camera/imx219.c:926-927`). Port A was the #518 no-SOF cause fixed in PR #813 (plan:7). Severity M.
  4. "The plan's §'VI driver' scope as written" is called invalidated @ doc:114, but plan §4 (plan:259-293) was later updated to match. Fine. Not stale.
- Missing topics: none needed.
- Overlap with: rtcpu notes "Hardware Task 4" and "first-light bundle" (the same PRs #469-#474 and #513 described twice); plan §4.
- Numbers stated: doc:43 `vi_mask=0x800000000` (VI channel 35), doc:76 4 MB carveout at 0xA1000000 (matches `kernel/include/camrtc_layout.h:66-67`). No timing numbers.
- Contradictions where the CODE may be wrong: none.
- Verdict: **archive**. Move TL;DR items 1-5 (doc:83-112) into `docs/jetson-camera.md` as the "why everything goes through RCE" paragraph.

##### docs/jetson-camera-rtcpu-ivc-driver-notes.md (1188 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: developer/historical. L4T tegra-camera-rtcpu code-read (HSP, IVC topology, bring-up), the kexec-era HELLO investigation, and the as-built IVC ring transport, CH_SETUP layout, VI request region, channel config and first-light details.
- Stale or wrong claims:
  1. "IMX219 first-light bundle ... the remaining blocker is the IMX219 sensor's register-bank init" @ doc:1015-1021, and the closing "Hardware iteration result" ending "That register-init port is the next PR." @ doc:1163-1184. Truth: done (PR #813; full register init in `kernel/drivers/camera/imx219.c:533-608`); capture works after UEFI-direct (#1235). The doc's last word on capture is a failure. Severity H.
  2. The "Hardware Task 3 Option B — RESOLVED (kexec boot)" section @ doc:423-467 describes the RCE power-on (three clocks plus RESET_RCE_ALL) as a kexec fix. Truth: the same sequence runs on every UEFI-direct boot (`kernel/drivers/camrtc/camrtc.c:269-304`; the deploy guide @ deploy/jetson-uefi-direct.md:521 says "camrtc_init powers RCE through BPMP"). Not wrong, but the current fact is filed under kexec history. Severity M.
  3. The bring-up sequence step 1 says the bootloader loads `camera-rtcpu-rce.img` @ doc:215-216. Consistent with deploy:521 ("MB2 loads the RCE firmware before UEFI"). Not stale.
  4. Region placements verified: CH_SETUP region 0xBDFE0000 (`camrtc.c:653`), VI request region 0xBDFD0000 (`camrtc.c:694`), frame buffer 0xA1000000 (`camrtc_layout.h:66`).
- Missing topics: the session cache and the ~35-channel leak (driver-notes:650-665) is not mentioned here.
- Overlap with: VI notes (the same PRs); plan Hardware Tasks; memory MEMORY entries.
- Numbers stated: doc:1027-1029 frame ~3.96 MB T_R16; doc:669-690 SYNC rate-limit and heartbeat (values in the section). Code facts, no measurements needing provenance.
- Contradictions where the CODE may be wrong: none found.
- Verdict: **split**. Move "IVC ring transport" gotchas 1-2, region placement, notify path, the CH_SETUP / VI request layouts, memoryinfo ring, chansel encoding and status codes (doc:641-1135) into `docs/jetson-camera.md`, rewritten as current facts (M). Archive the code-read, the kexec sections (doc:336-640) and the April results.

##### docs/jetson-camera-tegra-gpio-notes.md (300 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: developer. Tegra234 GPIO register layout, address arithmetic for PH.06 and CC.3, and the output-drive sequence.
- Stale or wrong claims:
  1. Open question 2: "The CBB firewall blocks some peripherals at EL2 (UARTA, GPU at `0x17000000`) ... First write attempt will confirm" @ doc:272-278. Truth: the GPU BAR0 is reachable from EL2 once powered (root CLAUDE.md; `docs/jetson-cbb-report.md:44-52`; SLM-OS drives GA10B through `kernel/gpu/nvidia/`). The GPIO writes work: capture works after UEFI-direct (#1235), and the doc's own "What's left out" @ doc:254-256 says so. Severity M (spreads the old GPU-blocked claim).
  2. Open question 3, "`cam_i2cmux` polarity ... needs to be consulted" @ doc:280-285. Truth: answered in code. `kernel/drivers/camera/imx219.c:81-86`: drive LOW selects channel 0 = connector A (J17). Severity L.
  3. Open question 1 marked moot @ doc:262-267 still carries "(TODO: capture the pre-kexec values via `devmem2` and confirm.)". Severity L.
- Missing topics: the pinmux helper SLM-OS actually uses (`gpio_tegra_pinmux_set_gpio`, `TEGRA234_PINMUX_CAM_RESET_OFF` / `_CAM_MUX_OFF`, `imx219.c:153-156`). The doc says pinmux is out of scope (doc:245-250) but the driver does it.
- Overlap with: driver-notes "Sensor power-on" steps 2-3; plan.
- Numbers stated: none (register addresses only, consistent with the code-read).
- Contradictions where the CODE may be wrong: none.
- Verdict: **merge into `docs/jetson-camera.md`** (one "GPIO and pinmux" subsection: PH.06, PCC.03, polarity, register addresses). Archive the rest. S.

##### docs/jetson-cbb-report.md (534 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: developer/researcher. What the Tegra234 CBB firewall is, which peripherals NS EL2 reaches, feature impact, and four paths "officially" past it.
- Stale or wrong claims:
  1. Reachability table "ARM Generic Timer | ✅ | 100 Hz scheduler tick (cooperative)" @ doc:166, and the feature table "**Preemptive multitasking** | 🟡 Cooperative (`COOP_PREEMPT`) | ... Timer IRQs don't deliver to NS EL2 regardless of CBB" @ doc:219. Truth: hardware timer preemption is the Jetson default (`Makefile:83` `JETSON_HW_TICK ?= ON`, PR #746/#755; kernel/CLAUDE.md "Default Jetson build now ships `JETSON_HW_TICK=ON / SECONDARY_PREEMPT=ON / COOP_PREEMPT=OFF`"). Severity H.
  2. "The CBB still blocks several secondary peripherals (UARTA, BPMP IVC, energy telemetry)" @ doc:225-227. Truth: the doc's own §3 correction @ doc:188-193 says BPMP is reachable. BPMP drives every cold bring-up (`tegra_i2c_cam_boot_hook(bpmp_rc)`, `tegra_pcie_c8_boot_hook` after `bpmp_init` in `kernel/src/main.c`). Severity H (self-contradiction about a central fact).
  3. §5 "What's blocked: Create a new channel from SLM-OS alone ... SLM-OS works around it with the Linux-side helper" @ doc:252-258. Truth: SLM-OS creates its own channel on every boot (`ga10b_cold_run`, #1088). The Linux helper was removed in #1252 (ADR 0018). The §4 row @ doc:220 says so, contradicting §5. Severity H.
  4. §7 step 1 "First experiment (1 day): probe the internal-Ethernet path ... onboard-RJ45 follow-on (#25)" @ doc:447-454, and §8 "#25 ... Still the tracker for the separate onboard-Ethernet path" @ doc:492. Truth: #25 is CLOSED; the RJ45 works (`kernel/drivers/eth_rtl8169.c`, `kernel/drivers/pcie/pcie_tegra234_c8_cold.c`; doc §4 @ doc:223 itself says 🟢). Severity M.
  5. §7 step 2 "What remains blocking full GPU compute is encoding real methods — NOP dispatch is verified; next step is a SEMAPHORE_RELEASE and then compute-class QMD dispatch" @ doc:456-460. Truth: the GPU runs MNIST, the sched/eviction pipelines and a whole-forward-pass SLM program (#1088, #1092, ADR 0003). Severity M.
  6. §8 "#24 ... Blocked if XUSB needs clocks SLM-OS can't enable (BPMP unreachable)" @ doc:493. Truth: BPMP is reachable; XUSB is powered through BPMP (`xusb_t234_cold.c`, #1084 closed). Severity M.
  7. §3 kept history text "Cannot enable/disable any peripheral clock ... Cannot DVFS ... Cannot query thermals from BPMP" @ doc:197-206. It is quoted as history but formatted as live bullets outside the blockquote. Truth: `thermal`, `clocks`, the EMC floor and cpufreq sync all go through BPMP (`kernel/drivers/emc_hold.c`, `kernel/drivers/tegra_cpufreq.c`, `kernel/drivers/tegra_fan.c`). Severity M.
  8. Executive summary: SLM-OS runs "at NS EL2 with VHE (rather than the EL1 the CBB table was built for)" @ doc:37-38, but §3 says the EL2 table is wider "because NVIDIA's stock Linux uses EL2-VHE itself" @ doc:154-156. Internal contradiction; the second matches the board (Linux also at EL2/VHE). Severity L.
  9. "**Last updated:** 25 April 2026" @ doc:22 and "*Report compiled: 17 April 2026.*" @ doc:534, under a 2026-12-04 status banner. Severity L.
  10. "DRAM ... ~6.9 GB usable across 3 regions" @ doc:168 vs root CLAUDE.md "~6.7 GB usable across 3 regions". Not verified against a boot log; listed as a discrepancy only (unverified which is right).
- Missing topics: the cold bring-up power rule (touching an unpowered block raises "Unhandled Exception in EL3"), with the guards that implement it (`pcie_c8_guard.h`, `tegra_i2c_bus_is_powered`, the `check-*` Makefile targets). That rule is now the practical form of "what is reachable", and today it lives only in root CLAUDE.md.
- Overlap with: jetson-boot.md peripheral table (jetson-boot.md:150-155); docs/archive/investigations/jetson-el2-bringup.md (source of §3); root CLAUDE.md "CBB Firewall".
- Numbers stated: doc:268 GR context 513,280 bytes (kexec era, no sha); doc:47 `0x0000C561` readback (kexec era, Apr 17). None are performance figures.
- Contradictions where the CODE may be wrong: none.
- Verdict: **rewrite (M)**. Keep a ~100-line current doc: what CBB is; reachable vs blocked table (UARTA, OP-TEE carveout, fuses, QSPI, INA3221 if confirmed); the "unpowered block = EL3 SError" rule and the guards; §6 paths A-D as one short section. Archive the April §5 GPU narrative and §7/§8.

##### docs/jetson-pcie-investigation.md (918 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: developer/lab-operator (Resolution, lines 1-276); historical (History, lines 278-918: April kexec experiments).
- Stale or wrong claims:
  1. History bullet "'BPMP clock gating during kexec' ... and the reason SLM-OS refuses the RJ45 on kexec boots" @ doc:288-290 (present tense). Truth: there is no kexec boot; -21 is reachable only on QEMU DIRECT (`kernel/drivers/pcie/pcie_c8_guard.h`; the doc's own status @ doc:14-17). Severity L.
  2. History "Next steps as seen in April 2026 (superseded)": "BPMP MRQs don't work from SLM-OS (#190)" @ doc:902-905. Labelled superseded. Severity L, only because it is in a doc a reader finds as the C8 reference.
  3. Verified correct: file paths (`pcie_tegra234_c8_cold.c`, `pcie_tegra194.c`, `pcie_c8_guard.{h,c}`); shell commands `c8`, `pcietrain`, `rtldiag` (`kernel/src/shell.c:197-210`); refusal codes -20..-24 (`pcie_c8_guard.h:42-47`) and -39 (`pcie_tegra194.h:66`); `g_c8_msi_page` (`pcie_tegra234_c8_cold.c:311`); `test_c8_msi_page_reserved_from_pmm` (`kernel/tests/test_pcie_tegra_cold.c:641`); SPI 356/357 (`pcie_tegra194.h:286,323`); `make check-c8-guard` (`Makefile:1760`) and `check-pcie-c8-cold-order`; every evidence path under `docs/evidence/nic-25/` exists.
- Missing topics: the open follow-ups #1301 (PHY RAM code, OPEN) and #1302 (SG TX, OPEN) are in root CLAUDE.md and networking.md but not here (they are NIC, not C8, so this is acceptable).
- Overlap with: networking.md "Onboard RJ45" (deferred, networking owner); deploy/jetson-uefi-direct.md (boot-time fast path, doc:232-249 repeats it); root CLAUDE.md RJ45 paragraph.
- Numbers stated:
  - doc:205-215 C1: L0 10/10, MSI-X 500/500, median latency 16.5-17.4 us, p99 ≤19.9 us, L0 at 37.29-37.59 s on the SoC counter, 38.93/39.16/39.25 s from power_cycle; Linux median 51.65 s. Provenance partial: board jetson-nano-2, UEFI 36.4.7, patched BL31, branch `nic-25/rtl8168-uefi`, evidence bundle; missing sha (the bundle.json has none) and exact date ("November 2026").
  - doc:217-220 C4: ping 47.25 s median (46.70-48.86), Linux 61.05 s, warm 41.51 s. Same provenance gap.
  - doc:234-246 boot window 21.6 s -> 16 ms; 60.8 s first-run median. Partial (no sha).
- Contradictions where the CODE may be wrong: none.
- Verdict: **split**. Rename lines 1-276 to `docs/jetson-pcie-c8.md` (or keep the name) as the C8 bring-up reference; small edit (S). Move the History (doc:278-918) to `docs/archive/investigations/jetson-pcie-kexec-2026-04.md`.

##### docs/jetson-tcu.md (267 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3)
- Purpose / audience: historical. December 2025 notes on failed attempts to write the TCU through HSP mailboxes, with an April 2026 "resolved" banner on top.
- Stale or wrong claims:
  1. The footer "*Status: TCU not viable for bare-metal. USB-serial adapter also blocked by CBB firewall.*" @ doc:267 contradicts the header "**Status:** RESOLVED (April 2026) — TCU RX works via HSP mailbox at EL2" @ doc:5. Truth: `kernel/include/platform.h:103` (`UART_BASE 0x0C280000`, UARTC) and `:134` (`TCU_RX_MBOX 0x03C10000`). Severity M.
  2. "### 1. USB-Serial Adapter (Recommended)" over UARTA 0x03100000 @ doc:231-238. Truth: UARTA is blocked by CBB even at EL2 (`kernel/include/platform.h:93-100`; root CLAUDE.md serial table). Severity M.
  3. The architecture diagram shows CCPLEX TX/RX through "AON HSP 0x0c150000" @ doc:22-29. Truth: TX goes straight to the UARTC THR and RX comes from TOP0_HSP SM0 at 0x03C10000 (`platform.h:118-134`). Severity M.
  4. "See Also ... Even with USB-serial adapter, bare-metal UART access is blocked by CBB firewall" @ doc:261. Truth: UARTC works. Severity L.
  5. "### 2. Boot via U-Boot Instead of kexec" @ doc:240-242. Labelled superseded. Severity L.
- Missing topics: none. The working path is covered by jetson-boot.md:111-134 and platform.h comments.
- Overlap with: jetson-boot.md "Serial console" (jetson-boot.md:111-134), which is current and links here "for TCU architecture details" (jetson-boot.md:134); root CLAUDE.md serial table.
- Numbers stated: none.
- Contradictions where the CODE may be wrong: none.
- Verdict: **split** (revised after critic round 1: it still describes the live console path and is cited by `docs/jetson-boot.md:134,272`). Move the HSP/mailbox reference (TRM §8.6 tables, doc:34-111) into jetson-boot.md's serial section and repoint those links; then archive the dead-end log (docs/archive/investigations/jetson-tcu.md).

---

#### Area summary

- Counts by verdict (9 docs): keep 0; rewrite 2 (imx219-driver-notes -> `docs/jetson-camera.md`, M; cbb-report, M); split 2 (rtcpu-ivc notes, pcie-investigation); merge 1 (tegra-gpio notes into jetson-camera.md); archive 4 (imx219-plan, nvcsi notes, vi notes, tcu). Deferred: none.
- The 5 most harmful stale claims:
  1. cbb-report:219 and :166 present Jetson preemption as cooperative and timer IRQs as undeliverable. HW tick is the default (`Makefile:83`).
  2. cbb-report:225-227 lists BPMP IVC as CBB-blocked, contradicting its own §3 correction. Every cold bring-up depends on BPMP.
  3. cbb-report:252-258 says channel creation needs the Linux-side helper. SLM-OS creates its own (#1088); the helper is gone (ADR 0018).
  4. vi-notes:68-72 and rtcpu-notes:1015-1021/1163-1184 end on "capture fails, sensor init is the next PR" (status=14). Capture has worked since PR #813 and after UEFI-direct (#1235).
  5. imx219-plan:597-634 and :966-967 say NVCSI MMIO is reachable and the plan uses direct-MMIO Option A. NVCSI is RTCPU-exclusive (nvcsi-notes:328-352) and the shipped path is RCE-only (`imx219.c:967-990`).
- Code-side items worth issues:
  - IMX219 frame rate: the 30 fps target (doc:286; `imx219.c:608,1029`) vs a measured SOF spacing of 66.65 ms (15 fps, driver-notes:789).
  - The `csidiag` help string says "port A ... PHY_STREAM_OPEN" but the command does a full port-B capture (`shell.c:207`).
  - The `nvcsi` help string presents a dead-end diagnostic as a bring-up (`shell.c:195`).
- Numbers the target docs should state that no doc provides with complete provenance:
  - Camera: capture latency/throughput (open cold/warm, capture, preprocess, inference) with sha + date + nvpmodel/EMC/GPU clocks + GPU-vs-CPU inference backend. Today: sha and board but no date/clocks/backend.
  - Camera: achieved frame rate (SOF spacing) with an explanation, given the 30 vs 15 fps discrepancy.
  - Camera: `boot_test` 10/10 reliability with date and image name.
  - RJ45/C8: L0 time from power-on, MSI-X latency, power-on-to-first-ping. Today: board, firmware and evidence bundle, but no sha or exact date. Throughput figures live in networking.md (deferred).
  - CBB: no measured reachability table with date/sha. The current table is an April kexec-era list plus later notes. A one-shot `peek` sweep after UEFI-direct, with power state recorded per block, would give the reference doc a sourced table.

### Area D1b: deploy, lab and demos

Auditor D1b. Repo HEAD a0f8ef54 (2026-12-06). Read-only audit; no builds, no lab tools.
Shell command registry checked against `kernel/src/shell.c:85` `builtin_commands[]` plus every
`{ "name", ...}` table under `kernel/` (548 names) and sub-verb `strcmp` dispatch in
`kernel/src/shell_sys.c`, `kernel/src/slm_shell.c`, `kernel/src/shell_clocks.c`.
Shell prompt is `#define SHELL_PROMPT "slmos> "` (`kernel/include/shell.h:17`).

Cross-cutting policy fact used below: CLAUDE.md ("Build-Deploy-Test Workflow": "All of it goes
through the labctl MCP server; never the labctl CLI") and `.claude/skills/deploy-and-test/SKILL.md:14`
("Use the labctl MCP tools only, never the labctl CLI"). Several docs still teach CLI commands.

---

##### docs/jetson-boot.md (285 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: Jetson boot chain, UEFI entries, image format, refusal of non-UEFI entry, serial, memory map, short deploy recipe, troubleshooting. Audience: lab-operator, developer.
- Stale or wrong claims:
  1. "Observe the console ... until "slmos>" (about 56 s from power-on)" @ docs/jetson-boot.md:215-216 → boot got about 21 s faster on 2026-12-01 when the caches-on stub copy landed (90bb8063, #25): "boot.S does the copy ... which took about 21 s on jetson-nano-2 (the fast path takes 16 ms; all 20 boots of the #25 C4 run took it" @ docs/deploy/jetson-uefi-direct.md:89-93, code `efi_prereloc_allowed` first added in 90bb8063. Current figures: "slmos> with eth0 and usb0 leased in about 47 s" @ docs/lab-operations.md:118; "plain power_cycle to slmos> ~35-40 s" @ .claude/skills/deploy-and-test/SKILL.md:37. The 56 s figure was added in eb094b73 (2026-11-03), before #25. Severity M (headline boot number).
  2. QEMU column "RAM Size | 128 MB (configurable)" @ docs/jetson-boot.md:184 → `QEMU_MEMORY := 1G` @ Makefile:258. L.
  3. "Baud rate: 115200 (firmware-configured, preserved by raw mode)" @ docs/jetson-boot.md:117: "raw mode" is a leftover from the Linux/kexec console handoff; no raw-mode step exists on the UEFI path (no code pointer for a "raw mode"; unverified wording, L).
- Missing topics: the #1329 "after an OS poweroff use power_off, wait 45 s, power_on" rule appears only as troubleshooting item 4 (docs/jetson-boot.md:239); the deploy recipe (lines 206-221) does not warn about it (SKILL.md:18 makes it a hard rule). GA10B firmware/SASS build prerequisites (`scripts/tools/fetch-ga10b-firmware.sh`, `scripts/cuda/ensure-oplib-shaders.sh`) are not mentioned in the build step.
- Overlap with: docs/deploy/jetson-uefi-direct.md (UEFI entries, refusal text, deploy loop, troubleshooting table, all duplicated in shorter form); docs/lab-operations.md "Deploying to Jetson" (same 4-step recipe, nearly verbatim); CLAUDE.md Jetson section.
- Numbers stated:
  - "about 56 s from power-on" @216: provenance none; predates #25 fast relocation (invalidated).
  - "near 0x25C870000" load address @76: matches stub log in jetson-uefi-direct.md:472; fine.
  - "~6.7 GB" usable RAM @184, "992 interrupt lines" @155/169, "100 Hz" tick @159: no provenance; not performance claims.
  - "reset 120 s later" (watchdog) @102: none.
  - "Network boot timeouts add ~5 minutes" @245: none.
- Contradictions where the CODE may be the wrong side: none found.
- Verdict: keep (S edit): fix the boot time, QEMU RAM, add the 45 s rule; consider trimming the duplicated deploy recipe to a pointer.

##### docs/deploy/jetson-uefi-direct.md (1274 lines, last touched 2026-12-05, 609e5a06 SLM: program fixture checked against a naive FP32 reference; drain host tests (#1371))
- Purpose / audience: the master Jetson document: EFI hand-off design, one-time board setup and from-scratch provisioning, models on disk, deploy script reference, host checks, what works (USB, RJ45, camera, GPU, oplib, GPU program, goldens, outcheck), 19 findings, troubleshooting. Audience: lab-operator + developer + researcher (mixed).
- Stale or wrong claims:
  1. "Status (2026-11-03): boots to the slmos> shell 10/10 on jetson-nano-2 ..., and 10/10 on jetson-nano-1 with the pre-#1088 build" @ docs/deploy/jetson-uefi-direct.md:16-18 → a month-old status block against pre-#1088 and pre-#25 builds; the current default boot (nano-2 BootOrder 0009) and fast relocation (90bb8063) are only in the second status block (34-38). Not false, but stale as a "status". M.
  2. "Models from disk ... 20/20 cold boots verified it, 55.6 s from power-on to slmos>" @ :526 → measured in c69438a2 (2026-11-07), before the caches-on stub copy (90bb8063, 2026-12-01) removed ~21 s (doc's own :89-93). M.
  3. "boot_test --count 10 | 10/10, 56.6 s each to slmos>" @ :750 → measured at 31c64b4d (2026-11-29, per :744), also before 90bb8063. The camera result stands; the boot time is stale. L.
  4. "From the SD-Linux reboot to the prompt takes about 40 s" @ :459 (added eb094b73, 2026-11-03) vs SKILL.md:37 "banner ~40 s after the script's reboot, slmos> a few s later" (2026-12-02) vs :594 "within about 47 s" (power_cycle, eth0 leased). Three different, undated-or-pre-#25 numbers for one quantity. M.
  5. "slm load takes 346 ms" @ :526 vs "slm load does feel it: 590 ms at 204 MHz" @ :350: consistent only if 346 ms is at 3199 MHz; neither says build or date. L.
  6. "Still open: ☐ the operator cable-pull re-test on the final image ...; ☐ the final integrated Linux and SLM-OS bench run" @ :575-578: TODO markers in a guide; status of #25 follow-ups should live in an issue. L (unverified whether done).
- Missing topics:
  - The #1329 power rule (OS poweroff → power_off, ≥45 s, power_on; SKILL.md:18) is absent from this guide (grep "1329" finds nothing here).
  - `scripts/tools/fetch-ga10b-firmware.sh` (exists) is not named; :790-791 only says the firmware is "auto-detected at ~/jetson-ga10b-firmware".
  - No single boot-time table (power-on → banner → slmos> → eth0 lease) with build sha.
- Overlap with: docs/jetson-boot.md (most of "How the hand-off works", entries, refusal, troubleshooting); docs/lab-operations.md Jetson sections (board layout, ways back to SD Linux, deploy recipe); SKILL.md (deploy script exit codes, F11 procedure, boot_test recipes: near-verbatim); docs/networking.md "Onboard RJ45" (iperf numbers); docs/design/slm-gpu-program.md / ADR 0003-0006 (GPU program, goldens, recovery); CLAUDE.md Jetson section (findings, guards). Sections "SLM GPU program", "Real-model golden", "outcheck", "Program fixture" (:881-1073) are developer/researcher material, not deployment.
- Numbers stated (provenance):
  - Relocation copy 21 s vs 16 ms @ :91-93: partial (board, evidence file, run C4; no sha in text, evidence path given).
  - Model read 780 ms NVMe / 68 s SD, 1.04 GiB, 20/20, 55.6 s, slm load 346 ms @ :526: partial (no sha/board/date in text; commit c69438a2); 55.6 s invalidated by #25.
  - CPU inference TTFT 155.8 s, 0.400 tok/s at EMC 3199 MHz; 165.6 s / 0.384 tok/s at 204 MHz; slm load 590 ms @ :345-350: partial (prompt file and token count given; no board, build sha, date, CPU clock; commit c69438a2, 2026-11-07). Code note "single-threaded until the worker pool lands" still true (runtime/src/slm/session.rs:220).
  - jetson-uefi-loop: 9/9 PASS, 125-128 s per run, build 20261130031517, nano-1, 2026-12-02 @ :381-384: complete (warm reboots, stated).
  - RJ45: 10/10 cold+warm, first ping 47.25 s median (Linux 61.05 s), iperf3 TCP 941.5/940.6, UDP 950/950, 1 GiB 9.140-9.147 / 9.142-9.143 s, Linux 9.127-9.320 s @ :560-567: partial (board, evidence dir; no sha in text; evidence dir presumably has it).
  - "within about 47 s" eth0+usb0 leased @ :594: none (no date beyond 2026-11-30 context, no sha).
  - F11 window stats 9/31 misses, 21/21, Down lost 2/23, menu 10-15 s @ :616-626: complete for what it is (2026-12-02, nano-2).
  - nano-1 off-time threshold 14 s (2026-11-03, 1 s steps) @ :294-301: complete.
  - Camera table at 31c64b4d, nano-1 @ :744-757 (SOF-EOF 23.279 ms, open 327/47 ms, capture 65 ms, inference 2 ms): complete; boot time 56.6 s pre-#25.
  - GPU recovery ~125 ms, consumers correct within ~0.2 s, 25 recoveries one boot @ :926-931: partial (board; no sha/date).
  - Finding 13: MNIST 146 ms → 0.41 ms per run (kexec 154 → 0.30 ms) @ :1152-1161: partial (no sha/board); kexec numbers historical.
  - Fan: level 70 ≈1400 rpm, 255 ≈5500 rpm, idle 53.4→56.3 °C fan off / 48.3 °C auto @ :1210-1212: partial (nano-2; no date/sha).
  - EMC 63 checks no drop @ :1229: partial.
  - SASS ~88 KB, pool 320 KB, QMD pool 1024 x 256 B @ :849-854: sizes, fine.
- Contradictions where the CODE may be the wrong side: none found. Spot checks all matched: deploy-script options and exit codes 3/4/5, BOOT/PREV/ESP_WAIT_SECS (scripts/jetson-uefi-deploy.sh:16-26, 113-135, 275, 377-397); loop script arm/disarm/ENTRY_LABEL (scripts/jetson-uefi-loop.sh:7-42); every make target named (test-qemu-uefi, test-jetson-uefi-layout, check-cam-i2c-cold-order, check-pcie-c8-cold-order, check-c8-guard, check-nic25-wiring, check-imx219-session, check-jetson-entry-order, check-emc-rate-path, jetson-real-golden, slm-real-golden-host, test-boot-entropy-host, test-ga10b-bringup, runtime-test) exists in Makefile; every cited file path exists; shell verbs `c8 rtl rtldiag pcietrain camstate csidiag imx219 rcediag clocks [emc] thermal [fan|log] timdiag peek nvgpu (cold race/recover/check, oplib vmrace/vmhold/wpool/dispatch-rmsnorm) slm (outcheck, golden, gpu ops/inject/opcheck) net linklog/dhcpbench rtl linkflap bulk iperf3 lua-admin kernel` all registered; log strings `reloc: stub copy, caches on` (kernel/arch/arm64/efi_stub.c:787), `prerelocated flag:` (kernel/src/main.c:344), `pcie: no backend available` (kernel/drivers/pcie/pcie_core.c:473) present.
- Verdict: rewrite (L). Content is accurate but the file mixes four audiences in 1274 lines. Split: (a) deploy/lab-operator guide (setup, provisioning, deploy script, boot_test recipes, ways back to SD Linux, troubleshooting); (b) Jetson bring-up reference (XUSB, C8, camera, GA10B, findings) → its own doc or merge into docs/jetson-boot.md; (c) GPU program/golden/outcheck/fixture sections → docs/design/slm-gpu-program.md. Refresh boot times on a post-90bb8063 image.

##### docs/deploy/pi5-sdcard.md (300 lines, last touched 2026-05-16, ed522b54 docs: archive 20 closed/shipped plans + one-shot investigations (scrub pass 1) (#954))
- Purpose / audience: no-SDWire Pi 5 provisioning from a Pi OS Lite image, host-side kernel update, maintenance-OS update, in-place tryboot update, revert, troubleshooting. Audience: lab-operator, new hardware owner.
- Stale or wrong claims:
  1. "slmos> kernel stage /mnt/files/slmos.bin     # → 0:/slmstore/staged.img" and "kernel promote # copy staged.img → kernel_2712.img" and "kernel rollback # clear flag + remove staged.img" @ docs/deploy/pi5-sdcard.md:221-229 → `kernel stage` writes `tryboot.img` + `tryboot.sha` on FAT partition 1; promote *renames* `tryboot.img` over `kernel_2712.img`; rollback deletes `tryboot.img`/`tryboot.sha` (kernel/include/kernel_cmd.h:14-30; deploy/pi5/tryboot.txt `kernel=tryboot.img`; deploy/pi5/README.md "Selects kernel tryboot.img"). M (an operator checking the card would look for the wrong file).
  2. Expected boot output ends with "slm> " and "The slm> prompt confirms boot completed" @ :147-150 → prompt is "slmos> " (kernel/include/shell.h:17). M (wrong capture pattern).
  3. "Pi 5 board with up-to-date EEPROM | Sep 2024 firmware minimum" @ :29 → Sep 2024 is the only working build; "Updating the Pi 5 EEPROM firmware from Sep 2024 to any version after Jan 2025 breaks bare-metal RP1 UART access" (docs/pi5-baremetal-status.md:422-426). "minimum" and "up-to-date" are the opposite of the truth. M.
  4. "Do not upgrade past the tested version without checking the memory note at pi5_eeprom_findings.md" @ :29 → that file is a private assistant memory note, not in the repo (no such file under the tree). L.
  5. "Use this path when the target board has no SDWire interface (for example, pi-5-2 in the capstone lab)" @ :3 → records lab wiring that docs/lab-operations.md:24-37, 186-188 says belongs only to labctl ("Which board uses which model follows the labctl SDWire assignments, which change"). L.
  6. "Firmware past the Sep 2024 build has changed the RP1 initialization sequence" @ :286 vs docs/pi5-baremetal-status.md:345/422 "after Jan 2025". L.
  7. Install script copies `config.txt` and `tryboot.txt` but not `armstub8-2712.bin`, while `deploy/pi5/config.txt` (and tryboot.txt) set `armstub=armstub8-2712.bin` (deploy/pi5/config.txt last line; added 47422795, #134 Track C) and a stock Pi OS Lite bootfs does not ship that file. The provisioned card's state is not what the doc's file table (:101-109) says. H for first-time provisioning (unverified what the firmware does with a missing armstub; at minimum the doc and config disagree).
  8. `picocom -b 115200 /dev/ttyUSB0` @ :139, :270 → fine for a personal bench, but for lab boards contradicts CLAUDE.md "NEVER running nc or picocom directly". Needs a one-line scope note. L.
- Missing topics: where `armstub8-2712.bin` comes from (Makefile:419-443 `armstub-pi5` builds a ~256-byte stub from kernel/arch/arm64/armstub8-2712.S; tools/tfa-patches/README.md:150-158 deploys a TF-A `bl31.bin` under the same name; which one is current is stated nowhere in the deploy docs). Hardware timer preemption default on Pi 5 (Makefile SECONDARY_PREEMPT) is not mentioned; nor model files for Pi 5.
- Overlap with: docs/deploy/pi5-sdwire.md (in-place update section is cross-linked), docs/pi5-dual-boot-setup.md (maintenance layout), docs/lab-operations.md "Hardware Reference" (same pin table), deploy/pi5/README.md (tryboot mechanics, more accurate).
- Numbers stated: "~5 MB" slmos.bin @ :58: none (unverified); "≥ 2 GB" card; "within 2 s of power-on" firmware preamble @ :270: none.
- Contradictions where the CODE may be the wrong side: none (the doc is the stale side on staged.img).
- Verdict: rewrite (M): fix tryboot file names, prompt, EEPROM wording; add armstub provisioning; drop board names.

##### docs/deploy/pi5-sdwire.md (186 lines, last touched 2026-11-02, ef27c946 docs: defer lab configuration to labctl; x86 deploy guide for the SD-card test-pc setup (#1083))
- Purpose / audience: SDWire-first Pi 5 deploy via /deploy-and-test or manual sdwire_update; expected output; troubleshooting. Audience: lab-operator.
- Stale or wrong claims:
  1. "Bare-metal SLM-OS has been validated against March 2025 firmware" @ docs/deploy/pi5-sdwire.md:178 → Sep 2024 only; "any version after Jan 2025 breaks bare-metal RP1 UART access" (docs/pi5-baremetal-status.md:422-426; docs/lab-operations.md:53 "Sep 2024 firmware (do NOT update"). Also claims pi5-sdcard.md §Troubleshooting shows "how to verify / revert" firmware; it does not. H (would lead an operator to flash a breaking EEPROM).
  2. CLI recipes `labctl sdwire update ... --copy`, `labctl power cycle`, `labctl connect`, `labctl serial capture ... --until "slmos>"`, `labctl health-check`, `labctl sdwire list` @ :95-97, :106, :114, :120, :162-163, :170, and "labctl CLI or MCP access" @ :37 → project rule is MCP only (CLAUDE.md "never the labctl CLI"; SKILL.md:14). M (policy).
  3. "End-to-end the cycle takes ~30 seconds ... (Pi 5 boot is ~5 s ...)" @ :135 vs SKILL.md:37 "Boot to prompt ~15 s" for Pi 5 and SKILL.md:146 capture timeout 90 s. Conflicting, both without provenance. M.
  4. "the lab's pi-5-1 card boots without kernel_address" @ :177 → per-board card state in a doc that says board config is labctl's (same doc :8-9). L.
  5. Workflow says the card may carry the maintenance-OS dual-boot layout and still be deployed by SDWire (:5-7, :26), while SKILL.md:86 stops unless "An SLM-OS card has a single FAT partition labelled SLMOS. Pi OS cards are multi-partition ... If the layout is not what the run expects, stop and ask." Doc and skill disagree on whether a dual-boot card is a normal SDWire target. M.
- Missing topics: the skill's backup/restore convention (`<kernel>.new`/`.prev`, restore renames, SKILL.md:94-104, 174-179) is summarized but the manual workflow (Step 2) shows a copy with no backup and does not warn that `boot_test` with `image`/`dest` overwrites without backup (SKILL.md:220). Worktree images: labctl reads only allowed paths; how to stage a worktree build is not documented (SKILL.md:61 says build/kernel is allowed; no doc covers worktrees).
- Overlap with: docs/lab-operations.md "Full Deploy Workflow" (:218-251), SKILL.md Pi 5 steps, deploy/pi5/README.md.
- Numbers stated: "~30 seconds" cycle, "~5 s" Pi boot @ :135: none; "delays under about 2 s ... intermittent boot failures" @ :109: none.
- Contradictions where the CODE may be the wrong side: none.
- Verdict: rewrite (S): MCP-only recipes, correct firmware version, reconcile boot time and dual-boot-card stance with the skill.

##### docs/deploy/x86-64-ssd.md (180 lines, last touched 2026-11-02, ef27c946 docs: defer lab configuration to labctl; x86 deploy guide for the SD-card test-pc setup (#1083))
- Purpose / audience: test-pc UEFI disk image on an SDWire SD card: BIOS settings, build, flash_image, boot, serial-only interaction, recover to Ubuntu. Audience: lab-operator.
- Stale or wrong claims:
  1. "check recent changes under kernel/arch/x86_64/ and cmake/x86-disk.cmake" @ docs/deploy/x86-64-ssd.md:160 → no `cmake/x86-disk.cmake` (cmake/ holds only gen_build_info, gen_eviction_mlp_weights and two toolchain files); the disk target is defined in CMakeLists.txt:2830-2915 (`slmos-x86-disk`). L.
  2. CLI equivalents `labctl serial send/capture`, `labctl connect test-pc`, `labctl sdwire host|dut test-pc`, `labctl serial capture test-pc --until "slmos>"` @ :94-96, :104-105, :110-111, :122 → MCP-only rule (CLAUDE.md; SKILL.md:14). M (policy).
  3. File name "x86-64-ssd.md" is acknowledged as historical (:7). L (rename to x86-64-sdwire.md).
- Missing topics: `make x86-hw-validate PLATFORM=X86_64 SLMOS_LABCTL=1` (Makefile:849-860) runs flash + boot_test --count 10 + multitask + bench smp on test-pc via scripts/tests/x86-multitask-boot-test.sh; not mentioned. The x86 kexec research harness (`make kexec-deploy`, Makefile:803-845, scripts/x86-kexec-deploy.sh) is only pointed at via the status doc.
- Overlap with: docs/lab-operations.md test-pc table (:57-64); docs/testing/test-pc-linux-vfio-setup.md.
- Numbers stated: 128 MB image, 64 MB ESP, "9-check structural validator" @ :60/:160 (matches scripts/tests/verify-x86-disk.sh: 6 shell checks + 3 in the embedded Python block; size 128 MB at :31-35); "about 12 s" for a 128 MB write @ :76: none; "slmos> ... about 15 s after power-on" @ :82: none; Ubuntu SSH "about 30 s later" @ :108: none.
- Contradictions where the CODE may be the wrong side: `scripts/tests/x86-multitask-boot-test.sh:70-103,200` (behind `make x86-hw-validate`) drives the labctl CLI (`labctl sdwire flash`, `labctl boot-test`, `labctl port list`, `labctl serial capture`), which the project's MCP-only rule forbids; either the rule needs a scripted-CLI exception or the script is out of policy. Issue candidate.
- Verdict: keep (S): rename, fix cmake path, MCP-only recipes, add x86-hw-validate.

##### docs/lab-operations.md (491 lines, last touched 2026-12-05, d40c7ef0 docs: ADR 0018 board-side kexec leftovers removed (2026-12-04/05) (#1369))
- Purpose / audience: lab hardware inventory not held by labctl, power/serial/SDWire usage, Pi 5 and Jetson deploy summaries, Jetson net-smoke, troubleshooting, header pinouts. Audience: lab-operator.
- Stale or wrong claims:
  1. "Both boards use the same layout ...: JetPack on the microSD card is the default cold boot and the deploy host" @ docs/lab-operations.md:68-70 → jetson-nano-2 has booted UEFI-direct SLM-OS by default since 2026-11-30 (same doc :118, :122; docs/deploy/jetson-uefi-direct.md:582-594; SKILL.md:53). M.
  2. "extlinux default: primary kernel (other entries: kexec leftovers, above)" @ :104 and :121 → same doc :79-86: those extlinux entries were removed 2026-12-04/05 and "The L4TLauncher menu now offers only "primary" on both boards". Internal contradiction. M.
  3. WITHDRAWN after critic round 1 (moved to unverified): "Serial adapter requirement: Must be CP2102 ... on the debug header" @ :297-299. This line describes the TCU console path, not UARTA, and the repo also calls the USB-C port device-mode (`docs/deploy/jetson-uefi-direct.md:665-666`, `docs/lab-operations.md:428`). D0 used no lab tools, so whether an external adapter is required is unverified. D2 batch 5 must read the Jetson serial device from labctl before editing it.
  4. "Jetson 40-Pin Header Serial | 8 UART1_TX | 10 UART1_RX" table @ :476-484 → that is UARTA (0x03100000), blocked by the CBB firewall and unused by SLM-OS (kernel/include/platform.h:93-100 comment: "Uses UARTC (0x0C280000) instead of UARTA (0x03100000)"). Misleads an operator into wiring a dead port. M.
  5. "Manual recovery with labctl stopped is covered under "SDWireC Commands" above" @ :242-243 → heading is "SDWire Commands (emergency only ...)" @ :196. L.
  6. Quick Reference and recipes use the CLI (`labctl power on/off/cycle`, `labctl connect`, `labctl status`, `labctl health-check`, `labctl edit --cycle-delay`) @ :13-18, :107, :137-140, :154, :234-236, :393, :440-441 → MCP only (CLAUDE.md; SKILL.md:14). M (policy; this is the doc operators read first).
  7. "Camera | The IMX219 JetsonIO overlay used by the camera work was not reapplied after the reflash" @ :110 → the camera works after a UEFI-direct boot on jetson-nano-1 without any Linux overlay (docs/deploy/jetson-uefi-direct.md:744-757, measured on nano-1 at 31c64b4d; cold run `tegra_i2c_cam_boot_hook`, kernel/drivers/i2c/i2c_tegra_cold.c). The row reads as "camera unavailable on nano-1". L.
  8. Board State table header "Current state (2026-11-30)" @ :290 and footer "Updated: 2 November 2026" @ :491 while content was edited 2026-12-05. L.
  9. Publishes root password [redacted] and user [redacted] @ :109, :126 in a public repo. Not stale, but a security note for the owner. (flag)
- Missing topics:
  - #1329: after an OS-initiated poweroff, never power_cycle a Jetson; power_off, ≥45 s, power_on (SKILL.md:18). Recovery step 1 (:367) says "Power cycle the board" unconditionally.
  - labctl MCP serializes calls across boards (CLAUDE.md "One labctl server runs one call at a time"), and the claim/release/restore-power etiquette (SKILL.md Step 1b and Step 5): absent.
  - MCP tool names for each operation (the doc is CLI-first).
  - Pi 5 card layouts per model (single-partition SLMOS card vs dual-boot) and which one the skill accepts.
  - Where armstub8-2712.bin comes from and which build is current (:249 lists it as "EL3 stub for GIC group configuration" only).
  - Staging images built in a git worktree for labctl (allowed read paths).
- Overlap with: docs/deploy/jetson-uefi-direct.md (board layout, ways back to SD Linux, deploy recipe), docs/jetson-boot.md (deploy recipe), SKILL.md (net-smoke section nearly verbatim at :330-359 vs SKILL.md:233-244), docs/deploy/pi5-*.md, CLAUDE.md (labctl rules).
- Numbers stated:
  - nano-1 off-time threshold 14 s (2026-11-03, 1 s steps) @ :107: complete.
  - "slmos> with eth0 and usb0 leased in about 47 s" @ :118, :418-419: partial (board, since 2026-11-30; no sha, no method/count).
  - "about 65 s from power-on to login" SD Linux @ :118, :371-372, :416-417: partial (nano-2, 2026-10-29; no method).
  - APX "about 3 s after power-on" @ :429: none.
  - Net smoke 3 boots 12/12; iperf3 eth0 185-251 Mbit/s, usb0 15-18 Mbit/s from a Wi-Fi host @ :352-354: partial (board, date; no sha; host on Wi-Fi so not a NIC measurement).
  - Pi 5 "sleep 15" @ :235: none.
- Contradictions where the CODE may be the wrong side: none in code; policy vs script conflict noted under x86-64-ssd.md.
- Verdict: rewrite (M): MCP-first, remove internal contradictions and the dead Jetson header-UART material, add #1329 and the serialization/claim rules, move deploy recipes to pointers.

##### docs/demo.md (331 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 ... (#1360))
- Purpose / audience: Industrial IoT Lua demo plus demo_menu, multiproc and Hailo scripts. Audience: new-reader / presenter.
- Stale or wrong claims:
  1. "Five scripts are embedded at boot" (table of five) @ docs/demo.md:14-25 → eleven scripts are embedded: demo, demo_menu, demo_auto, multiproc_demo, demo_hailo, admin, imx219_mnist, camera_heatmap, camera_sweep, camera_flatfield, camera_metrics (kernel/src/demo_scripts.S:40-141). M.
  2. Prompt `slm>` in Prerequisites and every example @ :45, :56, :65, :94, :108-110 → "slmos> " (kernel/include/shell.h:17); the doc itself uses `slmos>` at :308, :318. M.
  3. "Normal readings (23, 31, 42)" and "Anomalous readings (78, 95)" @ :181, :184 → `normal_values = {23, 31, 18, 42, 29}`, `anomaly_values = {78, 95, 62}` (scripts/demo.lua:129, :146); the doc's own Expected Output says five and three (:239-240). L.
  4. "Numbered menu with thirteen options" @ :68 → 14 entries (keys 1-9, h, t, p, s, q; scripts/demo_menu.lua:550-563); the doc's own table lists 14. L.
  5. Hailo demo described as working end to end: "Infer — slm.hailo.infer(...) pushes the input tensor ... and returns the raw output tensor", "Benchmark ... FPS and latency percentiles", "Report ... so the reviewer sees actual NPU output" @ :113-134 → SLM-OS Hailo inference never completes ("Inference never completes ... the firmware never consumes it", docs/hailo-inference-wedge.md:28-34; closed as a documented limitation) and the Hailo path is frozen (docs/adr/0017-hailo-path.md; wedge doc banner "Frozen (2026-11-14, #1254, ADR 0017)"). H (a presenter would run it expecting output).
  6. "slm.sched_policy() returns the active scheduling policy (e.g., round_robin or ai_ppo)" @ :157 → no `round_robin` policy; registered names are heuristic, ai_mlp, ai_ppo, ai_xgb (kernel/sched/sched_heuristic.c:172, kernel/sched/ai/sched_ai.c:279,372, kernel/sched/ai/sched_xgb.c:153). L.
- Missing topics: the camera demos (`demo_imx219_mnist.lua`, camera_* scripts, Jetson UEFI-direct, docs/deploy/jetson-uefi-direct.md:522) and the SLM (Qwen2.5-1.5B) demo path (`slm load` / `slm launch`) are not in the demo doc at all; `demo_auto.lua` has a table row but no section.
- Overlap with: docs/demo-admin.md (admin.lua), docs/lua.md / shell docs for slm.* API (not audited here).
- Numbers stated: "~6–7 seconds" @ :59, "6–10 seconds" @ :252, Pi 5 "5/5 boot reliability ... approximately 6.6 seconds" @ :272-273: none (no date, sha, board); MNIST 26 KB @ :215 (models/test/mnist.onnx is 26143 bytes, ok); sensor_monitor 30 s timeout @ :315, :325 (kernel/src/component_runtime.c:39, ok).
- Contradictions where the CODE may be the wrong side: none.
- Verdict: rewrite (M): fix prompt, script list, readings; mark the Hailo demo as load/probe only (frozen, inference wedges); add camera and SLM demos; re-run on Jetson UEFI-direct (doc :276-283 says never re-run).

##### docs/demo-admin.md (335 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 ... (#1360))
- Purpose / audience: runbook for the admin TUI and the upload → launch → watch telemetry demo; pins literal output. Audience: presenter / lab-operator.
- Stale or wrong claims:
  1. "gpu use eviction on|off # scaffold — no eviction policy declares GPU yet" @ docs/demo-admin.md:292 and "eviction still accepts on/off as operator intent and emits a note: scaffold only … warning — no eviction policy declares a GPU forward pass yet (PR-5/PR-6 follow-up)" @ :307-309 → `mlp` and `cacheus` declare a GPU backend (#965) and `eviction` dispatches through `mlp` on Jetson (PR-6) (kernel/tests/test_eviction.c:1470-1481; kernel/src/help.c:1188-1196; runtime/src/lib.rs:1484-1499); the eviction GPU consumer runs on the cold channel (#1092, docs/deploy/jetson-uefi-direct.md:798-834). The "scaffold only" note now fires only when no GPU-backed policy is active. M.
  2. "Status: 2026-04-26" @ :3 → doc edited 2026-12-04; status date stale. L.
  3. "M5 ships READY engines for raw and mnist; HAILO and GGML are NOSYS until those runtimes land" @ :137-138 → matches the registry (kernel/src/model_engine.c:23-48), but GGUF inference has landed through the separate `slm` path (ADR 0003, `slm load`/`slm launch`), so "until those runtimes land" misleads; Hailo is frozen (ADR 0017), not pending. L.
  4. Footer box "| q quit  r refresh  1-7 page |" drawn 66 columns wide @ :77 vs the 80-column string in scripts/admin.lua:92; the runbook says "ASCII drift ... is itself a regression to file" (:13-15). L.
- Missing topics: telnet via `nc <JETSON_IP> 2323` is fine, but no mention that UEFI-direct Jetson has two NICs (eth0, usb0) with different addresses (docs/lab-operations.md:125). No link to the `slm` model path.
- Overlap with: docs/design/admin-telemetry-suite.md (spec), docs/design/gpu-policy-models.md (GPU toggles).
- Numbers stated: all output blocks are illustrative (decisions/s 842, p50/p90/p99 12/18/47 us, inference 189/412 us, tel counts) @ :109-170: none, and not labelled as illustrative; "17-file GA10B nvgpu firmware set (~1 MB)" @ :27 (scripts/tools/fetch-ga10b-firmware.sh:37-58 lists ~18 lines in REQUIRED_FILES; close, unverified exact count).
- Contradictions where the CODE may be the wrong side: model engine registry still says `ggml` NOSYS "M5 stub — separate spec" (kernel/src/model_engine.c:42-47) while GGUF models run through `slm`. If `model launch` is meant to be the unified entry (spec §10.2), the registry is stale; owner decision. Issue candidate (low).
- Verdict: keep (S): fix the eviction toggle text, status date, label sample numbers as illustrative, point to the `slm` path.

##### .claude/skills/deploy-and-test/SKILL.md (244 lines, last touched 2026-12-04, 2e612e48) — consistency check only
- Consistent with docs on: Jetson deploy script forms and exit codes, session images, F11 procedure, jetson-uefi-loop recipe, net-smoke steps, BootOrder of nano-2.
- Inconsistencies with docs:
  1. Pi 5 boot to prompt "~15 s" (SKILL.md:37) vs "Pi 5 boot is ~5 s" (docs/deploy/pi5-sdwire.md:135).
  2. Jetson power_cycle to slmos> "~35-40 s" (SKILL.md:37, 2026-12-02) vs 47 s (lab-operations.md:118; jetson-uefi-direct.md:594), 55.6 s (jetson-uefi-direct.md:526), 56 s (jetson-boot.md:216), 56.6 s (jetson-uefi-direct.md:750).
  3. Pi 5 card check "An SLM-OS card has a single FAT partition labelled SLMOS ... stop and ask" (SKILL.md:86) vs docs presenting dual-boot cards as normal SDWire targets (pi5-sdwire.md:5-7, :26; lab-operations.md:55) and pi5-sdcard.md producing a Pi OS `bootfs`/`rootfs` card (:50, :111-117).
  4. #1329 45 s rule is a hard rule in the skill (SKILL.md:18) but missing from lab-operations.md and jetson-uefi-direct.md.
  5. SKILL.md:242 "/mnt/files is RAM-backed on Jetson": code mounts the persistent boot-FAT LittleFS store first and falls back to a 1 MB RAM disk (kernel/src/main.c:575-609); whether Jetson always falls back is not stated in any doc (demo-admin.md:35-36 says "preferably ... persistent"). Unverified which applies on Jetson.

---

#### Area summary

- Verdict counts (8 docs): keep 3 (jetson-boot.md, x86-64-ssd.md, demo-admin.md; all S edits), rewrite 5 (jetson-uefi-direct.md L split, pi5-sdcard.md M, pi5-sdwire.md S, lab-operations.md M, demo.md M), merge 0, archive 0, deferred 0.

- Five most harmful stale claims:
  1. docs/deploy/pi5-sdwire.md:178 "validated against March 2025 firmware" → Sep 2024 only; post-Jan-2025 EEPROMs break RP1 UART (docs/pi5-baremetal-status.md:422-426). Could brick the console of a lab board.
  2. docs/demo.md:113-134 presents Hailo inference/benchmark as working → inference never completes (docs/hailo-inference-wedge.md:28-34), path frozen (ADR 0017).
  3. docs/deploy/pi5-sdcard.md provisioning omits armstub8-2712.bin though deploy/pi5/config.txt requires `armstub=armstub8-2712.bin`; and no deploy doc says which armstub (Makefile `armstub-pi5` stub vs TF-A bl31 per tools/tfa-patches/README.md:150-158) is current.
  4. docs/lab-operations.md:476-484: a 40-pin UART1 pinout for the Jetson console → console is UARTC via TCU; UARTA is CBB-blocked (kernel/include/platform.h:93-134). (The :297-299 adapter line is unverified, see item 3 of the record.)
  5. Jetson boot-time figures 55.6/56/56.6 s (jetson-uefi-direct.md:526, :750; jetson-boot.md:216) predate the 2026-12-01 caches-on stub copy that removed ~21 s (90bb8063; jetson-uefi-direct.md:89-93); the skill says 35-40 s. Runner-up: pi5-sdcard.md:221-229 `staged.img` vs `tryboot.img` (kernel/include/kernel_cmd.h:14-30), and lab-operations.md:68-70/:104/:121 contradicting its own nano-2 and kexec-cleanup rows.

- Policy issue across the area: lab-operations.md, pi5-sdwire.md and x86-64-ssd.md teach labctl CLI commands; the project rule is MCP only. `make x86-hw-validate` (scripts/tests/x86-multitask-boot-test.sh) itself drives the CLI. Needs an owner decision (rule exception for scripts, or port the script).

- Numbers the target docs should state that no doc currently provides with complete provenance (benchmark-campaign gaps):
  1. Jetson boot time on a post-90bb8063 image: power-on → firmware F11 prompt → banner → `slmos>` → eth0/usb0 DHCP bound, per board (nano-1 and nano-2), median and spread over ≥10 `boot_test` runs, with build sha, BootOrder path (cold vs BootNext vs warm loop), and whether models are on the ESP/NVMe.
  2. Pi 5 boot time to `slmos>` (currently "~5 s" vs "~15 s", no provenance), with EEPROM version, card type, sha.
  3. x86-64 test-pc boot time to `slmos>` ("about 15 s", none) and image flash time ("about 12 s", none).
  4. Jetson CPU-path SLM numbers (TTFT 155.8 s, 0.400 tok/s) re-measured with board, sha, CPU NDIV/MHz, EMC rate, date; plus the GPU-program equivalents on the same prompt (no deploy doc gives them).
  5. Model delivery timings (NVMe 780 ms / SD 68 s read, `slm load` 346 ms vs 590 ms) with sha, board and EMC state.
  6. Demo timings (demo.lua 6-10 s; Pi 5 6.6 s, "5/5") with sha/board/date, and a first Jetson UEFI-direct run of demo.lua (never done per demo.md:281).
  7. SD Linux reachability time on each Jetson under the current BootOrder (65 s figure is from 2026-10-29 when nano-2's default was SD Linux).
  8. Net smoke iperf3 from a wired host (current 185-251 Mbit/s is from Wi-Fi).

- What a lab operator needs that no doc provides:
  - One MCP-first operations page: labctl MCP tool per task, call serialization across boards, claim/renew/release, restoring the starting power state, confirmation tokens (single-use, 120 s).
  - The #1329 Jetson power rule in the operator docs (only in the skill and one troubleshooting bullet).
  - Pi 5 card inventory model: which layouts exist (single SLMOS partition vs dual-boot), how to identify them (`sdwire_info`), and which the deploy skill accepts.
  - armstub provenance and install step for Pi 5 cards.
  - How to stage a worktree build so labctl can read it (allowed read paths).
  - Getting GA10B firmware (`scripts/tools/fetch-ga10b-firmware.sh`) and the CUDA SASS (nvcc, `scripts/cuda/ensure-oplib-shaders.sh`) before a Jetson build: only demo-admin.md names the fetch script; the Jetson deploy guide does not.
  - A single current boot-time table (see gaps above) so a capture timeout and a "board is slow" judgement have a reference.

### Area D2: Pi 5 and Hailo

Auditor: D2. Repo HEAD a0f8ef54 (2026-12-06). Read-only audit.

#### Context established first

- **Hailo issues.** `gh issue view 682`: CLOSED, `NOT_PLANNED`, "Hailo inference dispatch: input boundary VDMA channel never advances". `gh issue view 1001`: CLOSED, `NOT_PLANNED`, "hailo: post-#999 IN-channel wedge". Timeline: #1001 was closed 2026-05-28 (no reason), then reopened and re-closed `not_planned` at 2026-10-22T02:21Z. #682 was closed `not_planned` 2026-05-12, reopened 2026-05-25, closed 2026-05-25, then reopened and re-closed `not_planned` 2026-10-22. #795 (RE plan) is CLOSED `COMPLETED`.
- **ADR 0017** (`docs/adr/0017-hailo-path.md:3-6,74-80`): "Status: deprecated; frozen (user, 2026-11-14, #1254) ... The Hailo code stays in the tree and keeps building ... No new Hailo work is done ... Deletion is not planned."
- **Hailo code is built by default on every ARM64 platform.** `CMakeLists.txt:880-898`: `inference_device_hailo.c`, `hailo_core.c`, `hailo_control.c`, `hailo_trace.c`, `hailo_cs_builder.c`, `hailo_cs_translator.c`, `hailo_tensor.c`, `hailo_vdma.c`, `hailo_infer.c`, `hailo_re_corpus.c`, `hailo_shell.c`, `hef_header.c`, `hef_parser.c` are built whenever PLATFORM != X86_64. `hailo_pi5.c` is RASPI5 only; `hailo_stub.c` is built on the other ARM64 platforms. The firmware blob is embedded only when `HAILO_FW_BLOB` is set (`CMakeLists.txt:1976`, `Makefile:318`). The shell `hailo` command exists, with subcommands `probe boot load runmodel infer dma-dump replay-step trace fwlog ...` (`kernel/ai_accel/hailo/hailo_shell.c`). Host tooling is still in the tree: `host-tools/hailo-re-driver/`, `host-tools/qemu-hailo8-stub/`, `host-tools/hailort-vm/`, `host-tools/hailo-ushim/` (`Makefile:905-930`), `scripts/capture-hailo-trace.sh`, `scripts/capture-hailort-ftrace.sh`, `scripts/hailo/compile_hef.sh`.
- **Consequence for verdicts.** The Hailo code is frozen, not removed. A doc that describes code still in the tree (lifecycle, protocol, corpus format, replay-step, toolchain) is reference for live code. A doc that is a phase plan or a test plan for work that ended (ai-hat-plan, dma-content-diff-plan) describes an abandoned plan: archive candidate. `hailo-inference-wedge.md` is the canonical result record: keep.
- **Pi OS on a lab Pi (for a Pi 5 Linux comparison).** Repo evidence: `docs/evidence/nic-25/PROGRESS.md:98`: "pi-5-2 (2026-11-30): renamed `autoboot.txt.disabled` to `autoboot.txt` to boot Pi OS p2/p3; no network in three boots ... the Pi OS install is the failing part. Restored (`autoboot.txt.disabled`)". `.claude/skills/deploy-and-test/SKILL.md:86`: "Pi OS cards are multi-partition, and pi-5-1 has carried both." The auto-memory note `pi5_2_card_layout.md` (2026-11-28, outside the repo) says the pi-5-2 card is p1 `SLMOS` + p2 `PIOS_BOOT` + p3 `PIOS_ROOT`, with `autoboot.txt` renamed to `.disabled` so SLM-OS boots by default. **Conclusion:** a Pi OS install exists on pi-5-2's card, but on 2026-11-30 it booted with no network. It must be repaired (or re-imaged) before a Pi 5 Linux comparison can run. Whether pi-5-1's card still has Pi OS is unknown from the repo; it needs a labctl `sdwire_info` check, which this audit could not run. #1393 (open): "pi-5-1: no Ethernet carrier (MACB PHY auto-negotiation times out on every build)" is a further obstacle on pi-5-1 for network benches.
- **What pi5-dual-boot-setup.md says about the layout** (`docs/pi5-dual-boot-setup.md:34-40`): a 29 GB card with three MBR primary partitions: 1 `SLMOS` FAT32 7.5 GB (Pi 5 firmware, SLM-OS `kernel_2712.img`, HEF/MNIST files, `autoboot.txt`); 2 `PIOS_BOOT` FAT32 7.4 GB (Pi OS `/boot/firmware`: its own `kernel_2712.img`, initramfs, overlays, `cmdline.txt`, `config.txt`); 3 `PIOS_ROOT` ext4 14.2 GB (Pi OS "Debian 13 Lite" rootfs). `autoboot.txt` on p1 has `[all] boot_partition=2` and `[tryboot] boot_partition=1` (`:55-61`), so a plain power-on boots Pi OS and `sudo reboot 0 tryboot` boots SLM-OS once; the doc says "Default today is Pi OS" (`:26-28`). It does not name which board carries the card (it mentions pi-5-1 at `:247` and `:370`). The memory note's layout matches the partition labels, but the default is the other way round (autoboot disabled, SLM-OS default) and the board is pi-5-2.

---

##### docs/hailo-inference-wedge.md (538 lines, last touched 2026-11-14, dc51107c Architecture record: rewrite architecture.md, backfill ADRs 0009-0017, ADR README (#1245))
- Purpose / audience: canonical write-up of the closed Hailo-8L boundary-channel wedge (#682/#1001/#1002/#1003): what works, the wedge signature, method, about 30 hypotheses, conclusion, reopen criteria. Researcher / new-reader (results) / historical.
- Stale or wrong claims:
  1. "**Status:** Closed as a documented limitation (2026-10-18)" @ :5, "Tracking: #682 ... #1001 ... All four are closed." @ :18-23. True, but the doc does not give the GitHub close reason or say that ADR 0017 froze the code; only the banner at :3 does. → `gh` stateReason NOT_PLANNED (2026-10-22); `docs/adr/0017-hailo-path.md:74-80`. Severity L.
  2. §1 table row "PCIe link training ... Evidence: `pi5-ai-hat-plan.md` Phase 1.5" @ :60 and "Firmware boot ... `pi5-ai-hat-plan.md` §8" @ :62 point at the plan doc, which is an archive candidate (below). If the plan is archived, these links need repointing. Severity L.
  3. A14 evidence "[`fact-sheets/gpu-inference.md`]" @ :255. That fact sheet's Hailo paragraph (`docs/fact-sheets/gpu-inference.md:37`) still says "Suspect: fw-internal SAGE1_ISP scrub trigger ... Awaiting Hailo support — see `docs/archive/investigations/hailo-support-ticket-draft.md`". That contradicts this doc's §6.2 ("No ticket was filed") @ :422. The stale side is the fact sheet (not in D2's file list; flag for whoever audits fact-sheets). Severity M (for the fact sheet).
- Missing topics: none needed for a closed record. Could state that the code still builds by default on ARM64 (`CMakeLists.txt:880-898`) and is exercised only by QEMU unit tests (`kernel/tests/test_hailo.c`, 8725 lines).
- Overlap with: hailo-protocol-architecture.md (TL;DR, Correction, ruled-out table, update 2026-05-28, reopen criteria: near-duplicate); pi5-ai-hat-plan.md §8-§10; hailo-dma-content-diff-plan.md status header.
- Numbers stated:
  - HailoRT 4,000–11,000 FPS @ :36; 4,332 FPS (2026-05-07) and 11,481 FPS (2026-05-25) @ :149-150: partial (date and board pi-5-1; HailoRT version v4.23 and model from the header; no `hailortcli` flags, batch size or power mode). Other docs give 5,541 FPS (`pi5-ai-hat-plan.md:1044`), 21,610 FPS (`pi5-ai-hat-plan.md:1205`) and 84,003 inferences in 2 s, about 42k/s (`hailo-protocol-architecture.md:31`) for the same model and board. The spread is not explained anywhere.
  - Firmware upload + handshake 120 ms vs Linux 282 ms @ :62: partial (no sha, no method beyond "instrumentation").
  - 500 ms settle → 0/10 boots CPU_ECC @ :62: partial (count, no sha).
  - 9 of 10 valid boots wedged @ :124-127; ECC averages 4.4 correctable / 5.2 fatal per load @ :135: partial (artifact path given at :519, no sha).
  - QEMU-stub pipeline: 46 corpus ops, about 144 s per iteration @ :193-194: partial.
  - Inter-RPC floor 50 ms → 250 µs @ :303: matches code (`kernel/inference/inference_device_hailo.c:446-456`).
  All of these come from the frozen, abandoned path; none needs re-measuring.
- Contradictions where the code may be wrong: none (closed investigation).
- Verdict: **keep** (canonical closed-result record; plain English, no second person). Small edits: state the GitHub close reason and the ADR 0017 freeze in the Status line, and repoint the plan links if the plan is archived. S.

##### docs/hailo-protocol-architecture.md (197 lines, last touched 2026-11-14, dc51107c ...)
- Purpose / audience: Hailo fw_control / VDMA protocol reference, the corrected "BAR4-primary" theory, the ruled-out table, the capture procedure for future Hailo work. Developer / researcher / historical.
- Stale or wrong claims:
  1. "[#1001] (closed 2026-05-28)" @ :13 and "#1001 is closed" @ :130 → #1001 was reopened and re-closed `NOT_PLANNED` on 2026-10-22 (GitHub timeline). Severity L.
  2. "the BAR4-RE attempt (PR #795 et seq.)" @ :114 → #795 is an issue (RE plan), CLOSED COMPLETED (`gh issue view 795`); `hailo-inference-wedge.md:178` calls it an issue correctly. Severity L.
  3. "None of these can land before the SLM-OS capstone deadline." @ :130 → the capstone is over (CLAUDE.md: "The `Capstone` milestone is closed"), and the reason nothing more is done is now the ADR 0017 freeze (`docs/adr/0017-hailo-path.md:74-80`). Severity L.
  4. "see memory `reference_cache_location.md`" @ :167 and "see memory `hailo_trace_toolkit.md` for why" @ :185 cite Claude auto-memory files that are not in the repo. A reader of the repo cannot follow them. Severity M (dangling reference in a reference doc).
  5. "Swap to Pi OS card on the lab board." @ :171. No lab board currently has a working Pi OS with network: `docs/evidence/nic-25/PROGRESS.md:98` (pi-5-2 Pi OS had no network on 2026-11-30). Severity L (the doc is frozen reference).
  6. The "Superseded" sections (§"Empirical evidence" @ :25-57, §"How Hailo's design compares" @ :59-81) are kept with strike-throughs. They are correctly marked, but they make up about a third of the doc and repeat what the wedge doc says better. Severity L.
- Missing topics: none for a frozen subsystem.
- Overlap with: hailo-inference-wedge.md §2-§6 (ruled-out list, update 2026-05-28, reopen criteria: the reopen criteria already defer to the wedge doc @ :154).
- Numbers stated: 84,003 inferences over 2 s @ :31 (partial: date and board, no flags; conflicts with the FPS figures elsewhere, see wedge doc); `hailo_pcie_read_interrupt` 51,910 calls @ :38 (partial); pre-submit CORE_IDENTIFY latency 10,022 µs @ :141 vs 107 µs in `hailo-inference-wedge.md:90` (both partial; different builds, before and after #1018).
- Contradictions where the code may be wrong: none.
- Verdict: **merge into hailo-inference-wedge.md**. The ruled-out table and capture procedure are already covered by wedge §3-§4 and the Artifacts list. The superseded BAR4 sections can go to archive with the merge. If kept separate, it needs the 5 fixes above (S). Merge: M.

##### docs/hailo-lifecycle.md (957 lines, last touched 2026-11-14, dc51107c ...)
- Purpose / audience: end-to-end reference for what SLM-OS does to the Hailo-8L, from PCIe reset to inference, with file:line citations. It calls itself "descriptive, not aspirational — it documents the code as it currently stands" (:11-12) and gives "Last updated: 2026-05-28" (:955). Developer.
- Stale or wrong claims:
  1. Phase 4 table: "`CONFIG_STREAM` opcode `0x03` ... `WRITE_MEMORY` opcode `0x01` (1 KB chunks) — upload CCW microcode" @ :160-161 → that flow was replaced: `kernel/inference/inference_device_hailo.c:812` "Replaces the prior "best-effort" WRITE_MEMORY + CONFIG_STREAM flow", and :2261 says the same. CCW now goes over VDMA config channels (wedge doc §1 row "CCW config upload"). Severity H for a doc that claims to describe current code.
  2. "(50 ms gap†) ... (hyp-Q† inter-RPC floor)" @ :164-166 and the hypothesis table "hyp-Q | 50 ms inter-RPC floor ... **Confirmed** — implemented" @ :929 → `kernel/inference/inference_device_hailo.c:446-456` `#define HAILO_CORE_CPU_SETTLE_FLOOR_US 250u /* 250 us — matches HailoRT */`. PR #1004 cut it (`hailo-inference-wedge.md:302-303`). Severity M.
  3. SET_CONTEXT_INFO body sizes "BATCH_SWITCHING ... 16 B", "PRELIMINARY ... 37 B", "DYNAMIC ... 103 B" @ :164-166 → the canonical record gives ACTIVATION 63 B, BATCH_SWITCHING 114 B, PRELIMINARY 489 B, DYNAMIC 122 B, byte-identical to HailoRT (`docs/hailo-inference-wedge.md:66`). Code evidence not checked byte for byte (unverified which is current); the two docs disagree. Severity M.
  4. `wait_for_response()` "(`hailo_control.c:241-280`) — it watches either the `control_msi_pending` flag or polls ISTATUS directly, with ~100 µs intervals" @ about :717-720 → since #1018 it blocks on an MSI-driven wait with a polled fallback, defined at `kernel/ai_accel/hailo/hailo_control.c:404` (`wait_for_response_polling` at :318). Severity L.
  5. Line-number drift throughout: `control_msi_handler` "(`hailo_control.c:158-230`)" @ about :704 → `hailo_control.c:191`; "hailo_core.c:910" @ about :472 → `udelay(500000u)` at `hailo_core.c:914`; "`inference_device_hailo.c:2218`" @ :184 → the no-`channel_start` comment is at `inference_device_hailo.c:2417`. File-size table @ :834-847: `hailo_control.c | 2272` → 2511 lines; `hailo_vdma.c | 892` → 978; `inference_device_hailo.c | 2692` → 3087; `test_hailo.c | 8199` / "~8200 lines" @ :806 → 8725; `hailo_core.c | 1059` → 1063; `pcie_core.c | ~700` → 757 (wc -l). The doc itself warns about drift (:14-17). Severity L.
  6. Phase 5 "Bump num_avail=1 on ch=1 (CCW upload, H2D)" @ :195. The CCW path now goes through config channels armed by firmware (see 1); not re-verified further. Severity L (unverified detail).
- Missing topics: the #999 channel-index rule (indices derived from `HAILO_CS_DEFAULT_CONFIG_VDMA_CHANNEL + HAILO_CS_BOUNDARY_*_OFFSET`, `kernel/ai_accel/hailo/hailo_cs_translator.h:102-132`); the #1018 MSI wait-queue control path.
- Overlap with: pi5-pcie1-registers.md (Phase 1 / PCIe1 bring-up, MIP1); hailo-inference-wedge.md (hypothesis table @ about :920-940).
- Numbers stated: phase totals "~50-150 ms", "~150-1000 ms", "~510-550 ms", "~250-500 ms" @ :96, :113, :136, :156: none (★/‡ estimates by the doc's own legend); 500 ms settle bisect "375 ms still fails 1/10, 450 ms passes" @ about :469: partial (matches `hailo_core.c:901-909`).
- Contradictions where the code may be wrong: none; the doc is the stale side.
- Verdict: **keep, with a short refresh** (it is the only code-level map of a subsystem that still builds by default). Fix Phase 4 (CONFIG_STREAM/WRITE_MEMORY, 250 µs floor, body sizes), the wait path and the line drift, or drop the line numbers and keep symbol names. M.

##### docs/hailo-re-corpus-format.md (271 lines, last touched 2026-11-14, dc51107c ...)
- Purpose / audience: JSONL corpus schema for the #795 QEMU-stub record/replay pipeline (stub, HailoRT VM, `hailo replay-step`, diff driver). Developer (for the host tools still in the tree).
- Stale or wrong claims:
  1. References: "`docs/hailo-protocol-architecture.md` — ... empirical baseline for the Linux MNIST run (84,003 inferences, all configuration via mmap'd BAR4 writes)" @ :270 → this is the superseded BAR4-primary theory; `docs/hailo-protocol-architecture.md:15-23` ("Correction") and `docs/hailo-inference-wedge.md:376-390` say HailoRT configures through the documented fw_control RPCs. Severity M.
  2. "`hailo replay-step` will hook into the same plumbing" @ :271 (future tense) → shipped 2026-05-12 (`docs/hailo-re-replay-step.md:5`; `kernel/ai_accel/hailo/hailo_re_corpus.c`, `kernel/tests/test_hailo_replay.c`). Severity L.
  3. "Out of scope for Phase 0; revisit in Phase 4" @ :265 etc.: phases of a plan (#795) that is closed. Severity L.
  4. Blind spot not stated: the corpus never covered BAR2 (VDMA), which is where the wedge happens (`docs/hailo-inference-wedge.md:195-198`). The format doc should say so. Severity L.
- Missing topics: the BAR2 coverage gap (above).
- Overlap with: hailo-re-replay-step.md (lookup rules, output line); `host-tools/hailo-re-driver/README.md`, `host-tools/qemu-hailo8-stub/README.md` (not audited).
- Numbers stated: none of note.
- Contradictions where the code may be wrong: none.
- Verdict: **merge into host-tools/hailo-re-driver/README.md** (the spec belongs beside its only consumers), or archive with a pointer from the wedge doc's Artifacts list. It is reference for frozen host tools, not an end-user doc. S.

##### docs/hailo-re-replay-step.md (83 lines, last touched 2026-11-14, dc51107c ...)
- Purpose / audience: reference for the `hailo replay-step <corpus> <seq>` shell command. Developer.
- Stale or wrong claims:
  1. "That is the Phase 3 re-validation pass (`hailo replay-validate <corpus>`, separate command, separate work)" @ :74 → no `replay-validate` subcommand exists in `kernel/ai_accel/hailo/hailo_shell.c` (string table has `replay-step` only); the re-validation runs on the host as `host-tools/hailo-re-driver/bin/hailo-re-validate`. Severity L.
  - Checked and correct: command and `cmd_hailo_replay_step` dispatch exist (`hailo_shell.c`), `kernel/ai_accel/hailo/hailo_re_corpus.{h,c}` and `kernel/tests/test_hailo_replay.c` exist, the `HAILO_RE_CORPUS_RESPONSE` line is wired through `CMakeLists.txt:59-61`.
- Missing topics: none.
- Overlap with: hailo-re-corpus-format.md §"Lookup rules".
- Numbers stated: none.
- Contradictions where the code may be wrong: none.
- Verdict: **merge into host-tools/hailo-re-driver/README.md** together with the corpus format (both describe one frozen RE pipeline). S.

##### docs/hailo-dma-content-diff-plan.md (207 lines, last touched 2026-11-14, dc51107c ...)
- Purpose / audience: the plan for the last host-observable test (DMA content byte-diff), marked EXECUTED. Historical.
- Stale or wrong claims:
  1. "A `hailo dma-snap-iova <iova> <len>` variant for ad-hoc dumps is also" (proposed) @ :91 → not implemented: the `hailo` subcommand table has `dma-dump` only (`kernel/ai_accel/hailo/hailo_shell.c`; `grep dma_snap` finds only `hailo_vdma_snap_channels` at `hailo_vdma.c:843`). Severity L (it is a plan).
  2. "#1001 was closed 2026-05-28 on that basis" @ :13-14 → final close is 2026-10-22, NOT_PLANNED. Severity L.
  3. Capture procedure "Swap to Pi OS card" @ :151-152: no working Pi OS install currently (`docs/evidence/nic-25/PROGRESS.md:98`). Severity L.
  4. Uses first person plural ("We need full content dumps") @ :40; fine for a historical plan.
- Missing topics: none.
- Overlap with: hailo-inference-wedge.md §3.4 and B8 (the result); hailo-protocol-architecture.md §"Update 2026-05-28".
- Numbers stated: "~11k FPS" @ :24 (none; see wedge doc); effort "~2 hours" @ :172 (estimate).
- Contradictions where the code may be wrong: none.
- Verdict: **archive** (executed plan for an abandoned investigation; the result lives in the wedge doc §3.4, which links here at :225 and :531: repoint to the archive path). S.

##### docs/hailo-toolchain.md (234 lines, last touched 2026-11-14, dc51107c ...)
- Purpose / audience: how to compile an ONNX model into a HEF with Hailo DFC 3.33.1 and embed it into an SLM-OS build. Developer.
- Stale or wrong claims:
  1. "The AI scheduler policy `ai_hailo` loads this automatically on policy activation so scheduling decisions route through the NPU." @ :153-155 → nothing loads `scheduler_mlp.hef` automatically: `kernel/src/sched_hef_init.c:5-8` only writes the blob to `/mnt/files/scheduler_mlp.hef` "so the shell's `hailo load /mnt/files/scheduler_mlp.hef sched` path can reach them", and the model is installed only by `ai_policy_hailo_set_model()` called from the shell `hailo load` path (`kernel/sched/ai/sched_ai.c:425-430`: "Public setter called from the shell's `hailo load` path"). Without a model "the policy then falls back to heuristic". Also, inference never completes on the device (`docs/hailo-inference-wedge.md:27-34`), so decisions never "route through the NPU". Severity H (claims a working feature that does not work).
  2. "This is the right slot for experimentation and the Phase 8 demo." @ :142 and the end-to-end example ending in `lua /mnt/files/demo_hailo.lua /mnt/files/user.hef 100` @ :178-182 present a working demo; inference wedges at the first submit (`docs/hailo-inference-wedge.md:71-78`). The doc never mentions the wedge apart from the frozen banner. Severity H.
  3. "### HEF loads on pi-5-1 but inference returns garbage ... Quantization error." @ :214-218 → on SLM-OS inference does not return at all (wedge). Severity M.
  4. Second person: "if you want to use Hailo Model Zoo recipes" @ :43. Severity L (style rule).
  - Checked and correct: `USER_HEF_BLOB` / `SCHEDULER_HEF_BLOB` / `HAILO_FW_BLOB` exist (`Makefile:318-320`, `CMakeLists.txt:941-950,1613-1619`); `scripts/hailo/compile_hef.sh`, `generate_calibration_data.py`, `generate_mnist_calibration.py` exist; `models/test/mnist.onnx` exists; Lua `slm.hailo.load` exists (`kernel/src/lua_slm.c:4125,4966`); `scripts/demo_hailo.lua` exists; `--arch` default `hailo8l` matches ADR 0017:26-29.
- Missing topics: a one-paragraph "status" saying HEF parse and load work, inference does not (link to the wedge doc).
- Overlap with: pi5-ai-hat-plan.md Phase 6.1 / Phase 7.
- Numbers stated: "~5 GB disk", "8+ GB RAM" @ :34-35 (requirements, no provenance; fine).
- Contradictions where the code may be wrong: :153-155 reads like a spec ("loads this automatically on policy activation"). The code does not do this. Given the freeze (ADR 0017: "No new Hailo work is done and no new Hailo issues are opened") it should be fixed in the doc, not filed as an issue.
- Verdict: **keep, with edits** (reference for build flags and scripts that still exist and still build). Fix the false auto-load claim, add the inference status, drop the "Phase 8 demo" framing, fix second person. S.

##### docs/pi5-ai-hat-plan.md (1656 lines, last touched 2026-11-14, dc51107c ...)
- Purpose / audience: phase-by-phase AI HAT+ bring-up plan and running log (Phases 0–8, April–May 2026) with closeout sections §8–§10. Historical.
- Stale or wrong claims:
  1. Section headings still say work is in progress: "### Phase 6.4: HEF → action-list translator (in progress, 2026-04-19)" @ :489; "### Phase 8: First Real Inference on pi-5-1 (in progress, 2026-04-21)" @ :911 → Phase 8 was closed as a limitation and the path is frozen (`docs/adr/0017-hailo-path.md:3-6`; Status line @ :7-8 of this doc). Severity M.
  2. "Phase 5 ... `hailo infer` ✅ software-complete" @ :331 with "runs the pipeline with channels 0/1" @ :337 → #999 changed the channels to 2/16 (`docs/hailo-inference-wedge.md:266-267`; `kernel/ai_accel/hailo/hailo_cs_translator.h:102-132`). Severity L (historical log).
  3. "**Target:** GeeekPi AI HAT+ (Hailo-8L, 13 TOPS) and AI HAT+ 26 TOPS (Hailo-8) ... end-to-end to running AI inference workloads" @ :5 → only the Hailo-8L is fitted (ADR 0017:10-11) and inference does not run. Severity L (the Status line corrects it).
  4. References `hailo-driver-notes.md` (e.g. @ :291) and `pi5_eeprom_findings.md` (@ :106, an auto-memory file): neither exists in `docs/` (find docs -iname '*driver-notes*' finds only Jetson camera notes). Severity L.
  5. "#1001 closed exhausted 2026-05-28" @ :21-22 → final close 2026-10-22 NOT_PLANNED. Severity L.
- Missing topics: none (historical).
- Overlap with: hailo-inference-wedge.md (§8–§10 here duplicate wedge §2–§6), hailo-protocol-architecture.md, hailo-lifecycle.md, pi5-pcie1-registers.md.
- Numbers stated: HailoRT 5,541 FPS @ :1044, 21,610 FPS @ :1205 (partial: board pi-5-1, dates in section headings, no flags); `cpu-mlp` 39,469 ns/decision, 25,336 decisions/s and "40 µs per decision" @ :375,:412 (partial: Cortex-A76, April 2026, pre-EL2 and pre-#1193; on a stale config, re-measure if quoted anywhere); "195 Hailo+HEF tests pass" @ :445 (stale count, April 2026); fw upload 120 ms vs Linux 282 ms @ :1475-1476 (partial); ECC 5 vs 10 boots table @ :1448-1449 (partial).
- Contradictions where the code may be wrong: none.
- Verdict: **archive** (abandoned plan with a running log; the result is in the wedge doc, the decision in ADR 0017). Repoint the inbound links: `hailo-inference-wedge.md:60,62,529`, `hailo-protocol-architecture.md:192`, `hailo-toolchain.md:234`, `pi5-pcie1-registers.md:4`, `docs/adr/0017-hailo-path.md:51,62` (ADR body: link only), `docs/architecture.md` (check). S (move plus link fixes).

##### docs/pi5-pcie1-registers.md (482 lines, last touched 2026-05-08, ca65de6c hailo: #682 IRQ-cycle experiment + IN ch=2 base-register traces (#688))
- Purpose / audience: Phase 0 research notes: BCM2712 `pcie1` and MIP1 register reference derived from Linux `pcie-brcmstb.c` / `irq-bcm2712-mip.c`. Developer (for `kernel/drivers/pcie/pcie_bcm2712.c`, which still builds).
- Stale or wrong claims:
  1. §5 "do not touch" table: "`0x9210` `PCIE_RGR1_SW_INIT_1` ... VideoCore firmware asserts/deasserts this during link training. Rewriting it will drop the link", "`0x4064` `PCIE_MISC_PCIE_CTRL` `[2] PERSTB` ... firmware owns PERST sequencing", "`0x4008` `PCIE_MISC_MISC_CTRL` ... set by firmware", rescal "Leave it to firmware." @ about :384-393 → the opposite is true and implemented: Pi 5 firmware leaves pcie1 in reset (`docs/pi5-ai-hat-plan.md:99-106` "Earlier (wrong) version of this section said ... firmware brings up pcie1"), and SLM-OS does the reset, rescal, MISC_CTRL and PERST# itself: `kernel/drivers/pcie/pcie_bcm2712.c:22` ("Root-complex reset, PERST# sequencing, link training, outbound ..."), :96 `PCIE1_MISC_CTRL`, :117-118 `PERSTB`, :212-219 rescal, :350 "Link training — port of brcm_pcie_setup() for the 2712 variant", :411 `rescal_bring_up()`. Severity H (a developer following §5 would conclude the driver is doing forbidden things).
  2. "The **programmable windows** ... SLM-OS does **not** need to program these — VideoCore firmware leaves them programmed" @ :164-167 → same correction: firmware does not bring up pcie1, and `pcie_bcm2712.c:22` programs the outbound windows ("outbound ..."; `hailo-lifecycle.md:110` "Map outbound translations"). Severity H.
  3. §6 "Setting `status = "okay"` happens via the `dtparam=pciex1` parameter in `config.txt`" and "The Pi 5 AI HAT+ plan's Phase 0 smoke-test must confirm `dtparam=pciex1` is present" @ :411-437 → "`dtparam=pciex1` is not a valid firmware option on this EEPROM. Setting it in `config.txt` has no effect." (`docs/pi5-ai-hat-plan.md:107`). Under Linux it is a DT parameter, which is how `pi5-dual-boot-setup.md:249` uses it; for SLM-OS it is irrelevant. Severity M.
  4. "Register an ISR on GIC SPI `247 + 8 + 0 = 255`" @ :460 vs "Translates 8 MSI vectors to GIC SPIs `247..254`" (`docs/hailo-lifecycle.md:64`). 255 is outside the stated range; one of the two is wrong. Code not checked for the exact SPI (unverified which). Severity L.
  5. Cites "`hailo-driver-notes.md` §2" @ :170, "§9.6" @ :457: no such file in `docs/` (or in `docs/archive/` per `find docs -iname '*driver-notes*'`). Severity L.
- Missing topics: the link-training sequence the driver actually runs (`pcie_bcm2712.c:350+`), the inbound window (RC_BAR2 64 GB, `hailo-lifecycle.md:103`).
- Overlap with: hailo-lifecycle.md Phase 1 and §2; pi5-ai-hat-plan.md §2.3–§2.4 and Phase 1.5.
- Numbers stated: register offsets only (from upstream source, with line refs). No performance numbers.
- Contradictions where the code may be wrong: none; the doc predates the "firmware does not train pcie1" finding and was never updated.
- Verdict: **rewrite** (or fold the still-correct register tables, §1–§4, into hailo-lifecycle.md Phase 1 and drop §5–§7). The PCIe driver is shared code, built for RASPI5, so a correct register reference has value; the current §5 is backwards. M.

##### docs/pi5-baremetal-status.md (435 lines, last touched 2026-11-16, e1441e8d One cache line per per-CPU lock and scheduler word; padded SPINLOCK_ARRAY elements; layout tests (#1263) (#1285))
- Purpose / audience: Pi 5 bring-up status: what works, tests, boot reliability, benchmarks, UART RX, config.txt, VMM map, deploy, EL handling. Mixed: new-reader, developer, lab-operator; mostly historical (dated 2026-04-13).
- Stale or wrong claims:
  1. "**Status:** ... **Cooperative preemption** active via `PI5_COOP_PREEMPT` ...; hardware timer IRQ delivery remains blocked by TF-A/GIC configuration" @ :4 and "**Preemption model:** cooperative preemption ... Hardware timer IRQs to EL1 remain undeliverable on this firmware/TF-A configuration" @ :10 → Pi 5 now has hardware quantum preemption by default: `Makefile:88-99` ("Default ON for Pi 5 (#742/#777)") sets `SECONDARY_PREEMPT ?= ON`; `CMakeLists.txt:370-377` "Pi 5 ships SECONDARY_PREEMPT=ON by default (timer IRQs deliver at EL2/VHE on PPI 26), so the cooperative path is OFF there" (`_default_coop OFF`); `kernel/include/platform.h:840` `TIMER_IRQ 26 /* PPI 10 — Hyp Physical Timer */`; `docs/adr/0009-el2-vhe.md:33` "Hardware quantum preemption on Pi 5 depends on this mode (PR #693 timer on PPI 26; PR #742)". Severity H (headline status says the opposite of the default build).
  2. "EL2→EL1 transition for peripheral access" @ :13, :34; whole section "## EL2→EL1 Transition ... Peripheral access requires EL1" with asm @ :358-387; "Key Files ... `kernel/arch/aarch64/boot.S` | EL2→EL1 transition" @ :352 → Pi 5 stays at EL2 with VHE: `docs/adr/0009-el2-vhe.md:9,13` ("Until May 2026 SLM-OS dropped to EL1 there ... On Jetson and Pi 5, the primary CPU ... and every secondary ... stay at EL2 with `HCR_EL2.E2H=1, TGE=1`"); `kernel/arch/arm64/boot.S:673` (E2H set); the path `kernel/arch/aarch64/` does not exist (`ls kernel/arch` → `arm64 x86_64`). Severity H.
  3. "Timer interrupts now work using the virtual timer (CNTV, IRQ 27) with armstub8-2712.bin configuring GIC groups from EL3." @ :230 → `TIMER_IRQ 26` (CNTHP) on Pi 5 (`kernel/include/platform.h:819,840`); the same doc says at :234 the armstub is disabled. Severity M.
  4. "**Remaining:** Timer-based preemption on secondary CPUs blocked — daifclr triggers exception handler hang." @ :228 → `SECONDARY_PREEMPT` default ON for Pi 5 (`Makefile:97`, `CMakeLists.txt:148-160`). Severity M.
  5. "NC shared memory | ✅ Working | 2MB NC region at 0xFFE00000, scheduler run queues in NC" @ :49 and VMM map "1 NC block at 0xFFE00000 (cross-CPU shared memory)" @ :316 → ADR 0007 / #1193: CPU-shared state is cacheable, "the NC block for DMA only" (`docs/adr/0007-cross-cpu-coherency.md:12-20`). :224 and :86 carry "superseded by #1193" notes, but :49 and :316 do not. Severity M.
  6. "UART RX IRQ | 🔧 In progress | BAR3→MIP0 routing working ..., handler debugging" @ :50 and the section "Interrupt-Driven UART (BAR3 Configured, Handler Testing)" @ :132-168 → parked: issue #247 (OPEN, Icebox) "Pi 5 RP1 MSIX_CFG engine doesn't fire TLPs on peripheral IRQ assertion (UART + MACB confirmed)"; `kernel/drivers/uart_rp1.c:99-100` keeps the IRQ path with polling fallback. Severity M.
  7. "Cross-CPU dispatch (`bench smp`): 3/3 target CPUs complete" @ :18 and "`bench smp` validates all 4 CPUs" @ :222 → #1200 (OPEN): "On pi-5-1, `bench smp` completes on all CPUs, but the tasks it dispatches to CPUs 2 and 3 report that they ran on CPU 1 (sometimes CPU 0). Seen in every run". Severity M.
  8. "Tracked in issue #216" (dormant secondaries, ~20 % of boots) @ :80 → #216 CLOSED COMPLETED 2026-05-06. Severity L.
  9. "**File:** `kernel/drivers/uart_rp1_bitbang.c`" @ :300, :353 → file does not exist; the driver is `kernel/drivers/uart_rp1.c`. Severity M (dead path).
  10. "`kernel/include/spinlock.h` | Spinlock bypass for Pi 5" @ :355 → no Pi 5 bypass; `spinlock_hw_enabled` runtime flag (CLAUDE.md Jetson notes; doc's own :220). Severity L.
  11. "See `docs/pi5-cross-cpu-dispatch-investigation.md`" @ :228 and "`docs/pi5-uart-irq-investigation.md`" @ :435 → both moved to `docs/archive/investigations/` (ls). Severity L.
  12. "DTB not preserved ... A scan for FDT magic in upper RAM was added but the garbled early output prevents confirmation. Kernel falls back to platform defaults." @ :236 → #1277 (OPEN): "Pi 5: a DTB found by the boot-time scan is never parsed (platform defaults, blob not reserved)". The doc's reason is stale; the real gap is tracked. Severity L.
  13. Recovery procedure "Remove SD card, mount on another machine ... `sudo mount /dev/sdX1` ... `kernel_2712.img.linux` / `config.txt.linux`" @ :398-410 → CLAUDE.md "labctl Is the Only Hardware Interface ... NEVER manually mounting SD cards"; backup names in the provisioning script are `*.pios-bak` (`docs/deploy/pi5-sdcard.md:77-79,249-251`). Severity M (lab-operator would follow it).
  14. "The `pciex4_reset=0` and `uart_2ndstage=1` settings tell the firmware to leave PCIe/RP1 initialized" @ :191 is true for pcie2/RP1 only; pcie1 is left in reset (`docs/pi5-ai-hat-plan.md:104-106`). Severity L.
  15. "GIC init | GICv2 at 0x107FFF9000" @ :40 → `kernel/include/platform.h:801-802` "Device tree shows 0x107FFF9000 but that's GICD offset. The actual GIC base is 0x107FFF8000." Severity L.
- Missing topics: EL2 + VHE on Pi 5 (ADR 0009); hardware-timer preemption default and the `SECONDARY_PREEMPT` / `COOP_PREEMPT` flags (and the open #1256 alias bug); #1193 coherency (ADR 0007); Ethernet (MACB via RP1, `CMakeLists.txt:433-442`) and #1393 pi-5-1 no carrier; known Pi 5 test flakes (#1220, #1221, #1275, #1267) and SD/mailbox issues (#1280, #1195, #305).
- Overlap with: `docs/fact-sheets/preemption.md`, `docs/fact-sheets/smp.md` (preemption, SMP); `docs/deploy/pi5-sdcard.md`, `docs/deploy/pi5-sdwire.md`, `deploy/pi5/README.md` (config.txt, deploy, recovery); `docs/uart-hardware.md` (UART). Scheduler/SMP/lock parts fall under #1365 (smp.md owner).
- Numbers stated (all April 2026: before EL2/VHE (May 2026), before hardware preemption default (#777), before #1193; all invalidated by those changes):
  - Test results table, 415 pass / 0 fail / 16 ignore / 431 total (April 5, 2026) @ :52-72: partial (date, board implied; no sha, no build flags). Stale.
  - Boot reliability 92/92, average boot 10.1 s, range 9.6–10.2 s (April 5, 2026) @ :92-100: partial (no sha, no board name, method "labctl boot_test", power-on to prompt). Stale.
  - "10/10 on latest `boot_test`" @ :4: none (no date, sha).
  - Context switch 1,737 ns; timer jitter 1,685 / 1,776 / 2,370 ns, range 685 ns; IPC 322 ns (April 5, 2026) @ :110-115; QEMU comparison 2,513 / 11,616 / 1,773 ns @ :121-123: partial (method described at :126-130, clock "default", no sha, no board name). Stale (cooperative-preemption, NC-memory, EL1 build).
- Contradictions where the code may be wrong: none; the doc is the stale side throughout.
- Verdict: **rewrite** (current Pi 5 status page: EL2/VHE, hardware preemption, coherency, networking, open issues; move the April history, UART RX fix narrative and EEPROM investigation into an archived history file). Scheduler/SMP/preemption sections: deferred (#1365 lock gauntlet / smp.md owner) for the lock-related details. L.

##### docs/pi5-dual-boot-setup.md (386 lines, last touched 2026-11-02, ef27c946 docs: defer lab configuration to labctl; x86 deploy guide for the SD-card test-pc setup (#1083))
- Purpose / audience: build and use a single SD card with SLM-OS (p1) plus Raspberry Pi OS Lite (p2/p3), selected by `autoboot.txt` + `tryboot`. Lab-operator.
- Stale or wrong claims:
  1. "Default today is Pi OS" @ :26-28 and `autoboot.txt` with `[all] boot_partition=2` @ :55-61 → the only recorded dual-boot card (pi-5-2) has `autoboot.txt` renamed to `autoboot.txt.disabled`, so SLM-OS boots by default (`docs/evidence/nic-25/PROGRESS.md:98`: "Restored (`autoboot.txt.disabled`)"). Severity M.
  2. The doc implies the card is on pi-5-1 ("wired to CP2102 on pi-5-1" @ :247; "The lockdown is already applied on `pi-5-1`'s current Pi OS install" @ :370-371). Repo evidence for a Pi OS install points at pi-5-2 (`docs/evidence/nic-25/PROGRESS.md:98`); for pi-5-1 the skill says only "pi-5-1 has carried both" (`.claude/skills/deploy-and-test/SKILL.md:86`). Unverified without labctl `sdwire_info`; listed because the doc should not name boards whose card layout is labctl state (CLAUDE.md "Canonical lab config lives in labctl"). Severity M.
  3. The Pi OS install on pi-5-2 booted without network on 2026-11-30 (`docs/evidence/nic-25/PROGRESS.md:98`). The doc presents `ssh pi@<PI_IP>` (@ :18) as a working path. Severity M (affects any planned Pi 5 Linux comparison).
  4. labctl CLI commands: "`labctl power off <sbc>`" @ :141, "`labctl sdwire dut <sbc>`", "`labctl power on <sbc>`", "`labctl serial capture <sbc> --timeout 60 --until ...`" @ :304-306 → CLAUDE.md "All of it goes through the labctl MCP server; never the labctl CLI." (Build-Deploy-Test Workflow section). The MCP equivalents are `power_off`, `sdwire_to_dut`, `power_on`, `serial_capture`. Severity M.
  5. "See `docs/pi5-baremetal-status.md:402-408` for the EEPROM-firmware investigation" @ :351 → that range is the Recovery Procedure; the EEPROM section is at `docs/pi5-baremetal-status.md:420-426`. Severity L.
  6. "Related files: `.claude/worktrees/pi-5-ai-hat/` — where the SLM-OS build typically happens" @ :379-380 → a long-gone session worktree; not a repo path. "`~/raspios-lite.img`" @ :385 is a developer-local file. Severity L.
  7. Pi OS debugging motivations are all Hailo (@ :100-108: "Running HailoRT ... Instrumenting the `hailo_pci` DKMS driver"), a frozen path (ADR 0017). The current reason for Pi OS on a Pi is a Linux comparison baseline (networking/benchmarks; see `docs/evidence/nic-25/PROGRESS.md:90-92` for the Linux-vs-SLM-OS bench plan). Severity L.
  8. Second person throughout: "when you want" @ :7, "If you want SLM-OS as the default ... gets you back" @ :86-90, "These steps assume you have" @ :126, "you're stuck" @ :236, "If you want a different password" @ :270-277, "your password" @ :311, "You should see" @ :315, "If you re-build" @ :371. Severity L (style rule).
  9. Publishes the Pi OS `pi` user password ([redacted]) @ :18 and :266 in a public repo. Severity L (lab-only, but worth flagging).
  - Checked and correct: "Repartitioning needs raw block-device access ... (sneakernet, the one exception to labctl-only card access in `docs/deploy/README.md`)" @ :127-133 is consistent with the deploy README exception (not re-verified line by line).
- Missing topics: per-board state (which board has a dual-boot card, current default, whether Pi OS boots with network) should be "ask labctl / see lab-operations"; a recovery note for the 2026-11-30 Pi OS no-network state.
- Overlap with: `docs/deploy/pi5-sdcard.md` (Pi OS maintenance install, local updates, revert), `docs/deploy/pi5-sdwire.md` (dual-boot with SDWire).
- Numbers stated: partition sizes 7.5 / 7.4 / 14.2 GB on a 29 GB card @ :34-40 (state description, no date); "~16" setuid files @ :206 (fine); "within ~30 s" @ :315.
- Contradictions where the code may be wrong: none.
- Verdict: **rewrite** (keep the procedure, which is the only record of how to build the card; fix MCP tool names, second person, board-specific state, autoboot default; refocus the "why" on Linux baselines). Could merge into `docs/deploy/pi5-sdcard.md` as a section. M.

---

#### Area summary

**Counts by verdict (11 docs):**
- keep: 1 (hailo-inference-wedge.md, small edits)
- keep with edits / refresh: 2 (hailo-lifecycle.md M, hailo-toolchain.md S)
- rewrite: 3 (pi5-baremetal-status.md L, pi5-pcie1-registers.md M, pi5-dual-boot-setup.md M)
- merge: 3 (hailo-protocol-architecture.md → hailo-inference-wedge.md; hailo-re-corpus-format.md and hailo-re-replay-step.md → host-tools/hailo-re-driver/README.md)
- archive: 2 (pi5-ai-hat-plan.md, hailo-dma-content-diff-plan.md: abandoned plan / executed test plan for the closed, frozen Hailo path)
- deferred: scheduler/SMP/preemption/lock details inside pi5-baremetal-status.md go to the #1365 / smp.md owner; the doc as a whole still needs the rewrite.

**Hailo archive-vs-reference decision.** Hailo code is frozen but built by default on every ARM64 platform (`CMakeLists.txt:880-898`), with live shell commands and host tools. So the code-describing docs stay as reference (lifecycle, toolchain; the RE corpus/replay specs move next to their host tools). The plan docs (ai-hat-plan, dma-content-diff-plan) describe an abandoned plan and should be archived. The wedge doc is the single canonical result. Hailo docs need only correctness fixes, no new content (ADR 0017: no new Hailo work).

**5 most harmful stale claims:**
1. `docs/pi5-baremetal-status.md:4,10`: Pi 5 runs cooperative preemption and "hardware timer IRQ delivery remains blocked" → hardware-timer preemption is the default (`CMakeLists.txt:370-377`, `Makefile:88-99`, `platform.h:840`, ADR 0009:33). H.
2. `docs/pi5-baremetal-status.md:13,352,358-387`: Pi 5 drops EL2→EL1 ("Peripheral access requires EL1"), with path `kernel/arch/aarch64/boot.S` → stays at EL2 + VHE (ADR 0009:9,13; `boot.S:673`); path does not exist. H.
3. `docs/pi5-pcie1-registers.md` §5 (about :384-393) and :164-167: firmware owns pcie1 reset/PERST#/MISC_CTRL/outbound windows, "SLM-OS must leave them alone" → SLM-OS ports `brcm_pcie_setup()` and does all of it (`pcie_bcm2712.c:22,96,117,212-219,350,411`); firmware leaves pcie1 in reset. H.
4. `docs/hailo-toolchain.md:153-155`: "`ai_hailo` loads this automatically on policy activation so scheduling decisions route through the NPU" → no auto-load (`sched_hef_init.c:5-8`, `sched_ai.c:425-430`), and Hailo inference never completes (wedge doc). Also the "Phase 8 demo" framing @ :142,:178-182. H.
5. `docs/hailo-lifecycle.md:160-166,929`: "descriptive ... code as it currently stands" but documents CONFIG_STREAM + WRITE_MEMORY CCW upload and a 50 ms inter-RPC floor → replaced (`inference_device_hailo.c:812,2261`) and 250 µs (`inference_device_hailo.c:446-456`). H/M.
(Runners-up: `pi5-dual-boot-setup.md` labctl CLI commands and "Default today is Pi OS"; `pi5-baremetal-status.md:300` dead driver path `uart_rp1_bitbang.c`; `:18,:222` `bench smp` "3/3" vs open #1200.)

**Numbers the target docs should state that no doc currently provides with complete provenance (benchmark-campaign gaps):**
- Pi 5 boot time (power-on to `slmos>`) and `boot_test` reliability on the current default build (EL2/VHE, hardware preemption, coherent caches): the only figures (10.1 s, 92/92) are from 2026-04-05 with no sha.
- Pi 5 context switch, timer-tick jitter, IPC round trip (`bench all`) on the current build: the only figures (1,737 / 2,370 / 322 ns) are from the April cooperative/NC/EL1 build, no sha or clock.
- Pi 5 preemption figures (tick rate actually delivered, per-CPU quantum) under `SECONDARY_PREEMPT=ON`: none in D2's docs (check fact-sheets/preemption.md).
- Pi 5 QEMU-suite / hardware test-suite pass counts on the current build: the only table (415/0/16) is April 2026.
- Pi 5 `bench smp` correct per-CPU placement (#1200) and CPU clock actually running (`arm_boost=1`, no measured MHz anywhere).
- Pi 5 vs Linux baseline on the same board (network, CPU benches): blocked until a lab Pi has a working Pi OS (pi-5-2's Pi OS had no network on 2026-11-30, `docs/evidence/nic-25/PROGRESS.md:98`; pi-5-1 has no Ethernet carrier under SLM-OS, #1393).
- Hailo: none needed (frozen). If the wedge doc keeps HailoRT FPS, it should reconcile the 4,332 / 5,541 / 11,481 / 21,610 FPS and 84,003-in-2 s figures (flags, batch, power mode), or quote one with its command line.

**Unverified suspicions (no evidence either way from repo alone):**
- Whether pi-5-1's card currently carries Pi OS partitions (needs labctl `sdwire_info`).
- `pi5-pcie1-registers.md:460` SPI 255 vs `hailo-lifecycle.md:64` SPIs 247..254: which matches `pcie_bcm2712.c` / `hailo_pi5.c` was not checked.
- `hailo-lifecycle.md` SET_CONTEXT_INFO body sizes (16/37/103 B) vs wedge doc (114/489/122 B): not checked against `hailo_cs_translator.c`.

### Area E: eviction and scheduler research

Auditor E. Repo HEAD a0f8ef54 (2026-12-06). Read-only audit. Code references are to this tree.
Issue states checked with `gh issue view` on 2026-12-06.

Key code facts used throughout (cited once here, referenced below):

- Eviction policy names: `make_policy_by_name` accepts `lru`, `lfu`, `arc`, `slm`, `xgboost`, `mlp`, `cacheus`, `cacheus_all5`, `first_candidate` (runtime/src/mm/eviction/registry.rs:118-128). Default policy is `lru` unless `SLM_DEFAULT_EVICTION_POLICY` is set (registry.rs:142-147; Makefile:138 `EVICTION_DEFAULT_POLICY ?= lru`).
- Eviction build flags: framework on by default (`DISABLE_EVICTION ?= OFF`, Makefile:136); trained weights OFF by default (`EVICTION_MODELS ?= OFF`, Makefile:137). With models off, `xgb_predict` / `mlp_predict` are stubs returning 0.5 (runtime/src/mm/eviction/generated/xgb_stub.rs:13-15, generated/mod.rs:27-45). No platform turns `EVICTION_MODELS` on by default (Makefile:129-193 has no per-platform override).
- Baked XGBoost: 16 trees (generated/xgb_policy_generated.rs:3 "Trees: 16"); pruned 200→16 in 77ae4a68 (2026-05-24, #961), retrained in 2b0b5124 (2026-05-26, #989). Pi 5 baked predict ~300 ns (commit message of 77ae4a68) and ~270 ns after retrain (docs/eviction.md:1189-1191).
- Eviction MLP: int8 27→64→32→16→1 (generated/mlp_policy_generated.rs:9,79,117,139) = 4,304 int8 weights (~4.3 KB); the generated source file is 19.9 KB.
- Feature slots 11 (`model_active_inferences`), 12 (`access_pattern`) and 17 (`num_loaded_models`) are wired (runtime/src/mm/eviction/features.rs:286-290, 295; #122 closed 2026-04-16, #979 closed). Slots 19-26 are still 0 (features.rs:297-304).
- Compile-time feature-schema guard exists: `GENERATED_FEATURE_NAMES` vs `FEATURE_NAMES` const-panic block (generated/mod.rs:57-125, landed 5bd2757f #952/#967, 2026-05-17).
- GPU eviction on Jetson is implemented: `MlpPolicy` → `slm_gpu_run_eviction_batch` (kernel/include/slm_ffi.h), pipeline built on the UEFI-direct cold channel by `kernel/gpu/nvidia/ga10b_cold_pipelines.c` (1e2cf433, #1092, 2026-11-03) with a fixed batch `GA10B_CP_EVICT_BATCH 64u` (ga10b_cold_pipelines.h:146). 50 ms rate limit `GPU_EVICTION_DISPATCH_RATE_LIMIT_NS` (kernel/src/slm_ffi.c:470).
- Shell: `eviction [policy [weight|workspace] <name> | stats [gpu-reset] | model <status|load|activate|rollback|clear|autoload> | trajectory [N] | demo|pressure | features]` (kernel/src/shell_sys.c:8932-9300, help.c:1142-1152). There is no `eviction blob ...` and no `eviction trace ...` subcommand. `bench eviction-e2e` (shell_sys.c:3152), `bench xgb-equiv-evict [--baked]` (3177), `bench xgb-equiv` (3166), `bench sched-policy [--workload W] [--policy P] [--all] [--list-workloads]` (3158, 1736-1742), `bench stealing [N] [--sustain [ms]] [--depth D] [--work W] [--assert-shares]` (2836-2890), `bench idle-wakes` (2824). `sched [policy [<name>] | stats [gpu-reset] | ai-prio | model ...]` (shell.c:137, help.c:1472-1493). `gpu use <sched|eviction|inference> on|off` (shell_sys.c:5422, gpu_consumer.c:28-30).
- Scheduler policies registered: `heuristic` (kernel/sched/sched_heuristic.c:172, sched.c:1030), `ai_mlp`, `ai_ppo`, `ai_xgb`, and `ai_hailo` on every non-x86 platform including QEMU (kernel/sched/ai/sched_ai.c:794-799). There is no policy named round-robin.
- Scheduler action space: 24 on `PLATFORM_RASPI5` only, 42 on everything else including QEMU and x86-64 (kernel/sched/ai/ai_types.h:62-66). MLP is 108→256→256→128→N, i.e. three hidden layers (ai_types.h:117-124). PPO in the kernel is the actor only, same shape as the MLP (ai_weights.h:45-59); no value head is stored.
- Scheduler runtime model blobs exist for MLP, PPO, config, thresholds, rebalance, XGBoost (kernel/sched/ai/runtime_model.h:9-18; blob_autoload.c:40-48; `sched model load ...` help.c:1482-1490).
- Preemption defaults: Pi 5 `SECONDARY_PREEMPT ?= ON` (Makefile:106-107, #777); Jetson `JETSON_HW_TICK ?= ON` (Makefile:82-83) which sets `SECONDARY_PREEMPT ?= ON` (Makefile:108-109, #1050).
- Work stealing default: ON for X86_64, RASPI5, JETSON_ORIN_NANO; OFF for QEMU (CMakeLists.txt:2467-2472).

---

##### docs/eviction.md (1208 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))

- Purpose / audience: narrative and reference for the eviction subsystem: build flags, weight import, runtime layout, policies, CACHEUS, allocator integration, latency tables, storage-backed e2e harness, GPU dispatch (Jetson), shell, FFI, tests, open issues. Developer + researcher; GPU and kexec sections are partly historical.
- Stale or wrong claims:
  1. "The **< 1 µs Cortex-A78 target from the Phase AI-Eviction TODO is missed on every hardware config**: xgboost lands at 4–22 µs ... Tree-pruning the XGBoost ensemble and batching the MLP forward pass are the two known speed-up levers ... tracked as a perf follow-up" @ docs/eviction.md:371-378 → the tables were taken with the 200-tree model on 2026-05-17 (93dbe255); the baked model has been 16 trees since 77ae4a68 (2026-05-24, commit text "clears <1 µs hot-path target", Pi 5 ~300 ns) and #961 is CLOSED. The doc's own Open Issues entry (docs/eviction.md:1180-1191) gives ~270 ns. Severity H (headline research result reversed for XGBoost; still true for MLP/CACHEUS).
  2. Latency tables "Default build | Real models" for xgboost (23,419 / 240,270 ns QEMU; 15,029 ns Pi 5; 21,956 ns Jetson) @ docs/eviction.md:321, 344, 360 → measured with the 200-tree generated file that was replaced in 77ae4a68 / 2b0b5124 (xgb_policy_generated.rs:2-3, imported 2026-05-27, 16 trees). Not re-measured with the shipping model. Severity H.
  3. "For context, the learned eviction *inference* costs ~15 µs (XGBoost) to ~130 µs (MLP) on this CPU — so against a 55 µs SD fault, XGBoost amortizes and the MLP is marginal" @ docs/eviction.md:548-550 (written 2026-05-22, ba9ebe7a) → baked XGBoost is ~270-300 ns since 2026-05-24/26 (docs/eviction.md:1189-1191; 77ae4a68). Severity M.
  4. Jetson latency table "jetson-nano-1, Cortex-A78AE @ 1.5 GHz under NS-EL2/VHE ... captured 2026-05-17" @ docs/eviction.md:348-351 → that was the kexec-from-Linux boot (removed, docs/adr/0018-jetson-uefi-direct-only.md; Jetson UEFI-direct boot landed in PR #1085 in November); the CPU clock then varied with the governor (before the #1053 NDIV pin). Unlike the GPU tables at :692 and :725, this table carries no "former kexec boot" label. Severity M.
  5. GPU cacheus run "On jetson-nano-2 (2026-11-02, `EVICTION_MODELS=ON`, all three helpers preserved, the batched eviction producer) ... 267 were GPU-served at 250 µs ... (That run needed a current producer build: the one in `/root/gpu-mnist` predates batching, #1063.)" @ docs/eviction.md:621-628 → 2026-11-02 predates the cold-channel pipelines (1e2cf433, #1092, 2026-11-03); "helpers preserved" and the Linux producer in `/root/gpu-mnist` are the kexec path removed by ADR 0018. Not labelled as kexec-boot. Severity M.
  6. Producer `--batch` ("default 64, at most 256"; "`--batch 256` also works") @ docs/eviction.md:635-637, 720-723, 734-737 → on the only supported Jetson path the pipeline is built in-kernel with a fixed batch of 64 (ga10b_cold_pipelines.h:146 `GA10B_CP_EVICT_BATCH 64u`); there is no producer and no `--batch` option. Severity M.
  7. "Steady state is unchanged at 0.72 ms." @ docs/eviction.md:768-769 → contradicts the same section's current figure 0.25 ms after #1036 (docs/eviction.md:737, 754, 879); and :880 says "0.71 ms before" vs table 0.72 ms. Severity L.
  8. Code pointers in the history section to removed files: `ga10b_handoff_reserve.c` @ :807 and `ga10b_gmmu_enum_pages` @ :824 → no such file/function in tree (`ls kernel/gpu/nvidia/` has only ga10b_channel_handoff.h; `git log -S ga10b_gmmu_enum_pages` last touched in 2e612e48, the #1252 removal). Severity L (section is labelled history but the pointers read as live).
  9. Feature list: "`model_active_inferences` (placeholder 0 until M5/M6 scheduler feed), `access_pattern` (placeholder 0 — `BlockMeta` doesn't yet track this)" and global "nine zeros reserved ... (`num_loaded_models`, ...)" @ docs/eviction.md:178-185 → slot 11 wired (features.rs:286-287, #122), slot 12 wired (features.rs:290, #979), slot 17 wired (features.rs:295). Only 8 global slots (19-26) are zero. The same doc's e2e section (:432-436) says access_pattern is threaded through. Severity M.
  10. MLP size: "int8 MLP (~5 KB)" @ :25 vs "~20 KB of weights + predict fn" @ :168 → 4,304 int8 weights (~4.3 KB) plus biases/scales (mlp_policy_generated.rs:9-142); 20 KB is the generated source-file size. Severity L.
  11. "`EVICTION_MODELS=ON` ... still ~30 KB until M4 calls them; LTO drops the unused weight tables" @ :25 → M4 policies call the predictors (xgboost.rs/mlp.rs), and the doc's own size table gives +345,408 B for `EVICTION_MODELS=ON` (:901). Severity L.
  12. "Accessors ... enable runtime introspection for the upcoming `eviction stats` shell subcommand (M7)" @ :219-221 → `eviction stats` exists (shell_sys.c:9000 area, help.c:1151). Severity L.
  13. Runtime layout tree @ :111-145 omits `blob.rs`, `store.rs`, `registry.rs` runtime-blob duties, `runtime_mlp.rs`, `runtime_cacheus.rs`, `runtime_xgboost.rs` (runtime/src/mm/eviction/mod.rs:12-19). Severity L.
  14. Test counts: "**Eviction Policy Tests** Unity suite (24 tests)" @ :1047 → kernel/tests/test_eviction.c has 45 `RUN_TEST` entries. "`rust_eviction_run_tests()` itself exercises 91 internal invariants (87 when `ai_eviction_models` is off)" @ :1097-1099 and "91 internal CACHEUS / MLP / feature-extraction checks" @ :938 → `rust_eviction_run_tests` (runtime/src/lib.rs:2996-4811) contains 182 `check!(` sites. Both counts date from 2026-04-13 (git blame 2ac4ed50 / 56fae250). Severity M.
  15. Open Issues: #932 and #448 shown pending (☐🎫) @ :1146-1161 → both CLOSED. #961 shown pending (☐🎫) @ :1173 → CLOSED. #953 dependency "#116 (multi-CPU stress)" @ :1170 → #116 CLOSED. Severity M.
  16. "`eviction blob load/activate xgboost`" @ :1158 → the verbs are `eviction model load|activate <kind>` (shell_sys.c:9046-9070 area; help.c). Severity L.
  17. "it is tracked as part of the multi-CPU concurrent alloc stress test (#116)" @ :952-954 → #116 CLOSED. Severity L.
  18. Binary-size table (`DISABLE_EVICTION=ON` 2,444,536 B, default 2,580,376 B, models 2,789,944 B) @ :899-904 → captured 2026-04-22 or earlier (git blame ec3a2e9d), with the 200-tree (~1.3 MB source) model; the baked model is now ~140 KB source (generated/mod.rs:9-10). Severity L (absolute ELF sizes are certainly stale; deltas unknown).
- Missing topics:
  - `eviction policy weight|workspace <name>` per-pool policy (help.c:1149-1150, #120) — not in the Shell section.
  - `eviction trajectory [N]` (shell_sys.c:9107), `eviction demo|pressure` (shell_sys.c:9150, #194), `eviction features` (shell_sys.c:9285, #112), `eviction model autoload` (shell_sys.c:9031) — not in the Shell section (`model load/clear` only appear in passing).
  - Lua API `slm.eviction_policy/_set_policy/_stats/_model_*` (help.c:1014-1021).
  - Runtime blob path (store.rs staged/active/rollback; `blob_autoload.conf`) only described via the #983 gotcha; no reference section.
  - GPU eviction on UEFI-direct: no measurement of any kind since the cold-channel pipelines (#1092) landed; the doc should state that.
- Overlap with: docs/eviction-xgboost-graduation.md (import procedure, :65-105 vs graduation Steps 3-4); docs/benchmarks.md:540-606 (`bench xgb-equiv-evict`); docs/design/gpu-policy-models.md (GPU dispatch design); docs/fact-sheets/ai-eviction.md (matrix).
- Numbers stated:
  - Binary cost ~30 KB default @ :24; XGBoost ~150 KB source @ :25, :167; MLP ~5 KB @ :25 / ~20 KB @ :168 — provenance none.
  - CACHEUS ml_only 0.212 vs all_5 0.427 mean normalised fault rate @ :214-215 — sibling sweep (slm-os-page-sim RESULTS.md); provenance partial (missing sim commit/date); predates the #989 retrain (commit 2b0b5124 reports K=16 0.173, K=32 0.172).
  - `CACHEUS_DEFAULT_LR = 0.4`, `WINDOW = 200`, min_weight 0.01, feedback window 200 ms @ :207-218, :231 — match code (cacheus.rs:58-59, tracker.rs:39).
  - QEMU latency table @ :314-323 — partial (date 2026-05-17, cortex-a76 TCG, no sha); 200-tree XGBoost, superseded.
  - Pi 5 latency table @ :337-346 — partial (pi-5-2, 2.4 GHz, date, issue #108; no sha); 200-tree XGBoost superseded.
  - Jetson latency table @ :353-362 — partial (jetson-nano-1, "1.5 GHz", date; no sha); **kexec boot**, unlabelled; 200-tree.
  - Jetson/Pi 5 ratio 1.3-1.5x, QEMU/HW ~15x @ :364-371 — derived from above.
  - e2e fault% matrix (8 policies × 8 scenarios) @ :470-479 — partial (seed-42 traces, 2026-05-22, pi-5-2 and QEMU; no sha); ML rows superseded per :481-484 (2026-11-02 host replay + pi-5-1, no sha). Deterministic and platform-independent per :524-527.
  - Reload latency ≈55 µs per 2 KB block (SD) @ :546-547 — partial (board implied pi-5-2, date 2026-05-22 by blame; no sha, no card model).
  - XGBoost ~15 µs / MLP ~130 µs inference @ :548-549 — stale (see claim 3).
  - "dominant feature (76% of XGBoost gain)" @ :435 — none (sibling-model statistic, pre-retrain).
  - GPU cacheus 11,323 decisions, 267 GPU-served at 250 µs avg (216-292 µs) @ :621-625 — partial; **kexec boot** (2026-11-02, Linux producer), unlabelled.
  - Batched dispatch 156 attempts / 12,404 decisions / 187 GPU-served / 759 vs 738 µs select / 204 GPU-served at batch 256 @ :701-723 — partial (jetson-nano-2, 2026-10-30, no sha); **kexec boot**, labelled.
  - GPU dispatch latency 0.72/2.37 ms → 0.25/0.56 ms; GEMM 313/164/86 → 57/33/21 µs; 9 µs one-CTA; first dispatch 88.6/84.1 ms → 4.1 ms (inherit 2.1 ms) @ :734-769 — partial (jetson-nano-2, 2026-10-30); **kexec boot**, labelled. "Inherit" step no longer exists on UEFI-direct.
  - CPU-only select over 64 candidates ~0.74 ms; select averages 738-1011 µs @ :752-773 — partial; kexec boot.
  - 1/10, 8/10, 10/10 GPU-served boots, Fisher p = 0.0055 / 0.0001 / 0.03; 101/156 inherit (~65%) @ :782-855 — kexec boot, labelled history.
  - Toggle-matrix 1248 attempts, mlp 164/368 faults @ :867-875 — kexec boot (b9de6824, 2026-10-30).
  - Binary sizes @ :899-904 — partial (QEMU_VIRT Release, no date in doc, blame 2026-04-22), stale.
  - Heap ~8 KB CACHEUS, ~4 KB tracker, <16 KB total @ :908-914 — none (estimate).
  - Test counts 24 / 91 / 87 @ :1047, :1097 — stale (45 / 182).
  - xgb-equiv-evict ~300 ns (296-303), ~1.41 ms blob, ~270 ns (268-271) after retrain @ :1180-1191 — partial (pi-5-2, 2.4 GHz; no sha, no date in doc; commit messages 77ae4a68 / 2b0b5124 give dates 2026-05-24/26). These are the current XGBoost numbers but sit only in the Open Issues list.
  - NFR 1.96 → 0.0 on multimodel_skew @ :1187 — sim; partial (commit 2b0b5124).
- Contradictions where the code may be the wrong side: none found. (The "<1 µs" target is met for XGBoost; MLP/CACHEUS still miss it on CPU by design.)
- Verdict: **rewrite** (M-L, ~3-4 h). The reference parts (policies, CACHEUS, allocator integration, e2e harness, contracts) are accurate; the latency section needs re-measurement or explicit "200-tree, superseded" labels, the GPU section needs to be split into "UEFI-direct current (unmeasured)" and kexec history (or move the history to docs/archive), and the open-issues list and test counts need updating. Consider moving the kexec GPU history (:775-891) to docs/archive.

---

##### docs/eviction-extended-features.md (74 lines, last touched 2026-04-16, cb229889 AI eviction: wire feature slots 11 + 17 + design doc for extended features)

- Purpose / audience: design note for adding kernel-side signals to the 27-feature eviction vector. Researcher.
- Stale or wrong claims:
  1. "**Status:** Design only. Requires sibling project changes + retraining." @ :7 and "**Slot 11 (model_active_inferences)** and **slot 17 (num_loaded_models)** are already defined in the feature layout but hardcoded to 0." @ :37-38, "(slot 11 is placeholder 0 today)" @ :30 → both slots are wired (features.rs:286-287, 295) by the same commit that created this doc (cb229889); #122 CLOSED 2026-04-16. Severity M.
  2. "the generated weight files carry an implicit feature count; `FEATURE_NAMES.len()` must match at import time" @ :60-62 → the check is now a compile-time const assertion on count and names (generated/mod.rs:57-125, #952 Phase 2). Severity L.
  3. Signal sources: `gpu_get_info().pending_ops` @ :32 → `gpu_get_info` exists (kernel/gpu/gpu.c) but no `pending_ops` field anywhere in kernel/ or runtime/. `cpu_runqueue.running_ticks` @ :27 exists only in net code (kernel/net/iperf3d.c) — the scheduler field is not named so. Severity L.
- Missing topics: whether a retrain with slots 11/17/12 populated ever happened (#989 retrain used the 8-scenario dataset; doc does not say); the slots still zero (19-26, features.rs:297-304).
- Overlap with: docs/eviction.md:170-193 (feature list).
- Numbers stated: effort estimates only (1 day / 1 week) @ :64-70 — not measurements.
- Contradictions where the code may be the wrong side: none.
- Verdict: **merge into docs/eviction.md** (S, <1 h): one short "Feature vector: wired vs placeholder slots, candidate extensions" subsection; the rest is a closed design.

---

##### docs/eviction-online-retraining.md (139 lines, last touched 2026-04-22, ec3a2e9d Land Lua admin split, demo fixes, and dynamic policy loading plan)

- Purpose / audience: design for collecting eviction traces on target, retraining offline, hot-swapping weights. Researcher.
- Stale or wrong claims:
  1. "Currently, eviction policy weights are imported once via `scripts/import_eviction_weights.sh`" @ :4-6 and Phase 3 "Hot-Swap Weight Reload (Future)" @ :93-107 → runtime hot-swap exists: `eviction model load|activate|rollback|clear <kind>` stages and atomically activates XGBoost / MLP / CACHEUS-config blobs (runtime/src/mm/eviction/store.rs:1-6; shell_sys.c:9013-9100; boot autoload blob_autoload.c:40-42; #448 CLOSED). Severity M.
  2. "**Status:** Design only. Not implemented." @ :10 → partly true (Phase 1 trace ring, `eviction trace flush` @ :73, and the converter do not exist: no `trace` subcommand in cmd_eviction, shell_sys.c:8932-9300) but Phase 3 is implemented (claim 1). #119 was closed "COMPLETED" on 2026-04-16 for the design doc only. Severity M.
  3. "the kernel compiles with `-mgeneral-regs-only`; training would need to run in a Rust task with full FP context" @ :120-122 → the eviction path already runs f32 in the Rust runtime on every context (docs/eviction.md:926-939; context.S eager FP save). Severity L.
- Missing topics: the CACHEUS online weight updates and `eviction trajectory` are the only online learning that exists; the doc does not point to them.
- Overlap with: docs/eviction.md (#983 runtime-blob gotcha), docs/eviction-xgboost-graduation.md (blob vs baked paths).
- Numbers stated: 64 KB ring / 4096 events / 16 B, 100 ms epoch, ~256 KB heap @ :66, :115-119 — proposals, not measurements.
- Contradictions where the code may be the wrong side: none (Phase 1 is a proposal, not a spec the code claims to implement).
- Verdict: **rewrite** small (S) as a "status of the online-learning plan" note (Phase 3 done via runtime blobs, Phases 1/2/4 not started), or **merge into docs/eviction.md** as a future-work subsection. Not archive: Phase 3 shipped.

---

##### docs/eviction-xgboost-graduation.md (281 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360))

- Purpose / audience: procedure for promoting a runtime-blob XGBoost model to the baked `xgb_policy_generated.rs`. Developer/researcher. Uses second person throughout ("you", "your") — against the project style rule.
- Stale or wrong claims:
  1. "**the baked code silently uses the wrong index at every node** ... Nothing in the build catches this today. [Phase 2 of #952] adds ... `const_assert!` ... Until that lands, **diff `feature_names` ... by hand**" @ :180-189, and "Until [Phase 2 of #952] lands the compile-time guard, the consistency check is manual" @ :257-260 → the guard landed with this doc (5bd2757f, 2026-05-17): generated/mod.rs:57-125 compares `GENERATED_FEATURE_NAMES` with `FEATURE_NAMES` and panics at compile time; generated/mod.rs:20-23 and features.rs:99-102 point back to this doc's §Feature schema invariants. Severity M.
  2. "[#961] — XGBoost latency at ~4-22 µs/select_victim on Pi 5 / Jetson misses the < 1 µs hot-path target; affects whether to graduate at all." @ :279-281 → #961 CLOSED; 16-tree baked ~270-300 ns on Pi 5 (77ae4a68; docs/eviction.md:1189-1191). Severity M.
  3. "`CMakeLists.txt:2222` (`ENABLE_EVICTION_MODELS` adds `CONFIG_AI_EVICTION_MODELS=1`...)" @ :206-207 → option is at CMakeLists.txt:2780-2794. Severity L.
  4. "`BlockFeatures = [f32; 27]` | `runtime/src/mm/eviction/policy.rs:45`" @ :248 → policy.rs:49. Severity L.
  5. "Tests under `kernel/tests/test_eviction*.c` and `runtime/src/mm/eviction/tests/`" @ :211-212 → no `runtime/src/mm/eviction/tests/` directory; eviction Rust tests live in runtime/src/lib.rs (`rust_eviction_run_tests`, :2996) and module `#[cfg(test)]` blocks. Severity L.
  6. "Stage to the Pi 5 / Jetson via labctl" @ :87 → Jetson staging is now via the NVMe ESP / SD Linux (`scripts/jetson-uefi-deploy.sh`, ADR 0018); labctl sdwire is Pi 5 only. Severity L.
- Missing topics: the actual graduation history (2b0b5124 swapped to retrained 16-tree on 2026-05-26 with 1000/1000 match) as a worked example.
- Overlap with: docs/eviction.md §Importing Trained Weights (:65-105); docs/benchmarks.md:540-606.
- Numbers stated: tolerance 1e-4 (via benchmarks.md link); 4-22 µs @ :280 — stale.
- Contradictions where the code may be the wrong side: none.
- Verdict: **rewrite** (S-M, ~1 h): remove "until Phase 2 lands" text, fix line refs, drop second person, update #961 status. Keep as a separate procedural doc.

---

##### docs/fact-sheets/ai-eviction.md (36 lines, last touched 2026-05-09, e987483d docs/fact-sheets: trim history/narrative; relocate slm-integration spec)

- Purpose / audience: one-page capability matrix for AI eviction across platforms. New-reader / developer.
- Stale or wrong claims:
  1. "Classical policies | LRU, LFU, MRU, random, FIFO" @ :9 → policies are `lru`, `lfu`, `arc`, `slm` (+ `first_candidate` test policy); no MRU, random or FIFO (registry.rs:118-128). Severity H.
  2. "ML-based policies | XGBoost, int8-quantized MLP | Same | Same | Same" @ :10 and "Build gate | Part of default kernel (no opt-in flag)" @ :20 → the framework is default-on, but the trained XGBoost/MLP are only linked with `EVICTION_MODELS=ON` (Makefile:137 default OFF); default builds score with 0.5 stubs (xgb_stub.rs:13-15). Severity H.
  3. "**GPU-accelerated eviction inference** — not implemented ... blocked on #258 / #185 on NVIDIA" @ :25 → implemented on Jetson: GPU-batched `MlpPolicy` (and CACHEUS's MLP expert) via `slm_gpu_run_eviction_batch`, `gpu use eviction on`, pipeline on the cold channel (ga10b_cold_pipelines.c, #965/#1020/#1092 CLOSED); #258 CLOSED. Severity H.
  4. "Online retraining | ✅ (landed per `docs/eviction-online-retraining.md`)" @ :17 → that doc says "Design only. Not implemented." (docs/eviction-online-retraining.md:10); what exists is runtime blob hot-swap (store.rs) and CACHEUS online weights. Severity M.
  5. "Two-pool model | Cold / hot with promotion heuristic" @ :15 → the two pools are Weight and Workspace (runtime/src/mm/eviction/policy.rs:15-19); there is no cold/hot promotion. Severity M.
  6. "Observability | `eviction stats`, trajectory plots via `sched trace` (#194)" @ :21 → trajectory is `eviction trajectory [N]` (shell_sys.c:9107); #194 is the `eviction demo|pressure` command (shell_sys.c:9150). Severity L.
  7. "MLP size | ~20 KB quantized" @ :13 → ~4.3 KB int8 weights (mlp_policy_generated.rs); "XGBoost tree count | Varies by trained model" @ :14 → 16 (xgb_policy_generated.rs:3). Severity L.
  8. "Multi-process-space eviction — no MMU multi-AS support yet (see memory.md)" @ :28 → per-task TTBR0 + ASID exists on ARM64 (docs/fact-sheets/memory.md:19, :44; kernel/mm/vmm.c). The model pools are kernel-global, so per-process policy is still moot, but the stated reason is wrong. Severity L.
  9. "`docs/eviction.md` (narrative, 550+ lines)" @ :32 → 1208 lines. Severity L.
- Missing topics: per-pool policy (`eviction policy weight|workspace`), runtime model blobs + autoload, `bench eviction-e2e`, `EVICTION_DEFAULT_POLICY`, Lua `slm.eviction_*`.
- Overlap with: docs/eviction.md (everything).
- Numbers stated: 27 features (correct, features.rs:111), ~20 KB MLP (wrong). No performance numbers.
- Contradictions where the code may be the wrong side: none.
- Verdict: **rewrite** (S, <1 h). Three H errors in a 36-line sheet.

---

##### docs/fact-sheets/ai-scheduler.md (80 lines, last touched 2026-11-06, 28abd3cf Keep sched passes on the CPU while a runtime MLP is active (#1150))

- Purpose / audience: capability matrix for AI scheduler policies. New-reader / developer / researcher.
- Stale or wrong claims:
  1. "Policies registered | round-robin (baseline), `ai_mlp`, `ai_ppo`, `ai_xgb` | + `ai_hailo` (NPU) | ..." @ :13 → baseline policy is named `heuristic` (sched_heuristic.c:172), and `ai_hailo` is registered on every non-x86 platform including QEMU (sched_ai.c:797-799). Severity M.
  2. "Action space | 24 (platform-specific) | 24 | 42 (6 cores × 7 actions) | 24" @ :16 → 24 only on Pi 5; QEMU and x86-64 get 42 (ai_types.h:62-66). Also "6 cores × 7 actions" is wrong arithmetic: 42 = (6 cores + GPU slot) × 3 priority × 2 preempt (ai_types.h:51-53). Severity M.
  3. "MLP architecture | Fully-connected, 2 hidden layers, ReLU" @ :17 → 108→256→256→128→N, three hidden layers (ai_types.h:117-124). Severity L.
  4. "PPO architecture | Actor-critic (MLP policy head + value head)" @ :18 → the kernel holds only the actor, same shape as the MLP (ai_weights.h:45-59); no value head is compiled in. Severity L.
  5. "Decision trigger | ... Pi 5: Hardware tick (opt-in `SECONDARY_PREEMPT=ON`) / synthesized at yield (default) | Jetson: Same (synthesized at yield)" @ :27 → hardware tick is the default on both (Makefile:82-83, 106-109; #777, #755, #1050). Severity H (misstates the default scheduling model on both boards).
  6. "**Online weight update / training in-kernel** — not implemented. Weights are compile-time frozen." @ :58 → MLP/PPO/config/thresholds/rebalance/XGBoost blobs can be staged and activated at runtime (runtime_model.h:9-18; `sched model load|activate`, help.c:1482-1490); the same sheet's GPU row (:24) refers to "an active runtime model (#1113)". In-kernel training is indeed absent. Severity M.
  7. "**On-target bit-equality test against Python `TripleClassifier.predict`** — ... A scripted shell verb is the smallest follow-on" @ :69 → `bench xgb-equiv <vectors> <expected>` exists (shell_sys.c:3166-3176; landed 386548bc #921, 2026-05-15; binary-classifier fix 443f6129 closes #920). Severity M.
  8. "Hailo-8 NPU offload is available on Pi 5" @ :3-4 and "On Pi 5 it remains gated by the AI HAT+ link-training work (#260)" @ :57 → Hailo inference dispatch is wedged and was closed not planned (#682, #1001 CLOSED NOT_PLANNED); #260 is a merged PR, not the blocker. `ai_hailo` is registered but cannot serve decisions. Severity M.
  9. "Full Plan A exported weights real-workload validation — done ... Hardware comparison matrix lands in `docs/benchmarks.md` ... see #884" @ :59-68 → OK as a pointer, but omits the 2026-05-22 caveat that DL-miss % is noise-dominated and not a ranking (docs/benchmarks.md:351-376) and the #1069 placement-only caveat (benchmarks.md:253-261). Severity M (missing caveat on a research claim).
  10. "Runtime policy switch | `sched_set_policy(name)` shell cmd `sched policy <name>`" @ :14 — correct. "Weight storage ... XGBoost cascade is runtime-only (`xgb_sched.smb` blob)" @ :20 — correct but MLP/PPO runtime blobs are omitted. "Binary size impact +1-3 MB" @ :22 → two f32 models of 131,328 + up to 5,376 floats each ≈ 1.05 MB (ai_types.h:117-124); the 3 MB figure is the C source size (ai_weights_mlp.c 3,109,890 B). Severity L.
- Missing topics: `sched ai-prio [on|off]` (help.c:1480, #1069 priority actions now applied); `sched aitrace` (#880); `AI_WEIGHTS=synthetic|real` build axis (Makefile:36) is mentioned only in prose; `preempt` bit still ignored (#1077, per benchmarks.md:261).
- Overlap with: docs/scheduler.md §AI scheduling; docs/benchmarks.md:222-610.
- Numbers stated: 108-dim state (correct, ai_types.h:26); <50 µs target @ :28 (target, not measurement); ~9 MB XGBoost blob @ :21 (runtime_model.h:14 says the same; provenance none).
- Contradictions where the code may be the wrong side: none.
- Verdict: **rewrite** (S-M, ~1 h).

---

##### docs/fact-sheets/smp.md (40 lines, last touched 2026-11-11, 98e17440 Remove the CPU-sharing NC axis on Pi 5 and Jetson (#1193) (#1225))

- Purpose / audience: SMP capability matrix. New-reader / developer.
- Stale or wrong claims:
  1. "Secondary-CPU idle behavior | ... Pi 5: WFI under HW preempt opt-in / WFE under default coop" @ :24 → HW preemption is the Pi 5 default (Makefile:106-107, #777); idle uses WFI when `SECONDARY_PREEMPT` is defined (kernel/sched/sched.c idle_task_func, the `#elif defined(SECONDARY_PREEMPT)` branch ~line 744). Severity M.
  2. "Pi 5 secondary-CPU dormancy (#216) — ... root cause still open." @ :28-31 and "15/15 pass (modulo #216 dormancy flake)" @ :21 → #216 CLOSED COMPLETED 2026-05-06 after the CPU resurrection supervisor (5676396a #637, fada6082 #638; kernel/sched/cpu_supervisor.c). Severity M.
  3. "Work stealing | ON | ON | ON | ON" @ :20 → QEMU default is OFF (CMakeLists.txt:2470-2471). Severity L.
- Missing topics: cpu_supervisor resurrection (`cpu resurrect <N>`), Jetson NDIV sync at SMP init (#1053, kernel/drivers/tegra_cpufreq.c), `bench idle-wakes`.
- Overlap with: docs/smp.md (narrative, deferred), docs/fact-sheets/preemption.md (idle rows duplicated).
- Numbers stated: test counts 5/5, 15/15, "6-core `bench smp` 5/5" @ :21 — provenance none (no date, sha, board).
- Contradictions where the code may be the wrong side: code comment kernel/sched/smp.c:149-151 says "all secondary-CPU idle paths use WFE" — the code (sched.c idle_task_func) uses WFI under SECONDARY_PREEMPT; the comment is stale, not the doc. (Code-comment fix, not an issue against behaviour.)
- Verdict: **rewrite** small (S). Sheet is mostly accurate after #1193.

---

##### docs/fact-sheets/preemption.md (88 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360))

- Purpose / audience: preemption capability matrix + build flags. Developer / lab-operator.
- Stale or wrong claims:
  1. "**FIQ delivery experiment on Jetson** — `timdiag fiq` subcommand disabled" @ :72-73 → `timdiag fiq` runs (shell_sys.c ~9683-9686) with a printed warning "FIQ test writes ICC_IGRPEN0 — may crash if TF-A traps it!"; it is excluded from the default `timdiag` run only. Severity L.
  2. "Work stealing | ON | ON | ON | ON" @ :25 → QEMU default OFF (CMakeLists.txt:2470-2471). Severity L.
- Missing topics: none significant. Matrix rows (timer IRQ 30 on QEMU, 26 on Pi 5/Jetson, LAPIC vector 48) match kernel/include/platform.h:59, :171, :840 and kernel/arch/x86_64/x86_lapic_consts.h:33. Build-flag text matches Makefile:82-117 and CMakeLists.txt:383-387.
- Overlap with: docs/fact-sheets/smp.md (idle rows), docs/scheduler.md (deferred).
- Numbers stated: 100 Hz tick (matches); "Pi 5 hardware check (pi-5-2): 10/10 boots ... 2 s non-yielding Lua loop" @ :49-51 — partial (no date, sha); "boot_test --count 10 10/10 on jetson-nano-2 (2026-05-09)" is in CLAUDE.md, not here.
- Contradictions where the code may be the wrong side: code comment kernel/include/platform.h:165 says "JETSON_HW_TICK=OFF (default)" — Makefile:82-83 defaults ON. Stale code comment, doc is right.
- Verdict: **keep** (trivial fixes, S).

---

##### docs/work-stealing-bench.md (225 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (#1360))

- Purpose / audience: work-stealing load-imbalance benchmark method and results; S4 default-flip record; sustained mode and share assertion. Researcher / developer.
- Stale or wrong claims:
  1. "`make kernel` — `CONFIG_WORK_STEALING=OFF`, stealing inert. All N tasks serialize on CPU 1." @ :25-26 → only QEMU defaults OFF; Pi 5, Jetson and x86-64 build ON (CMakeLists.txt:2467-2469). The doc's own §S4 (:193-206) says so. Severity M.
  2. "**Task count:** 8 by default, override via `bench stealing N` up to 64." @ :39-40 → default is 16 (shell_sys.c:2853 `uint32_t n_tasks = 16;`, unchanged since 28ffc4ed, the S3 commit); max 64 (`S3_MAX_TASKS`, shell_sys.c:2000) is correct. Severity L.
  3. "## x86-64 — pending unblock. Blocked on #141 (libm 0.2 f16 + rustc 1.92 on x86_64-unknown-none)." @ :123-132 → #141 CLOSED; x86-64 builds (CLAUDE.md build commands; CMake defaults stealing ON on X86_64). No x86 number captured. Severity M.
  4. "a single task takes a few hundred microseconds on Pi 5 / Jetson" @ :15-17 → the Pi 5 table reports 2,476 µs per task with stealing OFF and 792 µs ON (:78-79). Internal inconsistency. Severity L.
  5. "amortises against a fixed 20 ms tick granularity" @ :105-106 → the tick is 100 Hz (10 ms) on every platform (docs/fact-sheets/preemption.md:13; kernel timer config). Severity L.
  6. "The `bench stealing` output (and the `cpu` shell command) prints a per-CPU table with four columns" @ :136-144 → not re-verified column by column; `sched stats` prints the work-stealing counters (shell_sys.c:425-429). Listed as unverified, not stale.
- Missing topics: sustained-mode result numbers on Pi 5 (only Jetson #1216 shares are quoted); post-#1193 / post-UEFI re-run.
- Overlap with: docs/smp.md (deferred), docs/scheduler.md (deferred), CMakeLists.txt:2440-2466 comment block (duplicates the S4 rationale).
- Numbers stated:
  - QEMU 22.9 ms OFF / 13.4 ms ON, 1.71x (N=8) @ :50-53 — partial (2026-04-14, QEMU -smp 4; no sha, no host).
  - Pi 5 39.6 / 12.7 ms, 2476 / 792 µs per task, 3.12x (N=16) @ :78-79 — partial (2026-04-14, BCM2712 2.4 GHz; no sha, no board name). Predates #1193 (NC axis removal), #777 (HW preempt default), #1047 (task IRQ unmask) — all three change the scheduling path.
  - Jetson 19.8 / 20.9 ms, distributions @ :102-103 — partial; **kexec boot**, labelled at :98; CPU clock not recorded.
  - Jetson #1216 thief shares 0.40-0.83 of best @ :176-179 — partial (jetson-nano-2, coherency run 3; boot path not stated, date ~2026-11).
  - "20.9 ms, 2/4/4/4/1/1" repeated @ :203 and CMakeLists.txt:2460.
- Contradictions where the code may be the wrong side: none.
- Verdict: **rewrite** (M, 1-2 h): every result predates #777/#1047/#1193 and the Jetson row is kexec; needs a re-capture section and the default-build text fixed. Keep as the work-stealing results doc.

---
#### Research-claim inventory (numbers) — target docs + docs/benchmarks.md:222-610 (inventory only)

Columns: claim — doc:line — provenance — kexec-boot? — status.

##### Policy decision latency, CPU vs GPU

| Claim | Doc:line | Provenance | Jetson kexec? | Status |
|---|---|---|---|---|
| Eviction select_victim latency, 8 policies, QEMU (xgboost 23,419/240,270 ns; mlp 52,223/1,877,428; cacheus 100,313/2,124,355) | eviction.md:314-323 | partial (2026-05-17, TCG, no sha) | n/a | XGBoost superseded (200-tree) |
| Same, Pi 5 (xgboost 4,117/15,029; mlp 4,157/129,151; cacheus 8,999/145,061; classical 4-497 ns) | eviction.md:337-346 | partial (pi-5-2, 2.4 GHz, 2026-05-17, #108; no sha) | n/a | XGBoost superseded |
| Same, Jetson (xgboost 6,098/21,956; mlp 6,170/174,248; cacheus 13,311/197,228) | eviction.md:353-362 | partial (jetson-nano-1, "1.5 GHz", 2026-05-17; no sha) | **yes, unlabelled** | stale |
| Baked 16-tree XGBoost ~300 ns (296-303), ~270 ns after retrain (268-271); blob path ~1.41 ms | eviction.md:1180-1191; benchmarks.md:580-586 | partial (pi-5-2; dates only in commits 77ae4a68 / 2b0b5124) | n/a | current; buried in Open Issues |
| "XGBoost ~15 µs, MLP ~130 µs" vs 55 µs SD fault | eviction.md:548-550 | derived from 200-tree table | n/a | stale for XGBoost |
| GPU eviction dispatch 0.25 ms (batch 64) / 0.56 ms (batch 256); before #1036 0.72 / 2.37 ms | eviction.md:734-737, 754, 879 | partial (jetson-nano-2, 2026-10-30) | **yes, labelled** | not re-measured on UEFI-direct |
| CPU-only select_victim over 64 candidates ~0.74 ms; run averages 738-1011 µs; 759 vs 738 µs | eviction.md:715, 752-773 | partial | yes, labelled | — |
| GPU cacheus 250 µs avg (216-292 µs) | eviction.md:621-625 | partial (2026-11-02) | **yes, unlabelled** (Linux producer) | stale |
| First GPU dispatch 88.6 / 84.1 ms → 4.1 ms | eviction.md:760-768 | partial | yes, labelled | inherit step no longer exists |
| Sched decision latency heuristic ~2 µs, MLP 41.9 µs (Pi 5), ~1,000 µs (QEMU); "~21× slower" | benchmarks.md:241, 249, 265-266, 285, 373, 441-442 | none (no date, sha, board name, method) | n/a | headline number with no provenance |
| Sched XGBoost cascade 240,747 ns per decision | benchmarks.md:523 | partial (Pi 5, 2026-05-15) | n/a | measured before the #920 fix (443f6129) |
| Sched GPU MLP latency (Jetson) | none of the audited docs | — | — | **gap**: fact sheet says shipped (ai-scheduler.md:24) but no doc in this area gives a latency |
| <50 µs target | ai-scheduler.md:28; benchmarks.md:241 | target | — | — |

##### Hit-rate / fault-rate deltas

| Claim | Doc:line | Provenance | kexec? | Status |
|---|---|---|---|---|
| CACHEUS ml_only 0.212 vs all_5 0.427 NFR | eviction.md:214-215 | partial (sibling sweep; no sim sha) | n/a | predates #989 retrain (K=16 0.173 per 2b0b5124) |
| Prune 200→16 trees: mean NFR −21.5 % | commit 77ae4a68 only | partial | n/a | **not in any doc** |
| Retrain: multimodel_skew NFR 1.96 → 0.00; overall 0.222 → 0.173 | eviction.md:1186-1188 (skew only); commit 2b0b5124 | partial (sim) | n/a | overall figure only in commit |
| e2e fault % matrix 8 × 8 | eviction.md:470-479 | partial (2026-05-22, pi-5-2 + QEMU, seed 42) | n/a | ML rows superseded |
| ML rows as of 2026-11-02 (xgboost 55 69 67 32 51 67 2 62, ...) | eviction.md:481-484 | partial (host + pi-5-1; no sha) | n/a | current, prose only |
| LFU 50 vs 75 skew; ARC 5 vs 100 loop; ML 96-98 on skew | eviction.md:509-516 | from the superseded table | n/a | ML "underperform on skew (96–98%)" stale for xgboost (62) and cacheus (59) per :481-484; mlp still 98 |
| 76 % of XGBoost gain on predicted_reuse_dist | eviction.md:435 | none | n/a | pre-retrain |
| Reload ≈55 µs / 2 KB block (SD) | eviction.md:546-547 | partial | n/a | — |
| int8 vs f32 MLP agreement ≥ 85 % | eviction.md:1123 | test threshold | n/a | — |

##### DL-miss % (scheduling quality)

| Claim | Doc:line | Provenance | kexec? | Status |
|---|---|---|---|---|
| Pi 5 matrix: heuristic 31.2 %, ai_mlp syn 56.2 %, ai_mlp real 12.5 %, ai_ppo 93.7 %, ai_xgb 6.2 %* (heuristic fallback) + p50/p99/CoV/Tasks/s | benchmarks.md:396-401 | partial (pi-5-2, 2026-05-16, 3-run median; no sha) | n/a | placement-only (#1069) and noise-dominated (benchmarks.md:351-376) |
| Jetson matrix (UEFI-direct): 81.2 / 81.2 / 93.7 / 87.5 % | benchmarks.md:402-409 | **complete** (2026-12-04, jetson-nano-2, image + sha, NDIV 135 / 1728 MHz, EMC, method) | no | the only complete-provenance research row in the area |
| Former Jetson matrix 0.0 % all | benchmarks.md:413-418 | partial | yes, labelled | history |
| Noise: heuristic mixed 6.2-75 % (12 runs), ai_ppo deadline-heavy 25-100 % (6 runs) | benchmarks.md:356-358 | partial (pi-5-2, 2026-05-22) | n/a | — |
| Sibling sim: MLP ~99.6 % vs XGBoost ~95.3 % deadline compliance | benchmarks.md:272-278 | partial (sibling eval_summary.csv) | n/a | sim only |
| "Jetson's 36-action space" / PPO trained on 24-action space | benchmarks.md:427-428 | — | yes | 36 is wrong: Jetson is 42 (ai_types.h:64) — for auditor of benchmarks.md |
| "Action space 42 actions (7 cores x 3 x 2)" in the **Pi 5 (native)** table | benchmarks.md:243 | — | — | wrong for Pi 5 (24, ai_types.h:63) — for auditor of benchmarks.md |

##### PPO/MLP inference time and size

| Claim | Doc:line | Provenance | Status |
|---|---|---|---|
| MLP inference 41.9 µs Pi 5 | benchmarks.md:241, 249 | none | needs re-capture with method |
| Weight size MLP/PPO 3.0 MB each; "~3 MB per model" | benchmarks.md:237, 244-245 | none | 3 MB is the C source size; binary ≈525 KB per model (131,328 f32) — benchmarks.md:232-233 says 515 KB, inconsistent within the file |
| Kernel binary with AI 1.9 MB vs 824 KB | benchmarks.md:247 | none | almost certainly stale (current kernels are much larger) |
| XGBoost cascade ~9 MB, 462 K nodes | benchmarks.md:234, 246; ai-scheduler.md:21 | none | — |
| Eviction MLP ~5 KB / ~20 KB | eviction.md:25, 168; ai-eviction.md:13 | none | ~4.3 KB actual |

##### XGBoost equivalence

| Claim | Doc:line | Provenance | Status |
|---|---|---|---|
| Sched cascade bit-equality 23 / 1000 | benchmarks.md:522-534 | partial (Pi 5, 2026-05-15) | stale: #920 CLOSED by 443f6129 (binary classifier fix); no post-fix result recorded in the audited range |
| Eviction blob 1000/1000 at tol 1e-4, 1.41 ms; 100/100 at 1.43 ms | benchmarks.md:582-594 | partial (pi-5-2, 2026-05-17) | 200-tree blob |
| Eviction baked 1000/1000 at ~300 ns / ~270 ns | eviction.md:1180-1191 | partial | current |
| xgb_equiv mini-corpus host tests | benchmarks.md:545 | test | — |

##### Work-stealing speedups

| Claim | Doc:line | Provenance | kexec? | Status |
|---|---|---|---|---|
| QEMU 1.71x (22.9 → 13.4 ms, N=8) | work-stealing-bench.md:50-53, 204 | partial (2026-04-14) | n/a | pre-#1193/#1047 |
| Pi 5 3.12x (39.6 → 12.7 ms, N=16), 4/4/4/4 | work-stealing-bench.md:78-79, 202 | partial (2026-04-14, 2.4 GHz) | n/a | pre-#777/#1047/#1193 |
| Jetson 19.8 vs 20.9 ms, 2/4/4/4/1/1 | work-stealing-bench.md:102-103, 203; CMakeLists.txt:2460 | partial | **yes, labelled** | not re-measured |
| Jetson #1216 thief shares 0.40-0.83 of best | work-stealing-bench.md:176-179 | partial | not stated | — |

---

##### docs/scheduler.md (1443 lines, last touched 2026-11-16, e1441e8d One cache line per per-CPU lock and scheduler word; padded SPINLOCK_ARRAY elements; layout tests (#1263) (#1285))

(A helper agent audited this doc under the same brief. Auditor E spot-checked the broken link, STACK_SIZE and the smp_boot.S stride.)

- Purpose / audience: reference for the C scheduler: preemption model, priorities/deadline boost, policy vtable, run queues, slot reclaim (#1213/#1234), PI mutex, AI policies, per-CPU cache-line layout (#1263), work stealing. Developer + researcher; the #1263 section (~:1185-1320) is a research log.
- Stale or wrong claims:
  1. Link `[pi5-stage25-irqtest-findings.md](pi5-stage25-irqtest-findings.md)` @ :88 → the file is at docs/archive/investigations/pi5-stage25-irqtest-findings.md (ls). M.
  2. "Adds ~1 MB to binary size (mostly weight arrays; stub weights are all zeros)" @ :823 → `ai_weights_stub.c` is not built. CMakeLists.txt:2711-2714 links the trained `ai_weights_mlp.c` / `ai_weights_ppo.c` (or the `_real` files with `AI_WEIGHTS=real`, CMakeLists.txt:2418-2428). The file list @ :825 also omits inference_cpu.c, workloads.c, sched_trace_ai.c, ai_test_helpers.c and ai_config.h (CMakeLists.txt:2718-2731). M.
  3. Future Work lists "☐ AI inference engine / ☐ State vector extraction / ☐ AI policy implementation (`sched_ai.c`)" @ :1100-1102 → all three exist (ai_inference.c, ai_state.c, sched_ai.c:794-798). M.
  4. "See `TODO_-_PHASE_AI-Sched.md`" @ :1103 → archived to docs/archive/todos/. L.
  5. Architecture diagram @ :17-25 puts Rust `schedule_slm_task()` → FFI at the top of the live stack → nothing outside runtime/src/sched calls it (re-export only, runtime/src/sched/mod.rs:24), and `InferenceScheduler::submit` returns NotImplemented (runtime/src/sched/inference.rs:1184-1201). M.
  6. Example "hint.core_type = Efficiency (small model)" for a 50 ms deadline @ :722-723 → under 50 ms selects Performance (runtime/src/sched/deadline.rs:141-144; the doc's own table @ :737 agrees with the code). L.
  7. Migration snippet `spin_lock_irqsave(&rq_old->lock)` @ :438-442 → `struct cpu_runqueue` has no lock (sched.h:28-39); the code uses `rq_lock_irqsave` / `SPINLOCK_AT(rq_lock, cpu)` (sched.c:1654-1661). L (lock layout, #1365).
  8. `spin_lock_irqsave(&steal_deque_lock[cpu])` @ :1405 → the code uses `SPINLOCK_AT(steal_deque_lock, cpu)` (sched.c:1231); the doc itself says `&name[i]` no longer compiles. L.
  9. The `struct cpu_runqueue` listing @ :331-338 omits `CACHE_LINE_ALIGNED` and the AI `running_ticks` / `total_ticks` (sched.h:35-39). L.
  10. "`#define TIMER_HZ 100` in `timer.c`" @ :1000-1003 → defined in kernel/include/config.h:33. L.
  11. "the target, if currently idle (WFE on ARM64 …), wakes immediately" @ :1119-1123 → default Pi 5 and Jetson builds idle in `wfi` (sched.c:743-757), and `smp_notify_cpu` only issues `sev` (smp.c:158-167), which does not wake WFI. The claim holds only for cooperative builds (sched.c:759-800). M.
  12. The `sched_policy_ops` listing @ :263-269 omits `has_gpu_backend` (kernel/include/sched_policy.h). L.
  13. Jetson work-stealing row "20.9 ms, 2/4/4/4/1/1" @ :1385 is presented as current → it was measured on the kexec boot (work-stealing-bench.md:98). M.
  14. Dead phase labels @ :31, :1056, :1090, :1110 ("Phase AI", "Phase 5", "Milestone 4+") → the milestones are Backlog/Icebox (CLAUDE.md Issue Tracking). L.
  15. "On jetson-nano-2 … CPU 0 now accumulates about 1%" @ :994 → the figure comes from 5ac93dec (2026-11-01), before UEFI-direct (eb094b73, 2026-11-03), so it is a kexec-boot figure stated as "now". L.
  16. Line references in the audit table @ :1330-1365 have drifted (e.g. `timer_handler_count` is at timer.c:172/177, doc says :171/:176; `smp_done_wb` is at shell_sys.c:1806, doc says :1775). L.
- Missing topics:
  - Blocking sleep queue (#319, task_sleep.c, timer.c:254-257).
  - CPU supervisor and `cpu resurrect`.
  - A section on `ai_hailo`.
  - The `cpu-mlp` inference device and the GPU backend (inference_cpu.c:109, sched_ai.c:211-233).
  - `sched model` runtime blobs (blob_autoload.c:43-47).
  - Rebalance runs only under `heuristic`, because the AI policies set `.tick = NULL` (sched_ai.c:283/376/686, sched_xgb.c:157).
  - `AI_WEIGHTS=real`.
  - The AI decision-trace ring (#880).
  - Rust lock rules (ADR 0011, runtime/CLAUDE.md; owned by #1365).
  - SWITCH_CHECK.
- Overlap with: docs/smp.md; fact-sheets/preemption.md and ai-scheduler.md; work-stealing-bench.md; ADR 0007 and 0008; docs/contracts/runtime-blob-formats.md; docs/sched-trace-format.md.
- Numbers stated:
  - "Estimated ~22µs on Cortex-A78 @ 1.5 GHz" per MLP inference @ :890 — an estimate, never measured (in the doc since 12f6e307, 2026-04-07); provenance none.
  - ~131K params / ~262K FLOPs @ :887 — computed; complete.
  - ~1 MB AI binary delta @ :823; XGBoost ~9 MB @ :823/:832; core_clf ~450 K nodes @ :863 — provenance none.
  - Utilization "337%" before #1045 @ :993 — partial; kexec, labelled.
  - CPU 0 idle ~1 % @ :994 — partial; the Jetson part is kexec and unlabelled.
  - #1263 lock-wait figures @ :1197-1316:
    - rq_lock waits of 1.03-6.70 ms
    - prelude waits of 1.3 % (kexec) and 4.5 % (UEFI); 109 incomplete in 6000
    - slowest 830 → 315 ms
    - steals-per-wake ratios
    - 20/20 assert-shares
    - Provenance partial: shas and capture files are on origin/gauntlet-5-hw-jetson, but no clocks are recorded and these are SWO_DIAG diagnostic kernels. Half of the runs are kexec, labelled.
  - CTR_EL0 0x9444c004 @ :1236 — partial.
  - Work stealing: QEMU 1.7x @ :1383, Pi 5 3.12x @ :1384, Jetson 20.9 ms @ :1385 — partial; the Jetson figure is kexec and unlabelled here.
- Contradictions where the code may be the wrong side:
  1. kernel/include/steal_deque.h:43 reads `STEAL_DEQUE_CAPACITY 32 /* must be power of 2 and >= MAX_TASKS */`, but `MAX_TASKS` is 64 (config.h:16). Either the comment or the constant is wrong. Candidate issue.
  2. If "wakes immediately" is the intended behaviour, then on default builds idle runs in WFI, which SEV does not wake, so wake-up waits up to 10 ms for the next tick. A targeted SGI is still not implemented (gic.c:759-766). Candidate issue.
  3. Stale code comments:
     - sched_heuristic.c:159-162 cites a nonexistent `sched_rebalance.c`.
     - "NC-memory" wording remains at CMakeLists.txt:152 and :383 and in vectors.S:528 after #1193.
- Verdict: **deferred (#1365 lock gauntlet)**; underneath that, **rewrite, L (>3 h)**. Move the #1263 measurement narrative to an evidence/archive doc.

---

##### docs/smp.md (719 lines, last touched 2026-11-16, e1441e8d One cache line per per-CPU lock and scheduler word; padded SPINLOCK_ARRAY elements; layout tests (#1263) (#1285))

(Audited by the helper agent. Auditor E spot-checked the STACK_SIZE and stride claim.)

- Purpose / audience: SMP design and implementation. Developer. Large parts are December 2025 design pseudocode that never matched the code.
- Stale or wrong claims:
  1. Paths that do not exist @ :451, :617-630, :670-679. All M:
     - `kernel/src/smp_boot.S` → arch/arm64/smp_boot.S
     - `kernel/src/spinlock.c` → header-only kernel/include/spinlock.h
     - `kernel/src/gic.c` → drivers/gic.c
     - `kernel/src/timer.c` → drivers/timer.c
     - `context.S:126-128` → arch/arm64/context.S
  2. "`context.S:126-128` restores DAIF early … before GP registers and SP are fully loaded" @ :451 → DAIF is restored last, just before `ret` (context.S:121-137, :186-189). M.
  3. `struct cpu_runqueue { spinlock_t lock; … }` @ :216-226 and "`sched.cpu[i].lock`" @ :648 → the struct has no lock; locks are `static SPINLOCK_ARRAY(rq_lock, MAX_CPUS)` (sched.c:100), padded to one cache line each (#1263). M (lock layout).
  4. 16 KB boot stack with `lsl #14` @ :278-298 → `STACK_SIZE 0x40000UL` (config.h:27) and `lsl #16` (smp_boot.S:290-293). M.
  5. `smp_init_cpu_map()` @ :162-174 → no such function; `init_cpu_map()` (smp.c:231-291) uses per-platform maps. M.
  6. `cpu_on(uint32_t cpu_id, …)` called through `hvc #0` @ :83-101, :263 → the function is `psci_cpu_on(uint64_t target_mpidr, …)` (smp.c:172), and the conduit is SMC on Pi 5 and Jetson (smp.c:93-104). L.
  7. "`smp_boot.S` performs the EL2→EL1 transition" @ :693 → secondaries stay at EL2 with VHE (smp_boot.S:7-12; ADR 0009:13). M.
  8. "PPI 27 for virtual timer" @ :336 → the timer is PPI 30 on QEMU (platform.h:59) and PPI 26 on Pi 5 and Jetson (platform.h:171, :840). M.
  9. GICv2-only description @ :322-333 → Jetson is GICv3 (gic.c:4-6). L.
  10. "`sleep_ms` … calls `yield()` in a loop" @ :443 and the sleep queue "deferred" @ :663 → `sleep_ms` blocks on the sleep queue (timer.c:254-257, task_sleep.c, #319). M.
  11. "393 tests, 0 failures" @ :634 and :719 → the figure dates from e712bb6c (2026-04-03). kernel/tests now has 3174 `RUN_TEST(` sites, and docs/performance.md:137 says 431. H.
  12. #216 is described as open @ :643 and :703 → it was closed on 2026-05-06. L.
  13. "QEMU works for trampoline-path CI" @ :484 → CMakeLists.txt:158-163 ignores `SECONDARY_PREEMPT` except on Pi 5 and Jetson. L.
  14. SEV row @ :523 → idle on default builds is WFI, which SEV does not wake (same as scheduler.md claim 11). M.
  15. Exclusives work "without any workaround" @ :695 → spinlocks are barrier-only before the MMU is up, until `spinlock_hw_enabled` is set (spinlock.h:136-158, vmm.c:2167). L.
  16. Footer "393 tests on Pi 5", "Updated: May 2026" @ :719. L.
- Missing topics: the `spinlock_hw_enabled` model; `SPINLOCK_ARRAY`/`SPINLOCK_AT`; x86-64 SMP (ap_trampoline.S, lapic.c); the Jetson NDIV sync at smp_init (smp.c:710, #1053); `SETWAY_INVAL`; the CPU supervisor; the PSCI-success fallback for the boot flag (smp.c:439-473); EL2/VHE (ADR 0009).
- Overlap with: scheduler.md; fact-sheets/smp.md and preemption.md; ADR 0007 and 0009; CLAUDE.md "Jetson SMP".
- Numbers stated:
  - 393 tests @ :634/:719 — provenance none; stale.
  - 5 integration tests and the "April 16, 2026" pass @ :636-659 — partial; predates #1193.
  - per_cpu 40 B @ :237 — complete.
  - 16 KB stack @ :280-298 — wrong.
  - SEV "a few hundred cycles" @ :573 — provenance none.
  - DAIF 0x80→0x0 on pi-5-2 @ :463 — partial.
  - No numbers come from the Jetson kexec boot.
- Contradictions where the code may be the wrong side:
  1. The smp_boot.S:282-293 comment says `STACK_SIZE` is 0x10000 and uses a stride of `(cpu_id+1) << 16`. In fact `STACK_SIZE` is 0x40000 (config.h:27, changed in d498ffa1, PR #643).
     - As a result, each secondary's SP is `cpu_stacks + (id+1)*64 KB`, not `&cpu_stacks[id][STACK_SIZE]`, which is what `cpu_data[cpu].stack_top` records (smp.c:221-223, :306).
     - Secondaries therefore get 64 KB boot stacks instead of 256 KB. Latent; candidate issue.
  2. SEV vs WFI wake-up, as in scheduler.md.
- Verdict: **deferred (#1365 lock gauntlet)**; underneath that, **rewrite, M-L (~3 h)**. Not an archive candidate, because it describes a live system.

---

#### Unverified suspicions

- work-stealing-bench.md:136-144: I did not check the steal-table columns one by one.
- scheduler.md:155-158: no shell code prints `slm_preempt_point_calls`, so the doc may describe intent only.
- I could not tell whether a retrain with eviction feature slots 11/12/17 populated ever happened (that would be in the sibling repo).
- Stale code comments (not docs):
  - kernel/sched/smp.c:149-151 ("all secondary-CPU idle paths use WFE")
  - kernel/include/platform.h:165 ("JETSON_HW_TICK=OFF (default)")
  - CMakeLists.txt:2780 and runtime/Cargo.toml:27 ("~1.3 MB" XGBoost; it is now ~140 KB)

---

#### Area summary

**Verdict counts (11 docs):** rewrite 7, merge 1, keep 1, deferred 2, archive 0.
- **Rewrite (7):**
  - eviction.md (M-L)
  - eviction-online-retraining.md (S; alternatively merge it into eviction.md)
  - eviction-xgboost-graduation.md (S-M)
  - fact-sheets/ai-eviction.md (S)
  - fact-sheets/ai-scheduler.md (S-M)
  - fact-sheets/smp.md (S)
  - work-stealing-bench.md (M)
- **Merge (1):** eviction-extended-features.md → eviction.md.
- **Keep (1):** fact-sheets/preemption.md.
- **Deferred to #1365 (2):** scheduler.md (underneath: rewrite, L) and smp.md (underneath: rewrite, M-L).
- **Partial-archive candidates:** eviction.md :775-891 (kexec GPU history) and the scheduler.md #1263 narrative.

**Five most harmful stale claims:**
1. fact-sheets/ai-eviction.md:9 lists the classical policies as "LRU, LFU, MRU, random, FIFO". The code has lru, lfu, arc and slm (registry.rs:118-128).
2. Two errors in the same fact sheet:
   - fact-sheets/ai-eviction.md:25 says GPU eviction inference is "not implemented". It is implemented on Jetson (#965, #1020, #1092).
   - :10/:20 imply the trained models are in the default build. They need `EVICTION_MODELS=ON` (Makefile:137); the default build uses 0.5 stubs.
3. eviction.md:371-378 and the graduation doc :279-281 say the <1 µs target is missed and XGBoost takes 4-22 µs. The shipping 16-tree model runs in about 270-300 ns (77ae4a68, 2b0b5124; #961 is closed). The latency tables measured a model that is no longer in the tree.
4. Several errors in fact-sheets/ai-scheduler.md:
   - :27 says Pi 5 and Jetson synthesize ticks "at yield (default)". Hardware-tick preemption is the default on both (Makefile:82-83, 106-109).
   - The baseline policy is called "round-robin"; the code calls it `heuristic`.
   - The QEMU and x86-64 action space is given as 24; it is 42 (ai_types.h:62-66).
5. smp.md:634/719 states "393 tests, 0 failures". The figure dates from 2026-04-03, and kernel/tests now has 3174 `RUN_TEST(` sites.
   - Close behind: the SEV "wakes immediately" claim in scheduler.md:1119 and smp.md:523. It is false on default builds, where idle is WFI.

**Numbers that no doc provides with complete provenance (gaps for the benchmark campaign):**
- **Eviction policy latency with the current model:** select_victim per policy with the 16-tree XGBoost and `EVICTION_MODELS=ON`, on Pi 5 and on Jetson UEFI-direct with the NDIV-pinned clock and a sha.
- **GPU eviction on Jetson UEFI-direct:** dispatch latency and GPU-served ratio on the cold channel with batch 64. All existing GPU eviction numbers are from the kexec boot.
- **Jetson GPU sched-MLP:** dispatch latency compared with the CPU `ai_mlp`. No such number exists anywhere.
- **AI scheduler per-decision CPU latency** (heuristic, ai_mlp, ai_ppo, ai_xgb with a staged cascade) with method and sha. The headline 41.9 µs / ~2 µs has no provenance, and the ~22 µs figure is an unmeasured estimate.
- **Scheduler XGBoost bit-equality after the #920 fix.** Only the pre-fix result (23/1000) is recorded.
- **Eviction quality:**
  - Current ML rows of the e2e fault % matrix, with a sha. Today they appear only in prose.
  - The prune/retrain NFR results (−21.5 %; 0.222 → 0.173). Today they exist only in commit messages.
- **Work-stealing speedup** (burst and `--sustain`):
  - Jetson UEFI-direct.
  - Pi 5 after #777, #1047, #1193 and #1263.
  - x86-64 has never been measured.
- **Cross-CPU wake-up latency** under default WFI idle.
- **DL-miss % harness:** a standalone-from-idle run with priority actions on (after #1069) and enough runs to rise above the noise floor. The only complete-provenance matrix is the Jetson UEFI-direct one (benchmarks.md:402-409), and it is still placement-only and noise-dominated.
- **Other:** current test counts per platform with a sha; current binary-size deltas for eviction and AI.

**Code-side issue candidates:**
- smp_boot.S secondary stack stride vs STACK_SIZE.
- steal_deque.h capacity 32 vs `MAX_TASKS` 64.
- SEV-only `smp_notify_cpu` vs WFI idle.

### Area F: networking/testing (in flight) and CLAUDE.md

Auditor F. Repo HEAD a0f8ef54 (2026-12-06). Read-only. Test counts below are
`grep -c 'RUN_TEST('` per file: an upper bound, because a few calls sit in
alternative `#if` branches. Read them as "the doc's figure is clearly out of
date", not as exact replacements.

---

##### docs/networking.md (1889 lines, last touched 2026-12-06, a0f8ef54 Test kernel: restore C8 state after the mock cold suite; network requirement (#1347) (#1379))
- Purpose / audience: the reference for the networking subsystem: lwIP config, `net_driver` contract, every NIC driver (virtio MMIO/PCI, MACB, RTL8168, CDC-ECM/xHCI), iperf3/bulk tools, the RJ45 benchmark against Linux, test tiers, SSH operator notes. Audience: developer + lab-operator + researcher (RJ45 numbers).
- Stale or wrong claims:
  1. "**Status:** Implemented on QEMU (ARM64 + x86-64); hardware platforms pending real NIC drivers." @ networking.md:5 → Pi 5 MACB, Jetson RTL8168 and Jetson CDC-ECM all ship: CMakeLists.txt:1059 (`macb.c` for RASPI5), :1063 (`eth_rtl8169.c` for Jetson), :1069 (`cdc_ecm.c`); the doc's own table @ networking.md:830-832. **H** (first line of the doc says hardware networking does not work).
  2. Architecture diagram lists only two drivers, "QEMU ARM64: virtio_net.c / x86-64: virtio_net_pci.c" @ networking.md:27-29 → same evidence as 1; it also omits the loopback netif (`LWIP_HAVE_LOOPIF` @ networking.md:58) and the two-netif model (eth0 + usb0). M.
  3. "Networking is gated behind the `ENABLE_NETWORKING` CMake option, which defaults `ON` on platforms that have a driver (QEMU_VIRT, X86_64) and `OFF` on the others" @ networking.md:1426-1428 → ON for QEMU_VIRT, X86_64, RASPI5 and JETSON_ORIN_NANO: CMakeLists.txt:441-443. The "to enable networking on a platform without a driver, add `-DENABLE_NETWORKING=ON`" advice @ :1438-1440 assumes the old default. M.
  4. `struct net_driver` shown with 7 members @ networking.md:333-341 (and the example @ :1555-1562) → the struct also has `iface`, `features` and `send_sg`: kernel/include/net_driver.h (struct body, the `uint8_t iface; uint32_t features; int (*send_sg)(...)` members). The text later in the same doc (:1011-1016, :1265-1271) uses those fields, so the reference listing contradicts the doc. M.
  5. Key-functions table: "`net_init()` | Initialize VirtIO driver and lwIP stack" @ networking.md:416 → `net_init` initialises whichever drivers are registered (RTL8168, MACB, CDC-ECM, virtio), per networking.md:1019-1024 and kernel/net/lwip_slm.c. L.
  6. Platform table: "Jetson Orin Nano | Implemented | USB CDC-ECM over retained Tegra XHCI root-hub handoff" @ networking.md:831 → the retained root-hub handoff was the kexec path, removed by ADR 0018. XUSB is now powered up from cold by SLM-OS: kernel/drivers/usb/xhci/xusb_t234_cold.c; issue #1084 CLOSED; CLAUDE.md:278. **H** (describes a removed Jetson path as current).
  7. "Phases 2-5 will add the CDC-ECM class driver, the XHCI host driver ..., the `net_driver` glue, and the reliability sweep" @ networking.md:1347-1349 → all shipped (kernel/usb/class/cdc_ecm.c, kernel/drivers/usb/xhci/*, #266 CLOSED). The next paragraph (:1351) already reports Phase 2 landed. L.
  8. "Tier 6 — XHCI ring primitives (... Phase 3A mothballed code kept for regression coverage ...)" @ networking.md:1710-1712 → the xHCI driver is the shipping Jetson usb0 path (CLAUDE.md:278, networking.md:1305-1309). L.
  9. xHCI source table lists "`xhci_tegra.{c,h}`" @ networking.md:1402 → only `kernel/drivers/usb/xhci/xhci_tegra.h` exists; no `xhci_tegra.c`. The table omits `xusb_t234_cold.c`, `xusb_t234_cold.h`, `xusb_t234_padctl.h`, `xhci.h`, `xhci_xfer_helpers.h` (ls kernel/drivers/usb/xhci/). M (the cold bring-up file is the most important one on the UEFI-direct path).
  10. Test counts: "test_usb_core.c — 42 unit tests" @ :1326 → 49 RUN_TEST; "test_cdc_ecm.c — 29 unit tests" @ :1361 → 37; "test_xhci_ring.c — 9" @ :1407 → 19; "test_xhci_tegra.c — 6" @ :1409 → 20; "test_xhci_device.c — 26" @ :1411 → 29; "test_xhci_xfer.c — 14" @ :1416 → 17 (grep -c RUN_TEST kernel/tests/<file>). The Tier 4-9 tables @ :1625-1791 are therefore incomplete as test inventories. L.
  11. "Network tests are in `kernel/tests/test_net.c`" with `test_net_require_dhcp_bound` / `test_net_require_loopback_tcp_round_trip` in the Tier 3 table @ networking.md:1572, :1622-1623 → those two tests are in kernel/tests/test_net_require.c:91 and :271 (suite `test_suite_net_require`). L.
  12. Port-forward example "host 2222 → guest 22 (for a future SSH server)" @ networking.md:817-819 → sshd ships (kernel/net/ssh/sshd.c; default port 2222, kernel/net/ssh/sshd.h:21). L.
  13. Future Work: "**Pi 5 NIC driver**: RP1 gigabit Ethernet driver", "**TCP server**: Accept incoming connections", "**HTTP client**: Download model updates" @ networking.md:1877-1880 → MACB driver exists (kernel/drivers/macb.c); telnetd/sshd/iperf3d/bulk all accept connections; HTTP client exists (`net_http_get_file`, kernel/include/net_http.h:45, CMakeLists.txt:1090). M.
  14. "Enabled with `make kernel NET_SSHD=ON`" @ :1806 is right, but "That's what makes the autostart default-on flip safe on Pi 5 / Jetson lab images" @ :1851-1853 implies Pi 5/Jetson images run sshd. `NET_SSHD` defaults OFF on every platform (CMakeLists.txt:531), so a default `make kernel PLATFORM=RASPI5|JETSON_ORIN_NANO` has no sshd and no `adduser`; the deploy skill says so (.claude/skills/deploy-and-test/SKILL.md:39). M.
  15. "Descriptor Ring Cache Maintenance ... validated on QEMU and on the currently shipped real hardware paths (Pi 5 MACB/GEM and Jetson USB CDC-ECM)" @ :718-720 → leaves out the Jetson RTL8168 path (eth0), which also does per-buffer DC CVAC/CIVAC (networking.md:957-958). L.
  16. Bulk tool path "`tools/bulk_xfer.py` no longer sets it" @ :1300 → no `tools/bulk_xfer.py` at the repo root; the tool is docs/evidence/nic-25/tools/bulk_xfer.py (cited correctly at :1217). L.
  17. "SSH ... Per-IP rate limiting is the open #199e gap" @ :1862 → #199 is CLOSED (gh issue view 199); no open tracking issue is named. L.
  18. Footer "*Last updated: 30 November 2026*" @ :1889 → file last changed 2026-12-06 (a0f8ef54, #1347 text at :58, :1604, :1622). L.
- Missing topics:
  - Loopback netif `lo` and the #1347 network requirement are in the lwIP table (:58) and the test table (:1622) but get no section. The requirement rules are in docs/testing.md:222-262.
  - `kernel/src/net_http.c` (HTTP client, test_net_http.c) has no section.
  - `kernel/drivers/usb/xhci/xusb_t234_cold.c` (XUSB cold power-up, pads from fuses, CNR wait; CLAUDE.md:278) is not described here at all; networking.md:1307-1308 only names #1084.
  - Telnet protocol (RFC 854 options, kernel/src/tcp_shell_server.c) is claimed in the fact sheet (fact-sheets/networking.md:19) but not described here.
- Overlap with: docs/ssh.md (the whole "SSH" section :1801-1871 duplicates ssh.md operator/crypto/file layout); docs/fact-sheets/networking.md ("Jetson RJ45 (#25)" table duplicates :881-893); docs/shell.md §Multi-Session Shell (telnetd); docs/design/admin-telemetry-suite.md §7.4 (telemetryd); docs/jetson-pcie-investigation.md (C8 bring-up); docs/net-dma-coherence.md; docs/testing.md "Network Requirement" (#1347).
- Numbers stated (provenance):
  - RJ45 vs Linux table @ :883-893 (jetson-nano-2, test-pc server, iperf3 3.16): SLM-OS iperf3 TCP DUT-RX 941.5 / DUT-TX 940.6 Mbit/s, 0 retr; UDP 950.0/950.0, 0 % loss; Linux TCP 941.4 / 931.5, UDP 950.0 / 926.0. Values match docs/evidence/nic-25/slmos/c3/bundle.json and linux-reference/bundle.json (checked: `value` 941.5/940.6 and 941.4/931.5; 60 samples each). Provenance: **complete** for SLM-OS via docs/evidence/nic-25/slmos/c3/tuning-log.md:77-82 (iteration 3, 2026-11-30, tree f158059f + C3 r3, image sha256 404ae3ee..., persistent UEFI-direct boot); CPU clock 1728 MHz stated in the same log for iteration 5 (:184) and in docs/evidence/usb0-1318/README.md:38, but not for iteration 3 itself (**partial: missing clocks/EMC for iteration 3**). Linux side: L4T 36.4.7 + r8168 (docs/evidence/nic-25/README.md:11); nvpmodel/clock not recorded → partial. Measured on UEFI-direct, so not invalidated by ADR 0018. Note: DUT-RX 941.5 vs 941.4 is a tie (per-second sample means 941.40 vs 941.63, Linux slightly higher), so "at or above" holds only within noise for that direction.
  - 1 GiB to/from DUT: SLM-OS 9.139/9.185 s (iteration 3), 9.140-9.147 / 9.142-9.143 s (bulk_fix, image c147e1a1 = clean build of a47d65ec, tuning-log.md:250-257); Linux 9.127 s (bundle.json, old tool) and 9.320 s median of 10 (fixed tool), from-DUT 9.172 / 9.143 s @ :889. Provenance: complete for SLM-OS bulk_fix; Linux partial (boot/clock not recorded). The "about 0.2 % behind" claim: 9.140-9.147 vs 9.127 is 0.14-0.22 %, consistent.
  - Power-on to first ping median 47.25 s vs 61.05 s @ :884 (c4/bundle.json value 47.245, samples 46.70-48.86; Linux 61.05). Partial (no image sha in the bundle; see c4 README).
  - ping -c 1000 p50/p99/max 0.212/0.230/0.266 ms vs 0.530/0.543/0.591 ms @ :890; DHCP DISCOVER→ACK 0.032 vs 0.036 s @ :891; link flap 5.58-5.98 s (pre-fix) vs 0.85 s @ :893. Complete for iteration 3 (as above); link flap is pre-fix and explicitly "re-test pending".
  - CPU: SLM-OS remote_total 77.7 % / 30.8 %, Linux 21.6 % / 3.1 % @ :897-899; "whole-system Linux figure is scheduled for the final run" → no evidence that run happened (gap).
  - RTL8168 SG TX 713 Mbit/s @ 95 % CPU vs copy 940.6 @ 27.6 % @ :931-933 (#1302 OPEN). Partial (board only; no sha in text).
  - PHY ROM vs RAM A/B: link-up 3637 ms, ping p50 0.206 vs 0.216 ms, first TX 42 vs 46 ms @ :912-914 (evidence file cited). Partial.
  - `rtl linkflap` first TX 2-10 ms / 2-61 ms @ :989-991. Partial (evidence file, no sha in text).
  - usb0 grace (#1318): host→board 88.9 → 313.9 Mbit/s, board→host 3.6 → 326.9, eth0 941/940, idle CPU 0 29 % / 31 % @ :1109-1113. **Complete** (docs/evidence/usb0-1318/README.md: 2026-12-03, jetson-nano-2, image f75c6cc6, slmos.bin b74a62e9..., 1728 MHz).
  - "CPU 0 at 1728 MHz (UEFI) vs 1344 MHz (kexec)" @ :1115 → consistent with kernel/src/shell_sys.c:302 comment and usb0-1318 README:38.
  - Bulk receive CPU 0 "about 85% to about 70%" @ :1284-1285. Partial (no sha; tuning-log iteration 5 says 70-72.5 %).
  - Pi 5 MACB: "rtt min/avg/max = 2/2/3 ms" (pi-5-1, 2026-04-17) @ :644-651; "10/10 ICMP echo replies at 3-15 ms RTT" @ :680-681. Partial (board + date, no sha). **Predates** the Pi 5 EL2/VHE pivot (#683, May 2026), the #1193 NC removal and hardware preemption (#777). No Pi 5 throughput number exists anywhere. testing.md:250-251 reports pi-5-1 has had no PHY link since at least 2026-12-06, so no current Pi 5 network figure can be checked.
  - Jetson usb0 "ping to the gateway round-trips in ~2 ms" @ :1386: April 2026 validation on the kexec path → **predates ADR 0018**; no UEFI-direct ping figure for usb0 in this doc.
  - iperf3 timeline notes (9 of 12 / 8 of 12 / 10 of 12 runs; 9 / 24 / 73 packets) @ :1189-1206: methodology notes, local QEMU, partial.
- Contradictions where the code may be the wrong side: none in this file beyond the SSH-default question (see docs/fact-sheets/networking.md below).
- Verdict: **deferred (networking follow-up)**. When it is picked up: rewrite the top (status, diagram, driver table, ENABLE_NETWORKING default, Jetson usb0 description, Future Work), move the per-test tier tables out (they have drifted), and drop the SSH section in favour of a pointer to ssh.md. Size **M** (2-3 h); the RJ45 and iperf3/bulk sections are current and can stay as they are.

##### docs/ssh.md (213 lines, last touched 2026-12-06, e0053987 sshd/passwd verbs print to the invoking session (#1355) (#1381))
- Purpose / audience: SSH daemon design: code layout, connection lifecycle, bootstrap gate, build flags, test surface, hardware validation, non-goals. Audience: developer (+ lab-operator for the hardware validation section).
- Stale or wrong claims:
  1. "**Status:** shipped (May 2026). Software-side and hardware-side validation complete on `jetson-nano-1` and `pi-5-2`." @ ssh.md:9-10 → the Jetson validation was on the kexec boot (the doc says so itself @ :184, "The persistence seen on Jetson earlier was on the former kexec boot"). On the current UEFI-direct path the only recorded Jetson check is the host-key regeneration on jetson-nano-2 (2026-12-04, :180-183). The scripted smoke `scripts/tests/jetson-uefi-net-smoke.sh` (#1312 CLOSED) covers SSH on UEFI-direct but is not mentioned. M.
  2. "Per-session identity plumbing — `whoami` currently reports `ssh` rather than the authenticated user" @ ssh.md:196-199 → true for SSH, but code prints "ssh" for **every** non-console session, telnet included: kernel/net/ssh/passwd_shell.c:104-108 (`s->id == 0` → "console", else "ssh"). L (see contradictions).
  3. Footer "*Last updated: 2026-05-25.*" @ :213 → content edited 2026-12-04/06 (:142, :150-152, :160-164, :178-184). L.
- Missing topics: the default build has no SSH (`NET_SSHD` OFF everywhere, CMakeLists.txt:531). The flag table @ :133 says `OFF` but never states the consequence: on Pi 5/Jetson the `NET_SSHD_AUTOSTART=ON` default is a no-op unless `NET_SSHD=ON` is also passed. The Jetson UEFI-direct net smoke (scripts/tests/jetson-uefi-net-smoke.sh, `--net-smoke`) is the current automated SSH hardware check and goes unmentioned.
- Overlap with: docs/networking.md §SSH (:1801-1871, near-duplicate operator workflow, crypto table, file layout); docs/fact-sheets/networking.md "SSH daemon" (:95-122); docs/security.md §SSH (:146); docs/fact-sheets/testing.md "SSH-feature test layout".
- Numbers stated: suite sizes 9/11/6/10/11/15 = 62 cases @ :141-146: **verified** against RUN_TEST counts (test_rng 9, test_sshd 11, test_host_key 6, test_passwd 10, test_wolf_heap 11, test_sshd_autostart 15). "~4 min", 400 s timeout @ :149-150: Makefile:1524 (`TEST_TIMEOUT := $(if $(filter ON,$(NET_SSHD)),400,120)`) confirms 400 s; the 4 min figure has no provenance. Pre-auth timeout 60 s @ :90 = kernel/net/ssh/sshd.c:75. 8 KB RX ring @ :61 = sshd.c:68. 48 MB heap @ :40 = kernel/net/ssh/wolf_heap.c:56. #1375 (two shell-session failures under NET_SSHD=ON) is OPEN, so :151-152 is current. No latency/KEX-time numbers anywhere (gap).
- Contradictions where the CODE may be the wrong side:
  - `whoami` in a telnet session prints "ssh" (passwd_shell.c:107). The function comment (:89-99) says the intent is "SSH user, or console on the UART". A telnet session is neither, so the code mislabels it. Candidate small issue (sub:net, P3).
  - Jetson host key not persistent on UEFI-direct (:180-184, `/mnt/files` RAM-backed). That breaks the "Server-identity pinning (Ed25519 host key, persisted across reboots)" promise @ :23-25 on Jetson. The doc records it honestly as a limitation, but the fact sheet still marks it ✅ (below). Candidate issue: persistent host key on Jetson UEFI-direct (e.g. on the ESP, or derived from a stable secret).
- Verdict: **deferred (networking follow-up)**. Mostly accurate; needs a status line that separates kexec-era from UEFI-direct validation, the NET_SSHD-default note, and the whoami nuance. Size **S**.

##### docs/testing.md (1545 lines, last touched 2026-12-06, a0f8ef54 Test kernel: restore C8 state after the mock cold suite; network requirement (#1347) (#1379))
- Purpose / audience: test framework, the `make test` flow, hardware known-failure lists, test filter/repeat, fault-dump serialisation, PMM verification, then per-suite test tables and a "testing progression plan". Audience: developer.
- Stale or wrong claims:
  1. "The prior GitHub Actions workflow was retired; the workflow YAMLs were removed from the tree (there is no `.github/workflows/` directory)" @ testing.md:1450 → `.github/workflows/build-matrix.yml` exists (added 2026-11-14, a14e2341, PR #1251 MERGED): a report-only build matrix on PRs to main, nightly and by hand (build-matrix.yml:1-20). **H** (states CI does not exist).
  2. "This document describes ... planned progression toward full CI/CD integration" @ :3, and the Phase 3 "Test Runner Script ... Trigger: when test configuration becomes complex ... Support test filtering" @ :1438-1443 → test filtering/repeat now exists in-kernel (`TEST_FILTER`/`TEST_REPEAT`/`slmos.test=`/`ktest`, the doc's own :321-399; kernel/tests/test_harness.c:620-638), as does hardware result classification (scripts/hw-suite/classify.sh). M.
  3. "**Decision**: All automated tests run in QEMU, not on real hardware." / "Real hardware testing should be added in Phase 4." @ :1474, :1481 → the test kernel runs on Pi 5 and Jetson with per-platform known-failure lists (scripts/hw-suite/known-failures-jetson.txt, known-failures-pi5-1109.txt; the doc's own :203-220); Makefile targets `test-jetson-uefi-loop` (:1724), `test-jetson-uefi-net-smoke` (:1709), `x86-hw-validate` (:853). M.
  4. "Semihosting ... On real hardware (Jetson), the HLT instruction would cause a fault" @ :1510 → right in substance (CMakeLists.txt:394-396 enables it for QEMU_VIRT only), but the section also says "Test kernel always exits via ARM semihosting" @ :1486, which is false for x86-64 (`isa-debug-exit`, CLAUDE.md "Build Commands") and for hardware boards. L.
  5. "Validates cooperative-preemption infrastructure on platforms where the hardware timer IRQ doesn't deliver to the kernel (Pi 5, Jetson ...)" @ :695-697 → hardware timer preemption is the default on both: CMakeLists.txt:370-381 (`_default_coop OFF` on RASPI5, and on Jetson with JETSON_HW_TICK+SECONDARY_PREEMPT), Makefile:83 (`JETSON_HW_TICK ?= ON`), :97 (`SECONDARY_PREEMPT ?= ON`). **H** (misstates the preemption model).
  6. Per-suite counts: VMM "10 tests total" @ :544 → 40 RUN_TEST in kernel/tests/test_vmm.c; Scheduler "29 tests total" @ :613 → 216; Cooperative-preemption "5 tests total" @ :698 → 7; IPC "17 tests total" @ :774 → 28; GPU "22 tests total" @ :845 → 44; LittleFS "26 tests total" @ :1023 → 34; Shell "238 tests total" @ :1095 → 246; Integration "5 tests total" @ :1289 → 16. The tables under each heading list only a fraction of the tests. M (the whole "Current Test Suites" section, :540-1371, is an inventory that no longer matches the code).
  7. GPU suite intro: "Since QEMU has no GPU hardware, these tests verify the stub driver implementation" @ :845 and `test_gpu_get_info_valid` "returns valid driver info (stub driver)" @ :852 → on Jetson the real GA10B driver is up after a UEFI-direct boot, and three of these tests are known Jetson failures because they still expect the stub (#1270 OPEN; known-failures-jetson.txt lines `test_gpu_get_info_valid`, `test_gpu_jetson_uses_stub_driver`, `gpu: capabilities detect valid`). M.
  8. "`make shell` ... `slm> help`" @ :170-175 → the prompt is `slmos> ` (kernel/include/shell.h:17). L.
  9. Model-memory test names "weight_alloc_returns_valid_pointer" etc. @ :831-839 lack the `test_` prefix the code uses; 9 listed vs 10 RUN_TEST in test_model_mem.c. L.
  10. "Creating New Test Suites (C) ... Call from the subsystem's init function or main ... Print `[INFO] <name> tests passed`" @ :1395-1401, and "Adding Tests to Existing Suites: follow the pattern in `vmm_run_tests()`" @ :1379 → that is the pre-Unity inline style. New suites go through Unity + test_harness (the doc's own :46-81). The inline `vmm_run_tests`/`spinlock_run_tests`/`smp_run_tests` still exist (kernel/mm/vmm.c:1238, kernel/sched/smp.c:481, :581), but recommending them for new work contradicts :46-81. M.
  11. "Ensure test suite prints `[INFO] <name> tests passed`" under Troubleshooting @ :1534 → same legacy convention. L.
  12. "Pi 5 intermittent ... #216" style references: :1306 "Harness-driven dormancy recovery (#216 Tier 3, Pi 5 only)". #216 is CLOSED; text still reads as a live flake mechanism. L (mechanism code still exists; only the framing is stale).
  13. "A yield that finds nothing to run cost 2.3 us on Pi 5 with the NC axis and 0.07 to 0.13 us without it (#1193)" @ :87-89: historically accurate (NC axis removed, 98e17440). Fine, listed for provenance only.
  14. Footer "*Created: December 2025* / *Last updated: December 2025*" @ :1544-1545 → file changed 2026-12-06. L.
- Missing topics: the GitHub build-matrix workflow (`scripts/ci/build_matrix.py`, `scripts/ci/build_cell.sh`); the `/ci` command is described (:1447-1448) but the hardware-loop targets (`test-jetson-uefi-loop`, `test-jetson-uefi-deploy`, `test-jetson-uefi-net-smoke`, `test-slm-xload`, `test-qemu-uefi`) get no section; host-side test targets (`test-vbios`, `test-falcon`, `test-nvfw`, `test-bringup`, `test-ga10b-bringup`, Makefile:1063-1138) are only in the fact sheet; the many `check-*` static gates that `make test` depends on (Makefile:1784) are not listed; the rule that all test kernels need `make oplib-shaders` on Jetson is at :295-297 but not tied to the build section.
- Overlap with: docs/fact-sheets/testing.md (matrix); docs/networking.md "Testing" tiers (:1570-1797, overlaps "Network Requirement" :222-262); CLAUDE.md "Build System" (QEMU safeguards); docs/smp.md/docs/scheduler.md (spinlock/SMP inline tests, scheduler tests, owned by #1365 lock work).
- Numbers stated: known-failure counts "16 (17 in the window)" Jetson, "3" Pi 5 @ :212-213 → **verified** against scripts/hw-suite (17 non-`check:` entries incl. `test_slm_uptime_us`; Pi 5 3 + 1 check). "six are the network tests #1383-#1388" verified (all six OPEN). 20 s DHCP bound, 10 s link wait, ~3 s Jetson carrier @ :229, :255-256 (no provenance; code constants). "36 to 72 minutes", "71.6-minute cycle" @ :273-275 (derived from LUA_32BITS; #1124 OPEN). 284,000-byte program fixture @ :288 (#1327 CLOSED; no provenance beyond the printed line). 104-132 lone pages in five captures @ :940 (kexec-era, historical, labelled as such). Fault-dump 50 ms / 5 s / 20 ms / 10^6 polls @ :422-448 (code constants). Scheduler benchmark thresholds "Excellent < 10µs, Good < 50µs" @ :691. No figure for total test count, `make test` wall time, or per-platform pass counts with an image sha (gap).
- Contradictions where the code may be the wrong side: none found. The GPU-suite expectations on Jetson (#1270) and `test_net_*` hardware failures (#1383-#1388) are tracked as code/test bugs already.
- Verdict: **deferred (networking follow-up)**. The top half (:1-537: framework, known failures, network requirement, filter, fault dumps, PMM checks) is current. The bottom half (per-suite tables :540-1371, progression plan :1421-1450, design decisions :1454-1510) is stale and should be replaced with a short pointer to `test_harness_run_all()` plus the CI/hardware-loop facts. Size **M**.

##### docs/testing/test-pc-linux-vfio-setup.md (304 lines, last touched 2026-11-02, ef27c946 docs: defer lab configuration to labctl; x86 deploy guide for the SD-card test-pc setup (#1083))
- Purpose / audience: one-time Ubuntu 24.04 + VFIO setup on test-pc so the GSP userspace harness can drive the RTX 3050. Audience: lab-operator / researcher (x86 GPU, #185).
- Stale or wrong claims:
  1. Second person throughout ("depends on your preference" @ :46-47, "you need a GUI" @ :48, "You should see" @ :205, "If you want to headless-drive" @ :212): breaks the project rule (CLAUDE.md "Avoid Second Person"). L.
  2. "**Automation:** Sections §2, §4, and §6 are packaged as test-pc-vfio-postinstall.sh" @ :17-21 → the script also does §1 (apt install + libnvidia-compute-535; test-pc-vfio-postinstall.sh:6, :25-31). §1 says "Keep the `libnvidia-compute-535` package that already ships" @ :60-61, while the script installs it from multiverse (:25-31). L.
  3. §8 "labctl sdwire host test-pc" / "labctl sdwire dut test-pc" @ :266-268: CLI spellings. The project rule is that agents use the labctl MCP server only (CLAUDE.md "Build-Deploy-Test Workflow"; memory note "labctl: MCP server only"). For a human-facing guide this is not wrong, but the commands were not checked against the current labctl CLI (unverified). L.
- Missing topics: none essential. The canonical test-pc deploy guide is docs/deploy/x86-64-ssd.md (consistent with this doc: SD card for SLM-OS, external SSD for Ubuntu, docs/deploy/x86-64-ssd.md:3-8, :164).
- Overlap with: docs/deploy/x86-64-ssd.md ("Recover to Ubuntu", VFIO note :164-178); docs/nvidia-gsp.md; docs/x86-64-gpu-inference-status.md.
- Numbers stated: BAR0 16 MB / BAR1 256 MB, firmware sizes and version 535.113.01 @ :243-251 (sample output, no date/sha): partial.
- Unverified suspicion (not listed as stale): the board is given as "Gigabyte H610M S2H V2 + i7-6700" @ :8, the same pairing as docs/lab-operations.md:61, docs/nvidia-gsp.md:40 and docs/x86-64-gpu-inference-status.md:67. An H610 board is LGA1700 (12th gen and later), while an i7-6700 is LGA1151 Skylake, so the CPU name is probably wrong across all these docs. The kernel side (CPUID 0x15 behaviour, x86-64-gpu-inference-status.md:740) may hold the real model. Worth a one-line check on test-pc (`/proc/cpuinfo`); not confirmed here.
- Contradictions where the code may be the wrong side: none.
- Verdict: **deferred (networking follow-up)**. Keep as a lab-operator guide (it is still the linked VFIO reference from docs/deploy/x86-64-ssd.md:164, :178); fix second person and the §1/script mismatch. Size **S**.

##### docs/testing/test-pc-vfio-postinstall.sh (71 lines, last touched 2026-04-14, 686a1e6a test-pc VFIO setup: post-install script + 3050 6GB audio-ID note)
- Purpose / audience: root script applying the VFIO guide on a fresh Ubuntu install. Audience: lab-operator.
- Stale or wrong claims: none found. The PCI IDs (10de:2584, 228e, 2291) match the guide (:98-111, :154). The script hard-codes `GRUB_CMDLINE_LINUX_DEFAULT` (:57), overwriting any existing value: a behaviour note, not a staleness.
- Missing topics: none.
- Overlap with: docs/testing/test-pc-linux-vfio-setup.md §1, §2, §4, §6.
- Numbers stated: none.
- Contradictions: none.
- Verdict: **deferred (networking follow-up)**. Keep beside the guide (it is not documentation, just a script stored under docs/). Consider moving it to scripts/ when the networking follow-up touches this folder. Size **S**.

##### docs/testing/x86-gpu-sec2-unlock-trace-2026-04-17.md (262 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3: Jetson boots UEFI-direct only (ADR 0018, #1252) (#1360))
- Purpose / audience: dated investigation log: mmiotrace + bpftrace showing nouveau's SEC2 unlock on GA107 is firmware-mediated; recommends kexec inheritance. Audience: historical / researcher (#185).
- Stale or wrong claims:
  1. §5.2 / §6 step 2: "SLM-OS still has two GA10x-specific Booter Load bugs ... `falcon_pio_upload_imem` doesn't write IMEMT per 256-byte block" @ :209-219, :237-240 (and §4.4 @ :151-160) → fixed: kernel/gpu/nvidia/falcon.c:366-396 re-arms IMEMT at every 256-byte boundary; fixed 2026-04-18 with PR #287 (docs/x86-64-gpu-inference-status.md:851-852 "Two pre-existing bugs surfaced and were fixed ... falcon IMEMT"); regression tests named in kernel/CLAUDE.md:553-558. M.
  2. §6 step 1 "Implement Linux→SLM-OS kexec handoff on test-pc" @ :231-235 → implemented: `make kernel-kexec` / `kexec-deploy` / `kexec-verify` (Makefile:662, :838, :728); outcome in docs/x86-64-gpu-inference-status.md §4.2.k-§4.2.l (:527, :845-852). Now a lab-only research harness until #185 (CLAUDE.md "x86-64 kexec paths", ADR 0018). M.
  3. Duplicate section number "### 4.4" @ :138 and :181. L.
  4. §7 Artifacts lists `nouveau-mmio.trace`, `nouveau-mmio-v3.trace`, `sec2-probe-acr.log` @ :257, :260 → not in scripts/x86-gpu-trace/ (ls: bpftrace-acr.out, capture*.sh, kprobe_acr.sh, nouveau-dmesg-acr.txt, README.md, sec2_peek.c, sec2-post/pre-nouveau*.txt). `capture_v2.sh` exists but is not listed. L.
- Missing topics: a result/status header pointing to x86-64-gpu-inference-status.md §4.2.k-l and #185 (OPEN) for what happened next.
- Overlap with: docs/x86-64-gpu-inference-status.md §4.2.k (cites this file at :532, :759); kernel/CLAUDE.md "x86-64 GA10x" sections (:528-674); memory note x86_gpu_sec2_unlock.
- Numbers stated: CPUCTL timeline (ns timestamps), 142k / 756k / 4.3M events, nouveau init < 700 ms, unlock ~3.44 s @ :30-85, :171: complete for an investigation log (date, kernel 6.17.0-20, board, card).
- Contradictions: none.
- Verdict: **deferred (networking follow-up)**. On its merits it should be **archived** (historical): it is a dated dead-end log whose recommendations were carried out or superseded. It is not documentation of a working system. Before archiving, add a two-line "Outcome" header pointing to x86-64-gpu-inference-status.md. Size **S**.

##### docs/fact-sheets/networking.md (133 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (ADR 0018, #1252) (#1360))
- Purpose / audience: at-a-glance networking matrix per platform, RJ45 summary, telemetryd, sshd. Audience: new-reader + developer.
- Stale or wrong claims:
  1. Matrix row "SSH daemon (port 2222, `sshd`) ... ✅ (autostart ON)" for Pi 5 and Jetson @ :25, and "**Demo defaults.** Lab images for Pi 5 and Jetson Orin Nano ship with `NET_SSHD_AUTOSTART=ON`" @ :120 → `NET_SSHD` is OFF by default on every platform (CMakeLists.txt:531); autostart only applies when `NET_SSHD=ON` (CMakeLists.txt:558). The default Pi 5/Jetson image has no sshd and no `adduser` (.claude/skills/deploy-and-test/SKILL.md:39, :166). **H** (a reader following the fact sheet will try `ssh -p 2222` against a default image).
  2. "Persisted Ed25519 host key at `/mnt/files/etc/ssh/host_ed25519_key` | ✅" for Jetson @ :28 → on UEFI-direct Jetson `/mnt/files` is RAM-backed and the key changes every boot: docs/ssh.md:178-184 (2026-12-04, jetson-nano-2, sha 6ccbc328). M.
  3. x86-64 HW column: ✅ for DHCP, ping, telnet, SSH, etc. @ :14-30, while the same table says the x86-64 HW wire interface is "virtio-pci (QEMU); Realtek RTL8168 (#243) planned for HW" @ :9 and the driver is "same as QEMU x86-64 for now" @ :10 → no native NIC driver on test-pc (#243 OPEN), so every ✅ in the x86-64 HW column is unsupported by evidence. M.
  4. SSH ✅ on x86-64 @ :25 vs docs/fact-sheets/testing.md:10 "n/a (no SSH on x86 today)" → the two fact sheets contradict each other. Code: NET_SSHD is not platform-gated (CMakeLists.txt:531-534) and x86 has an RNG backend (kernel/arch/x86_64/rng.c), so it builds; whether it was ever run on x86-64 is not recorded. L.
  5. Pi 5 "ping | ✅ 2-4 ms RTT" @ :15 and #247 "Functional at 2-4 ms RTT" @ :38 → measured April 2026 (networking.md:644-651), before EL2/VHE and #1193. pi-5-1 currently gets no PHY link (testing.md:250-251), so the Pi 5 ✅ column is not currently checkable. M (status, not necessarily wrong).
  6. "#243 ... Not blocking the capstone narrative" @ :37 → the Capstone milestone is closed (CLAUDE.md "Issue Tracking"); also the Jetson RTL8168 chip core (`eth_rtl8169_hw.c`, PCI 10EC:8168) now exists and is the obvious starting point for #243. Not mentioned. L.
  7. "`bulk ... DUT side of `tools/bulk_xfer.py`" @ :83 → path is docs/evidence/nic-25/tools/bulk_xfer.py; no tools/bulk_xfer.py exists. L.
  8. "Open follow-ups: ... the final integrated Linux/SLM-OS run" @ :34 → no issue number; can't tell whether it is still planned (same for the "whole-system Linux CPU figure" in networking.md:899-900). L.
- Missing topics: loopback netif and the #1347 suite network requirement; Jetson usb0 throughput after #1318 (313.9 / 326.9 Mbit/s, complete provenance in docs/evidence/usb0-1318) is not in the matrix; the scripted Jetson net smoke (`--net-smoke`).
- Overlap with: docs/networking.md (the "Jetson RJ45 (#25)" table @ :48-69 duplicates networking.md:881-893 nearly verbatim); docs/ssh.md (SSH table + bootstrap gate).
- Numbers stated: RJ45 table @ :53-63: same figures as networking.md (verified against bundles; provenance as above: complete for SLM-OS iteration 3 via tuning-log, partial for Linux). "Warm reboots linked 10/10 (41.51 s median)" @ :55 → c4/bundle.json `warm_reboot_to_ping_s` 41.51, `warm_reboot_link_ok` 10/10 (partial: no sha in the bundle). "GIC SPI 357" @ :52 → kernel/drivers/pcie/pcie_tegra194.h:323. Guard code -39 = `TEGRA_PCIE_ERR_NO_LINK` (pcie_tegra194.h:66). Pi 5 2-4 ms (partial, predates EL2/VHE). 48 MB / 32 MB scrypt heap @ :105 (wolf_heap.c:56).
- Contradictions where the CODE may be the wrong side:
  - SSH on Pi 5 / Jetson lab images: the fact sheet (:25, :120) and networking.md:1851-1853 describe sshd as part of the lab images, but the code builds it only with `NET_SSHD=ON`. Either the docs are wrong or `NET_SSHD` should default ON for RASPI5/JETSON (as `NET_TELNETD_AUTOSTART` does, CMakeLists.txt:487-491). This becomes an issue: decide the default.
  - Persistent SSH host key on Jetson (above): a platform gap, not a doc typo. Issue candidate.
- Verdict: **deferred (networking follow-up)**. Fix the SSH rows, the x86-64 HW column and the Jetson host-key cell; replace the duplicated RJ45 table with the headline row plus a pointer. Size **S**.

##### docs/fact-sheets/testing.md (63 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (ADR 0018, #1252) (#1360))
- Purpose / audience: at-a-glance test/CI matrix. Audience: new-reader + developer.
- Stale or wrong claims:
  1. "CI pipeline | `/ci` slash command (manual, local)" for all platforms @ :20 → GitHub Actions `build-matrix.yml` builds every PLATFORM × option on PRs to main and nightly (.github/workflows/build-matrix.yml:1-20, a14e2341, #1251). **H**.
  2. "`make test NET_SSHD=ON` ... ✅ (59 SSH-suite cases)" @ :10, "`test_sshd` | 8" @ :43, "All 59 cases pass" @ :49 → 62 cases (test_sshd has 11 RUN_TEST; docs/ssh.md:142, :150), and not all pass: two shell-session tests fail under NET_SSHD=ON (#1375 OPEN, docs/ssh.md:150-152). M.
  3. "Unit + integration tests | 600+ total | Subset run on hardware" @ :12 → ~3,170 RUN_TEST calls across 124 test files (`cat kernel/tests/*.c | grep -c 'RUN_TEST('`), and the full test kernel runs on Pi 5 and Jetson with known-failure lists (scripts/hw-suite/*, testing.md:203-220), not a subset. M.
  4. "Test harness | ARM semihosting (limited on real HW)" for Pi 5 @ :14 → semihosting is compiled for QEMU_VIRT only (CMakeLists.txt:394-396); Pi 5 hardware results are read from serial (classify.sh). M.
  5. "Hardware test target | Jetson: Ad-hoc `labctl boot_test`" @ :18 and "there's no `make hw-test-jetson` shortcut like there is for x86-64" @ :27 → Makefile has `test-jetson-uefi-loop` (:1724), `test-jetson-uefi-deploy` (:1701), `test-jetson-uefi-net-smoke` (:1709). M.
  6. "**Full SMP preemption integration test** — ... cannot run under cooperative preemption on Pi 5 / Jetson" @ :32 → hardware preemption is the default on both (CMakeLists.txt:370-381; Makefile:83, :97). **H** (misstates the preemption model).
  7. "**`test_lua.c` cascade-on-failure** ... Tracked: #374" @ :31 → #374 is CLOSED ("Unity tearDown: close lua_State after test failure to prevent heap-exhaustion cascade"), so the limitation is presented as open while its fix landed. M.
  8. "Flaky-test tracking | Per-issue (#200 ...) | #216 — secondary dormancy" @ :22 and the Pi 5 flake bullet "tied to #216" @ :30 → #200 and #216 are both CLOSED. L.
  9. "Pre-commit hook | `.pre-commit-config.yaml` if present" @ :21 → no such file exists. L.
  10. "End-to-end hardware validation ... performed manually on `jetson-nano-1` and `pi-5-2` ...; no automated `make hw-test-ssh` shortcut yet" @ :51 → the Jetson validation was on the removed kexec path; the scripted UEFI-direct check is `scripts/tests/jetson-uefi-net-smoke.sh` (SSH step, :16-18 of the script; `make test-jetson-uefi-net-smoke`). M.
  11. "`docs/testing/` (HW validation logs, live)" @ :60 → docs/testing/ holds a VFIO setup guide, its script, and a dated SEC2 trace; no HW validation logs. L.
  12. Footer "*Last updated: 4 November 2026*" @ :63 → touched 2026-12-04. L.
- Missing topics: the build-matrix workflow; the hardware known-failure lists and classify.sh; test filter/repeat (`TEST_FILTER`, `ktest`); `make test-qemu-uefi`; the #1347 network requirement.
- Overlap with: docs/testing.md (whole sheet); docs/ssh.md test table.
- Numbers stated: "600+", "120+ (x86-64)", "59", "~4 min": none has provenance; 600+ and 59 are wrong (above).
- Contradictions: none on the code side.
- Verdict: **deferred (networking follow-up)**. Needs a near-complete refresh of the matrix rows (CI, hardware harness, preemption, counts). Size **S**.

##### CLAUDE.md (481 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (ADR 0018, #1252) (#1360))
- Purpose / audience: project instructions for Claude sessions (build, lab, Jetson facts, issue rules). Audience: developer (agent-facing).
- Reference checks performed: every `make <target>` cited in the three CLAUDE.md files exists in the Makefile (check-braces, check-c8-guard, check-cam-i2c-cold-order, check-emc-rate-path, check-imx219-session, check-jetson-entry-order, check-pcie-c8-cold-order, debug, kernel, kernel-bzimage, kernel-clean, kernel-kexec, kernel-test-clean, kexec-deploy, kexec-verify, run, runtime, runtime-clean, test, test-jetson-uefi-layout, test-qemu-uefi). Every backticked repo path exists (one exception in kernel/CLAUDE.md, below). Every backticked `name()` function and snake_case identifier was found in kernel/, runtime/, scripts/ or host-tools/ (`test_v7_trailing_semaphore_is_drained` is in host-tools/gsp-harness/test_ga10b_bringup.c:2895). Shell commands cited (`cpu`, `clocks`, `camstate`, `thermal`, `nvgpu`, `slm outcheck`, `csidiag`, `imx219`, `timdiag`) are registered (kernel/src/shell.c, kernel/src/slm_shell.c:2158). Constants spot-checked: cpufreq base 0x0E000000+0x2000 (kernel/include/platform.h:185, tegra_cpufreq.h:37-38), NC block 0xBDE00000 (kernel/mm/pmm.c:1663), `SETWAY_INVAL` option (CMakeLists.txt:173, kernel/sched/smp.c:653), AI_SCHED defaults (Makefile:23-26), QEMU guard (Makefile:1538), models 780 ms (docs/adr/0002-uefi-model-delivery.md:58). Issues cited were checked with `gh`: all closed/open states match how CLAUDE.md uses them.
- Stale or wrong claims:
  1. "iperf3 (`iperf3 -s`) TCP/UDP at or above stock Linux (TCP 941.5 / 940.6 Mbit/s, 10/10 cold boots)" @ CLAUDE.md:281 → 941.5 / 940.6 are the **SLM-OS** figures. Stock Linux measured 941.4 / 931.5 (docs/evidence/nic-25/linux-reference/bundle.json; networking.md:885-886). The sentence reads as if the numbers were Linux's, and the audit brief itself quoted them as "stock Linux 941.5/940.6". DUT-RX is a tie within noise (sample means 941.40 vs 941.63). M (misleads about the headline comparison).
  2. "Preemptive multitasking ... Hardware verification: `boot_test --count 10` 10/10 on jetson-nano-2 (2026-05-09)" @ CLAUDE.md:271-273 → measured on the kexec boot (UEFI-direct boot landed with PR #1085 on 2026-11-03, #26; the kexec path was removed 2026-12-04). No UEFI-direct preemption reliability figure is cited. M (provenance predates ADR 0018).
  3. "Common Build Issues ... Use `tasklist.exe | grep -i qemu` or Windows Task Manager instead" @ CLAUDE.md:207 → the development host is native Linux (`uname -r` 7.0.0-43-generic; QEMU_GUARD uses `systemd-run --user`, Makefile:1538), not WSL. L.
  4. "Local copy: `H:\My Drive\Capstone\Documentation\Orin-TRM_DP10508002_v1.2p.pdf`" @ CLAUDE.md:298 → Windows drive path, not reachable from the Linux host (unverified whether a Linux copy exists, e.g. under ~/slmos-ref). L.
- Missing topics (facts only, no rule rewrites): nothing important is missing for the networking area. The RJ45 bullet (:281) is thorough. A usb0 throughput line after #1318 would match how eth0 is described.
- Overlap with: docs/networking.md "Onboard RJ45" (CLAUDE.md:281 restates it); docs/deploy/jetson-uefi-direct.md.
- Numbers stated: 941.5/940.6 Mbit/s and 9.127-9.320 s (:281, provenance: see networking.md; Linux 9.127 s old tool / 9.320 s median fixed tool, correct); 10/10 preemption boots (:272, kexec-era); 780 ms / 68 s model reads (:290, ADR 0002:58); 146 ms per v7 dispatch (:284); 40 GB RSS QEMU (:157); 3 GB / 200 % / 120 s guards (Makefile-backed); 26-30 min serial stalls (:461-462, evidence branch cited).
- Contradictions: none on the code side.
- Verdict: **keep, fix facts** (four small edits: attribute 941.5/940.6 to SLM-OS with Linux 941.4/931.5 beside it, date/re-measure the preemption figure, drop the WSL advice, replace or drop the H: path). Size **S**.

##### kernel/CLAUDE.md (927 lines, last touched 2026-12-04, 2e612e48 Kexec sunset Phase 3 (ADR 0018, #1252) (#1360))
- Purpose / audience: kernel C/asm conventions and hard-won invariants (coherency, locks, preemption, x86 kexec, GA10x falcon, PMM). Audience: developer (agent-facing).
- Stale or wrong claims:
  1. "Affected files: ... `kernel/src/context.S` — has `CTX_*` and `TASK_CONTEXT_OFFSET` defines" @ kernel/CLAUDE.md:36 → no such file; the defines are in kernel/arch/arm64/context.S:45-50 (an x86 variant is kernel/arch/x86_64/context.S). M (broken path in a rule section's evidence list; fix the path only).
  2. "Orders and Block Sizes: ... Order 18: 262144 pages (1GB) - maximum / Total: 19 orders (0-18)" @ kernel/CLAUDE.md:778-781 → `MAX_ORDER 19` "2^19 = 524288 pages (2 GB)" (kernel/mm/pmm.c:41), so 20 orders (0-19), max block 2 GB. M.
  3. "Cross-CPU dispatch status (April 16, 2026): ... all 15 integration tests pass on Pi 5 hardware ...; see issue #216 for a boot-to-boot dormancy pattern that occasionally keeps one or more secondaries ..." @ :139 → test_integration.c has 16 RUN_TEST calls; #216 is CLOSED. The paragraph is dated April and reads as current status. L.
  4. "Jetson ... Hardware verification: `boot_test --count 10` 10/10 on jetson-nano-2 (2026-05-09)" @ :308-309 → kexec-era (same as CLAUDE.md:272). L.
  5. `smp_notify_cpu` on ARM64: "Upgrade to `gic_send_sgi(cpu, SGI_RESCHED)` once Jetson plan P3 step 3 fixes `gic_send_sgi` for dual-cluster MPIDR" @ :472-473 → code still uses `sev` (kernel/sched/smp.c:166). Whether `gic_send_sgi` was fixed alongside #909 (GICv3 IROUTER affinity, CLOSED) was not established, so this is an **unverified suspicion** that the precondition is already met.
  6. Footer "*Last updated: May 2026*" @ :927 → content as recent as December 2026 (ADR 0018 text at :151, :822-841, :879-881). L.
- Missing topics: none that are factual gaps for this audit's area. The lwIP core-lock paragraph (:173) matches networking.md:754-783.
- Overlap with: docs/scheduler.md, docs/smp.md (lock/preemption sections, owned by #1365); docs/testing.md (PMM_CHECK/verify); docs/x86-64-gpu-inference-status.md (GA10x sections :528-674).
- Numbers stated: STACK_SIZE 256 KB (config.h:27, 0x40000), MAX_TASKS 64 (config.h:16), TRAP_FRAME_ALLOC 800 (kernel/include/trap.h:33), canary 64 (task.h:336): all verified. 6.7 ms lock wait (:135, #1263, cited to scheduler.md). 3 of 20 kexec suite boots (:822, historical).
- Contradictions: none on the code side.
- Verdict: **keep, fix facts** (context.S path, PMM order table, the April status paragraph, footer). Size **S**.

##### runtime/CLAUDE.md (559 lines, last touched 2026-11-11, 98e17440 Remove the CPU-sharing NC axis on Pi 5 and Jetson (#1193) (#1225))
- Purpose / audience: Rust runtime conventions (no_std, FFI, unsafe, locking incl. IRQs-off rules, SIMD, heap). Audience: developer (agent-facing).
- Stale or wrong claims:
  1. Rust heap "`RUST_HEAP_MB` ... (Jetson 128 MB, Pi 5 64 MB, QEMU/x86-64 4 MB)" @ runtime/CLAUDE.md:492-494 → Jetson 1024 MB, Pi 5 256 MB, others 4 MB (kernel/include/config.h:207-212). M.
  2. "`make BUILD_TYPE=Debug kernel    # Default`" @ :543 → `BUILD_TYPE ?= Release` (Makefile:13). M.
  3. Crate structure tree @ :9-42 and module table @ :46-59 omit `src/slm/` (the whole SLM decoder: gguf, forward, kv_cache, session, gpu_program, tokenizer, ...), `src/ml/`, `src/component/`, `mm/eviction/`, `mm/weight_cache.rs`, `sched/xgb.rs`, `inference/gpu_slm.rs`, `inference/ops_transformer.rs`, `inference/quant.rs` (ls runtime/src and subdirs). M.
  4. "`inference::gpu` | GPU offload via `gsp_compute_*` FFI | Skeleton (Phase E)" @ :59 (and "gpu.rs # GPU offload stubs (Phase E)" @ :41) → the GPU path for SLM is `inference/gpu_slm.rs` and `slm/gpu_program.rs` (the whole-forward-pass GPU program, ADR 0003). "Skeleton" undersells what ships; whether `gpu.rs` itself is still a stub was not checked. M.
  5. "A 64 KB kernel-task stack absorbs the 256 B comfortably" @ :295 → STACK_SIZE is 256 KB (kernel/include/config.h:27; kernel/CLAUDE.md:179). L.
  6. "Tracking issue: **#141** — workaround can be removed once the upstream LLVM legalizer fix lands" @ :483-484 → #141 is CLOSED; the text reads as an open tracker. L.
  7. Footer "*Last updated: 12 April 2026*" @ :559 → content through #1093 (Nov 2026) and #1193. L.
- Missing topics: the `slm` module (the main runtime workload today) has no conventions section; it is covered elsewhere (docs/design/slm-gpu-program.md).
- Overlap with: docs/ffi.md; CLAUDE.md (#1093 rule restated at CLAUDE.md:284).
- Numbers stated: toolchain 1.94.1 (rust-toolchain.toml, verified); libm =0.2.16 (runtime/Cargo.toml:16, verified); heap sizes (wrong, above); 5 ms CLEAR_WAIT_MS (:416); "Rust boot test 29" (:424, the test string exists at runtime/src/lib.rs:909; the ordinal was not checked).
- Contradictions: none on the code side.
- Verdict: **keep, fix facts** (heap sizes, BUILD_TYPE default, crate tree/module table, stack size, #141 wording, footer). Size **S**.

---

#### Network throughput and latency numbers (all docs in this area), with provenance

| Figure | Where | Source | Provenance |
|---|---|---|---|
| RJ45 iperf3 TCP DUT-RX 941.5, DUT-TX 940.6 Mbit/s, 0 retr (SLM-OS) | networking.md:885-886; fact-sheets/networking.md:58; CLAUDE.md:281 | nic-25/slmos/c3/bundle.json | Complete (tuning-log.md:77-82: 2026-11-30, f158059f+r3, image 404ae3ee, jetson-nano-2, UEFI-direct); CPU clock for iteration 3 not stated (1728 MHz stated for iteration 5). Re-confirmed on final image c147e1a1 over 20 s (tuning-log.md:258-259) |
| Linux iperf3 TCP 941.4 / 931.5 Mbit/s | networking.md:885-886; fact sheet :58 | linux-reference/bundle.json | Partial: L4T 36.4.7 + r8168, same board/switch/server; nvpmodel/clocks/date not in the bundle |
| UDP -b 950M: SLM-OS 950.0/950.0, Linux 950.0/926.0, 0 % loss (Linux 3069 omitted-interval losses) | networking.md:887-888; fact sheet :59 | bundles | As above |
| 1 GiB to/from DUT: SLM-OS 9.139/9.185 s (iter 3); 9.140-9.147 / 9.142-9.143 s (bulk_fix) | networking.md:889; fact sheet :60 (iter 3 only) | c3 bundle; final/slmos/bulk_fix | Complete for bulk_fix (image c147e1a1 = clean a47d65ec) |
| Linux 1 GiB to-DUT 9.127 s (old tool), 9.320 s median of 10 (fixed tool, one 9.134 s), from-DUT 9.172 / 9.143 s | networking.md:889; CLAUDE.md:281 | linux-reference bundle + raw/bulk_fixed_tool | Partial (boot/clock not recorded) |
| Earlier run 1 (timestamps off): 949.3 / 949.2 Mbit/s, 1 GiB 9.061/9.065 s | tuning-log.md:41-47 only | c3 tuning log | Complete (image 8ae5d30b); superseded by iteration 3, not quoted in docs |
| SG TX 713 Mbit/s @ 95 % CPU vs copy 940.6 @ 27.6 % | networking.md:931-933 | text (#1302) | Partial (no sha) |
| iperf3 CPU remote_total SLM-OS 77.7 % / 30.8 %, Linux 21.6 % / 3.1 % | networking.md:897-899 | bundles | Partial; Linux whole-system figure "scheduled", never published |
| ping -c 1000: SLM-OS p50/p99/max 0.212/0.230/0.266 ms; Linux 0.530/0.543/0.591 ms | networking.md:890; fact sheet :57 | bundles | As iperf3 rows |
| DHCP DISCOVER→ACK 0.032 s vs 0.036 s | networking.md:891; fact sheet :56 | c3 dhcp_10_wire.jsonl | As iperf3 rows |
| Power-on to first ping 47.25 s vs 61.05 s; warm reboot 41.51 s | networking.md:884; fact sheet :54-55 | c4/bundle.json | Partial (no sha in bundle) |
| Link flap replug→ping 5.58-5.98 s (pre-fix) vs Linux 0.85 s; `rtl linkflap` first TX 2-10 ms | networking.md:893, :989-991; fact sheet :62-63 | c2/raw/linkflap.txt | Partial; post-fix operator re-test pending |
| usb0 iperf3 (grace 0 → 2): host→board 88.9 → 313.9, board→host 3.6 → 326.9 Mbit/s; eth0 941/940; idle CPU 0 29/31 % | networking.md:1109-1113 | docs/evidence/usb0-1318 | Complete (2026-12-03, jetson-nano-2, image f75c6cc6, 1728 MHz) |
| Bulk receive CPU 0 85 % → 70 % (fast chksum/memcpy) | networking.md:1284-1285 | text | Partial (tuning-log iteration 5 gives 70-72.5 %) |
| Pi 5 MACB ping 2/2/3 ms; 10/10 inbound pings at 3-15 ms | networking.md:644-651, :680-681; fact sheet :15, :38 ("2-4 ms") | text | Partial (pi-5-1, 2026-04-17, no sha); predates EL2/VHE, #1193, HW preemption |
| Jetson usb0 ping ~2 ms | networking.md:1386 | text | Partial; kexec-era (predates ADR 0018) |
| QEMU ping 0-1 ms | networking.md:155-173 | sample output | None (illustrative) |
| Telnet / SSH latency, SSH KEX time | — | — | **None anywhere** |

The "stock Linux 941.5/940.6 Mbit/s" pairing in the audit brief comes from the ambiguous CLAUDE.md:281 wording. Per the bundles, 941.5/940.6 is SLM-OS and 941.4/931.5 is Linux.

---

#### Area summary

- Verdict counts: deferred (networking follow-up) 8 (networking.md, ssh.md, testing.md, test-pc-linux-vfio-setup.md, test-pc-vfio-postinstall.sh, x86-gpu-sec2-unlock-trace-2026-04-17.md [archive on its merits], fact-sheets/networking.md, fact-sheets/testing.md); keep, fix facts 3 (CLAUDE.md, kernel/CLAUDE.md, runtime/CLAUDE.md). Rewrite sizes when un-deferred: networking.md M, testing.md M, the rest S.
- Five most harmful stale claims:
  1. fact-sheets/networking.md:25, :120 (and networking.md:1851-1853): SSH presented as part of the Pi 5/Jetson lab images, but `NET_SSHD` defaults OFF everywhere (CMakeLists.txt:531), so default images have no sshd/adduser.
  2. networking.md:5: "hardware platforms pending real NIC drivers": the first line of the doc denies the Pi 5 MACB, Jetson RJ45 and Jetson usb0 drivers that ship.
  3. testing.md:1450 and fact-sheets/testing.md:20: "no `.github/workflows/`" / CI is only `/ci`, while `.github/workflows/build-matrix.yml` (PR #1251) runs on every PR to main and nightly.
  4. testing.md:695-697 and fact-sheets/testing.md:32: Pi 5/Jetson described as cooperative-only (no timer IRQ), while hardware preemption is the default on both (CMakeLists.txt:370-381, Makefile:83/:97).
  5. networking.md:831: Jetson usb0 "over retained Tegra XHCI root-hub handoff" (the removed kexec path) instead of the XUSB cold bring-up (#1084, xusb_t234_cold.c). Runners-up: CLAUDE.md:281 attributing 941.5/940.6 ambiguously; runtime/CLAUDE.md heap sizes (128/64 MB vs 1024/256 MB) and BUILD_TYPE default.
- Issue candidates (code may be the wrong side): (a) decide the `NET_SSHD` default for RASPI5/JETSON (docs promise sshd on lab images); (b) Jetson UEFI-direct SSH host key regenerates every boot (RAM-backed /mnt/files), which breaks host-key pinning; (c) `whoami` prints "ssh" in telnet sessions (kernel/net/ssh/passwd_shell.c:107).
- Numbers the target docs should state that no doc provides with complete provenance (benchmark-campaign gaps):
  - Pi 5 MACB: any throughput (iperf3 TCP/UDP), a current ping RTT on an EL2/VHE + post-#1193 image, and link-up reliability (pi-5-1 currently has no PHY link, testing.md:250-251).
  - Jetson usb0 ping RTT and DHCP time on UEFI-direct (only kexec-era "~2 ms").
  - x86-64: any network number on QEMU (iperf3 over SLIRP/user-mode) with sha; no native test-pc NIC (#243).
  - Telnet round-trip latency and SSH KEX/login time on any platform.
  - Linux whole-system CPU during the RJ45 iperf3 runs (promised in networking.md:899-900) so the CPU comparison becomes like-for-like.
  - The post-fix operator cable-pull link-flap re-test on the final RJ45 image.
  - Clock state (CPU NDIV, EMC floor, nvpmodel on Linux) recorded alongside the RJ45 iteration-3 bundle and the Linux reference.
  - Jetson UEFI-direct preemption reliability (`boot_test --count 10`): the only cited figure (2026-05-09) is kexec-era.
  - Test-suite size and pass counts per platform tied to an image sha (fact sheet still says "600+"; the code has ~3,170 RUN_TEST calls), plus `make test` wall time and the NET_SSHD suite time ("~4 min" is unsourced).
