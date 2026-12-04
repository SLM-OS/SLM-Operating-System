# Kexec sunset Phase 3: integration critic, round 2

## 1. Header

- **Graded tree:** `origin/kexec-sunset/phase-3` at `51b5d899d2a22e63bd2724772d115db7f8fae1ef`.
- **Benchmark:** main at `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`.
- **Overall: FAIL** (one cell, I6, on one line: `README.md:18`). I2, the round-1 failure, now passes. I1, I3, I4, I5, I7 and I8 pass.
- **The I6 failure is a round-1 miss by this critic, not a regression.** `README.md` is unchanged since the benchmark; the round-1 docs sweep covered `docs/` and the `CLAUDE.md` files and did not read the root `README.md`. It was found this round by widening the residue grep past the scope of `residue-integrated.md`.
- **Method.** Same blindness rules as round 1 (`sunset-3.md`, the other critic files and the `P*/brief.md` files not read). Delta since `0b8915ca` read in full for the non-doc files (25 files, 263 insertions, 130 deletions); `residue-integrated.md` checked against an own grep at this head; the round-1 mutation of the refusal re-run with eleven more; the four new merges re-done mechanically.
- **Builds and tests** in a fresh detached scratch worktree at `51b5d899`, sequentially, under `nice -n 10`: only the ones the delta could affect, as instructed. Logs: `/tmp/claude-1000/s/616464702231/scratchpad/ilog2/` (`summary.txt`). No lab hardware was used.
- **Not re-run:** `make runtime-test`, `test-ga10b-bringup`, `test-qemu-uefi`, `test-jetson-uefi-layout`, the x86 kexec and bzImage builds and `kexec-verify` (the delta touches none of their inputs: C comments, one Python checker and its self-test, comments and one `printf` string in unbuilt `scripts/` tools, and JSON comment fields). The hardware cells stand on the round-1 audit of captures taken at `6ccbc328`.

## 2. Verdict table

| Cell | Verdict | Evidence | Fix |
|------|---------|----------|-----|
| I1 ADR 0018 | PASS | Round-1 items closed: S1 `docs/archive/structural/sunset-entry.md` now exists (merge `6fdb16aa`); S2 ADR 0018:296 states the validator "still accepts versions 2 to 9 although the in-tree writers produce" v2 and v7 only; S3 `kernel/include/pmm_internal.h:20-23` names the former helper pool; ADR 0018:423-424 points at `residue-integrated.md` and `P2/residue.md` carries a "Superseded" banner. The round-1 item-by-item check is unaffected: no code changed (below). | None. |
| I2 Inventory | PASS | `residue-integrated.md`: its grep, run at `51b5d899`, gives 499 hit lines; the table has 499 row keys, 0 duplicates, symmetric difference 0. Class counts recomputed from the rows: x86 harness 136, QEMU DIRECT 1, comment history 220, other 142, unjustified 0, as the record states. Row text agrees with the tree line for 479 rows; the other 20 differ only by backticks the record strips. Own read for unjustified rows: the 66 hit lines with no history word on the line, each read in its paragraph: 0 unjustified (section 4). Every round-1 unjustified line is reworded as history (`CMakeLists.txt:438,1641`, `kernel/mm/pmm.c:637-648` now "#1207, now closed", `:1035`, `ga10b_channel_handoff.h`, `scripts/`). The functional inventory is as in round 1. | Small item R1. |
| I3 Refusal | PASS | The round-1 no-op mutation (`return;` as the first statement) is now rejected, rc=1: "first statement is not `if (boot_entry_supported(slmos_boot_source)) return;`". Twelve mutations of the refusal body this round: ten rejected (inverted test, `\|\| 1`, test on a constant, loop with `break`, single `wfe`, `while (0)`, `daifclr`, refusal line removed, and the two above), two accepted (R2). `make check-jetson-entry-order` rc=0; self-test "all passed"; `test_boot_entry.c` 4 of 4 PASS in QEMU; `kernel/src/main.c` differs from `0b8915ca` in comments only. S5: the test header now says "right after uart_init(), before dtb_parse". | Small item R2. |
| I4 Builds and tests | PASS | All rc=0 at `51b5d899`: `make test TEST_TIMEOUT=400` (3342 PASS, 0 FAIL, 23 IGNORE, "All test suites passed"; same counts as round 1); `make test PLATFORM=X86_64` (1845 PASS, 0 FAIL); `make check-jetson-entry-order`; `make kernel PLATFORM=JETSON_ORIN_NANO`; `make check-braces BRACES_BASE=2d6d4d01` (0 violations, 0 unparsed); `make kernel PLATFORM=RASPI5`. CI run `47433760015` at `51b5d899`: completed, success, 121 jobs, 0 failed (closes S6). | None. |
| I5 Hardware parity | PASS | No capture changed. The images were built at `6ccbc328`; from there to `51b5d899` every changed C file under `kernel/` is identical once comments and white space are removed (scripted compare of 8 files: `pmm.c`, `main.c`, `ga10b_channel_handoff.h`, `ga10b_mnist_pipeline.h`, `pmm_internal.h`, three tests). So the round-1 audit holds for this head. S9: `P6/tables.md:180-189` now cites the B suite captures and the PHY timeout on both arms. S11 is #1358 (open). | Small item R3. |
| I6 Docs | **FAIL** | `README.md:18`, the platform table of the repository's front page: "NVIDIA Jetson Orin Nano \| `JETSON_ORIN_NANO` \| Boots via kexec at NS EL2 + VHE". Present tense, no history label, unchanged since the benchmark, not in `P5/touched.md`, and outside the scope of `residue-integrated.md` (which scans `kernel/ runtime/src host-tools/ CMakeLists.txt Makefile`). It states the removed path as the current Jetson boot. Everything else passes: S12 (`kernel/CLAUDE.md:127`), S13 (`docs/jetson-camera-imx219-plan.md:127-131`) and S15 (root `CLAUDE.md` "Last updated: 4 December 2026") are fixed; a phrase grep over the whole tree outside `docs/archive` ("via kexec", "boots via/by/through kexec", "kexec from Linux", "EL2 via") finds no other unlabelled line; of 175 `docs/` lines with "kexec" and no history word on the line, the 70 outside the camera, PCIe and CBB investigation notes were read in context and are labelled in their paragraph. | Change the cell to "Boots UEFI-direct at NS EL2 + VHE". One line. |
| I7 Merges | PASS | `6fdb16aa`, `0409c0e8`, `552892e5`, `51b5d899`: each equals `git merge-tree --write-tree` of its parents, no conflicted file, empty `--cc` diff, no side's change missing. | None. |
| I8 Issues | PASS | Unchanged from round 1; the stated plan follows S16 to S18. #1358 (re-measure g13/g14/g15/g22) and #1359 (`test-oplib-shaders` on nvcc hosts, pre-existing) are open and correctly not tied to the sunset. | None. |

## 3. Findings

### (a) Failures to block on

1. **I6: `README.md:18` says Jetson "Boots via kexec at NS EL2 + VHE".** A Jetson entered by kexec now halts with "unsupported entry". Fix the cell; no other line in `README.md` mentions kexec or UEFI.

### (b) Small items

- **R1 (I2).** `residue-integrated.md` scans `kernel/ runtime/src host-tools/ CMakeLists.txt Makefile`. The top-level `README.md`, `scripts/`, `.claude/skills/` and the root `CLAUDE.md` are outside it, and the one remaining defect sat there. Either widen the scan (an own grep of `scripts tools .github .claude/skills *.md` for Jetson-side kexec words gives 30 lines: the others are x86, labelled history or lab notes; 1 is `README.md:18`) or say in the record's header what is not scanned.
- **R2 (I3).** The checker now pins the first statement and the last two of `jetson_refuse_unsupported_entry()`, but not what lies between. Two mutations exit 0: a `return;` placed just before the `msr daifset` line (the banner and the refusal line print, then the boot continues), and a second `if (slmos_boot_source == BOOT_SOURCE_DIRECT) { return; }` right after the decision. Both leave the halt as dead or skipped code. Rule to add: the body contains exactly one `return`, the one in the decision. A `#define boot_entry_supported(x) 1` before the function also passes; that one is far-fetched and the QEMU test of `boot_entry_supported_on` does not see it either.
- **R3 (I5).** The integration-fix commits changed comments in seven `scripts/cuda/*.cu` sources and comment fields of `scripts/cuda/operator_library/MANIFEST.json`. Code is identical after comment removal, and the Jetson build is rc=0, but if the SASS cache is keyed on source hashes an nvcc host will rebuild the operator-library shaders; the hardware-tested image predates that. Not checked on an nvcc host (#1359 is in the same area).
- **Carried from round 1, by ruling:** S7 (`kexec-verify` on a non-x86 `build/kernel`, pre-existing), S8 (transcribed camera step files, disclosed), S10 (cell (b) arm order), S14 (#1191), S16 to S18 (closing wording; #1128 and #1191 stay open; #702 untouched).

## 4. Residue classification and #1139/#1228 counts

### `residue-integrated.md` against an own grep at `51b5d899`

| Check | Result |
|-------|--------|
| `grep -rniE 'kexec\|inherit\|handoff_v1\|helper channel\|slmos-kexec' kernel/ runtime/src host-tools/ CMakeLists.txt Makefile` | 499 lines |
| Row keys in the record | 499 |
| Duplicate keys | 0 |
| Keys in only one of the two | 0 |
| Rows whose text is not on the keyed line | 0 (20 differ only by stripped backticks) |
| Classes recomputed from the rows | x86 harness 136, QEMU DIRECT 1, comment history 220, other 142 |
| Record's stated classes | the same; unjustified 0, local handoff 0 |

The count differs from round 1's 405 because the record's grep is case-insensitive and adds `CMakeLists.txt` and `Makefile`; that is a wider scan, stated in the record.

Own classification of the lines that could be unjustified: of the 499, the lines that carry a kexec word and no history word on the line itself, outside `kernel/lib/` and the x86 files, number 66. Read in their paragraphs: 19 are the x86 `Makefile` targets, 2 are x86 lines of `kernel/CLAUDE.md` (`:520`, `:610`), 45 are continuation lines of comments that label the path as former or removed ("went with the kexec boot", "removed with Jetson kexec boot (#1252)", "once held", "before #1252"). **Unjustified: 0.**

Outside the record's scope (R1): 30 Jetson-side lines in `scripts`, `.claude/skills`, `CLAUDE.md` and `README.md`; 1 unjustified, `README.md:18`.

### #1139 and #1228 over UEFI suite captures

No capture was added since round 1; the table is unchanged.

| Capture set | Complete suite boots | #1139 | #1228 | PAGE FAULT lines |
|-------------|----------------------|-------|-------|------------------|
| `parity-2/C1/uefi-*` | 10 | 0 | 0 | 0 |
| `parity-2b/R4/uefi-*` | 10 | 0 | 0 | 0 |
| `sunset-entry/K5/uefi-*` | 5 | 0 | 0 | 0 |
| `sunset-3/P6/a/integ-*.txt` | 10 | 0 | 0 | 0 |
| `sunset-3/P6/a/bench-*.txt` | 3 | 0 | 0 | 0 |
| `sunset-3/P6/d/suite-*.txt` | 3 | 0 | 0 | 0 |
| **Total** | **41** | **0** | **0** | **0** |

The round-1 judgement stands: closing both is justified as "trigger path removed, not reproduced in 41 UEFI suite boots"; neither is shown to have been caused by kexec.
