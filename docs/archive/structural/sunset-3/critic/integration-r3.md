# Kexec sunset Phase 3: integration critic, round 3

## 1. Header

- **Graded tree:** `origin/kexec-sunset/phase-3` at `110fc44763c05af06202967559abd04cfed2c5f7`.
- **Benchmark:** main at `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`.
- **Overall: PASS.** All eight cells pass. No failure to block on. Three small items, none new in kind.
- **Method.** Same blindness rules as rounds 1 and 2. Delta since `51b5d899` read in full (6 files: `README.md`, ADR 0018, the checker and its self-test, `residue-integrated.md`, the round-2 critic file). No file under `kernel/`, `runtime/`, `host-tools/`, `CMakeLists.txt` or `Makefile` changed (`git diff --stat 51b5d899 110fc447` over those paths is empty), so the build, test and hardware results of round 2 carry over; `make test` was re-run because the checker is its prerequisite.
- **Run this round** in a fresh detached scratch worktree at `110fc447`, under `nice -n 10`: `make check-jetson-entry-order` rc=0; `bash scripts/tests/test-check-jetson-entry-order.sh` rc=0 (35 PASS lines, "all passed"); `make test TEST_TIMEOUT=400` rc=0 (3342 PASS, 0 FAIL, 23 IGNORE, "All test suites passed", same counts as rounds 1 and 2). Logs: `/tmp/claude-1000/s/616464702231/scratchpad/ilog3/`. No lab hardware was used.
- **Not checked:** there is no CI run at `110fc447` (the last is `47433760015` at `51b5d899`, success). R3 of round 2 (shader rebuild on an nvcc host) was not checked by this critic; the orchestrator reports the Jetson build rebuilt the shaders on this host with nvcc 12.0, rc=0.

## 2. Verdict table

| Cell | Verdict | Evidence | Fix |
|------|---------|----------|-----|
| I1 ADR 0018 | PASS | ADR 0018:177-184 now describes the checker as it is: first statement is the decision, last are `msr daifset, #0xf` and the endless `wfe` loop, the only `return` is the decision's, no `goto`, no `#define` of `boot_entry_supported` in `main.c`. Each of those rules was confirmed by a mutation (section 4). Rest as round 2. | None. |
| I2 Inventory | PASS | `residue-integrated.md` against an own grep at this head: 499 hit lines, 499 row keys, 0 duplicates, symmetric difference 0 (unchanged; no scanned file changed). The record now states what the scan leaves out and how each excluded area was checked (lines 18-33), which closes R1. | None. |
| I3 Refusal | PASS | Both round-2 mutations are now rejected, rc=1: `return;` before the halt and a second early return after the decision ("has 2 return statements; only the decision's return is allowed"); the `#define boot_entry_supported` one is rejected too. Of 24 mutations of the real `main.c` this round, 19 are rejected, 2 are harmless by construction (an unused `#define`, an extra `wfe` before the banner), and 3 are accepted (small item T1). `make check-jetson-entry-order` rc=0, self-test rc=0, `test_boot_entry.c` 4 of 4 PASS in QEMU. | Small item T1. |
| I4 Builds and tests | PASS | `make test TEST_TIMEOUT=400` rc=0 at `110fc447`: 3342 PASS, 0 FAIL. The other targets stand on round 2 (`51b5d899`, all rc=0; CI `47433760015` success, 121 jobs), since no build input changed. | Small item T2. |
| I5 Hardware parity | PASS | No capture and no kernel source changed since round 2. | None. |
| I6 Docs | PASS | `README.md:18` now reads "Boots UEFI-direct at NS EL2 + VHE (ADR 0018)"; `README.md` has no other kexec or UEFI line. Widened grep repeated at this head: the phrase grep over the whole tree outside `docs/archive` ("via kexec", "boots via/by/with/through kexec", "kexec from Linux") gives 27 lines, the round-2 set less `README.md:18`, all labelled history, x86, or the refusal's own description; the Jetson-side kexec grep over `scripts tools .github .claude/skills ./*.md` leaves 10 lines without a history word, each read: the #1079 note, the x86 `KEXEC_*` knobs, the root `CLAUDE.md` boot invariants and "History (kexec, removed in ADR 0018)" bullets, the `kexec/` reference-folder name, one lab note. 0 unlabelled statements of kexec as the current Jetson boot. | None. |
| I7 Merges | PASS | No merge since round 2; `0289208f` and `110fc447` are plain commits whose content is the delta read above. | None. |
| I8 Issues | PASS | Unchanged from round 2. | None. |

## 3. Findings

### (a) Failures to block on

None.

### (b) Small items

- **T1 (I3).** Three mutations still exit 0. All three need deliberate edits to `main.c` and none looks like an accidental regression, so this is a note on the checker's limits, not a defect of the refusal:
  - `#define slmos_boot_source BOOT_SOURCE_UEFI` ahead of the refusal function (the rule covers `boot_entry_supported` only);
  - `#define jetson_refuse_unsupported_entry() ((void)0)` between the function and `kernel_main` (the call is still seen in the text);
  - `__asm__ volatile("ret");` before the halt (inline asm inside the refusal body is not limited to `msr daifset` and `wfe`).
  A rule "no `#define` of `slmos_boot_source` or of the refusal's name in `main.c`, and the body's inline asm is only the `msr daifset` and `wfe` statements" would close all three.
- **T2 (I4).** No CI matrix run exists at `110fc447`. The delta since the green run at `51b5d899` is one README cell, docs, the Python checker and its self-test; `make test`, which runs both, is rc=0 here.
- **Carried, by ruling:** S7, S8, S10, S14 (#1191), S16 to S18 from round 1; R3 from round 2 (reported checked by the orchestrator, not by this critic).

## 4. Residue classification and #1139/#1228 counts

### Residue at `110fc447`

| Check | Result |
|-------|--------|
| Record's grep over `kernel/ runtime/src host-tools/ CMakeLists.txt Makefile` | 499 lines |
| Row keys in `residue-integrated.md` | 499, 0 duplicates, 0 in only one of the two |
| Classes | x86 harness 136, QEMU DIRECT 1, comment history 220, other 142, unjustified 0 (own read in round 2; scanned files unchanged since) |
| Outside the record's scan (`scripts tools .github .claude/skills ./*.md`), Jetson-side lines without a history word | 10, all justified |
| Whole-tree phrase grep outside `docs/archive` | 27 lines, 0 unjustified |
| Unjustified, whole tree | **0** |

### Mutations of `jetson_refuse_unsupported_entry()` in the real `main.c`

| Mutation | Checker |
|----------|---------|
| `return;` as first statement | rejected |
| inverted decision; decision `\|\| 1`; decision on a constant; decision through a shadow function | rejected (4) |
| `return;` before the halt; second early return after the decision | rejected (2) |
| `goto` past the halt | rejected |
| loop with `break`; single `wfe`; `while (0)`; loop on a condition; halt inside `if (0)`; print and halt inside `do { break; } while (0)` | rejected (6) |
| `daifclr` for `daifset`; refusal line removed | rejected (2) |
| `__builtin_longjmp` call | rejected |
| `#define boot_entry_supported(x) 1`, also after `#undef` and with extra spaces | rejected (2) |
| unused `#define`; extra `wfe` before the banner | accepted, harmless (2) |
| `#define slmos_boot_source ...`; `#define` of the refusal call; inline-asm `ret` | accepted (3), T1 |

### #1139 and #1228 over UEFI suite captures

No capture was added; unchanged from rounds 1 and 2.

| Capture set | Complete suite boots | #1139 | #1228 | PAGE FAULT lines |
|-------------|----------------------|-------|-------|------------------|
| `parity-2/C1/uefi-*` | 10 | 0 | 0 | 0 |
| `parity-2b/R4/uefi-*` | 10 | 0 | 0 | 0 |
| `sunset-entry/K5/uefi-*` | 5 | 0 | 0 | 0 |
| `sunset-3/P6/a/integ-*.txt` | 10 | 0 | 0 | 0 |
| `sunset-3/P6/a/bench-*.txt` | 3 | 0 | 0 | 0 |
| `sunset-3/P6/d/suite-*.txt` | 3 | 0 | 0 | 0 |
| **Total** | **41** | **0** | **0** | **0** |

Closing both is justified as "trigger path removed, not reproduced in 41 UEFI suite boots"; neither is shown to have been caused by kexec.
