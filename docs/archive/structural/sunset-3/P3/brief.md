# P3 builder brief: tests and known-failures lists (kexec sunset Phase 3, #1252)

Read `../common-rules.md` and `../step0-decisions.md` (D1-D7) first.
Both are under
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/`.

- **Branch:** `kexec-sunset/p3-tests`, off the benchmark sha.
- **First commit:** `git cherry-pick 953f738b31bdfb275408911a826d31618b4f312c`
  (the shared base commit: `boot_entry_supported_on` /
  `boot_entry_supported` in `kernel/include/boot_source.h`).

P2 (a separate branch) deletes the kexec code. You own the tests and the
lists. Your branch is merged with P2's later, so don't edit non-test
kernel or runtime source, and don't rename identifiers P2 owns (for example
`SLM_PROG_WHY_KEXEC`). In tests, change only test names, comments,
messages and expectations that are about the boot path.

## Work

1. **Delete the dead tests** (parity-0 §6.1 test list; find each by name):
   - `host-tools/gsp-harness/test_ga10b_bringup.c`: `test_inherit_*`,
     `test_scanner_*`, `test_reserve_*`,
     `test_resolve_handoff_prefers_boot_record`, `test_l2_flush_early_*`,
     and their registrations and helpers.
   - All of `test_ga10b_ce.c` and `ce_stubs.c`, plus their build wiring.
   - `kernel/tests/test_gpu.c`: `test_l2_flush_early_ran_before_pmm_init`.
   - `kernel/tests/test_xhci_device.c`: the STALE timeline tests.
   - Runtime: `registry.rs`'s `kexec_reports_per_op_staging` and the
     `gpu_slm.rs` Handoff tests.

   Per D7, `ForwardPath::PerOp` stays: keep every test of it.

   Do this as **one commit** titled `tests: remove dead kexec tests
   (parity-0 §6.1 list)`. P2 may make the same deletions on its branch; at
   integration your version is taken.
2. **Relabel the QEMU DIRECT rows** of `test_c8_guard.c`, `test_camera.c`
   and `test_slm_prog.c`: they test the "not a UEFI boot" arm on QEMU,
   not a kexec boot. Change names, comments and messages only.
3. **Add the decision-logic test** for the refusal (D5): in the QEMU suite
   (the test file that holds `test_boot_source_matches_stub_marker`, or a
   new `kernel/tests/test_boot_entry.c` wired into the suite on every
   platform), test `boot_entry_supported_on(jetson, src)` for
   `jetson` in {true, false} and `src` in {BOOT_SOURCE_DIRECT,
   BOOT_SOURCE_UEFI, 0, 3, 0xFFFFFFFF}. Expected: true for every src when
   `jetson` is false; true only for UEFI when `jetson` is true. Also assert
   `boot_entry_supported(slmos_boot_source)` on the running boot. It must
   pass on QEMU ARM64, x86-64 and `make test-qemu-uefi`.
4. **Merge the two Jetson known-failures lists** per D6.6:
   `git mv scripts/hw-suite/known-failures-jetson-uefi-1109-1231.txt
   scripts/hw-suite/known-failures-jetson.txt`, then
   `git rm scripts/hw-suite/known-failures-jetson-1109.txt`. Carry over
   every entry with its comment, and drop wording that contrasts kexec
   with UEFI.
   - **Re-scope #1273's entry:** it fails on jetson-nano-1 only when
     #1340's RJ45 bring-up fails (`pcie-c8: cold bring-up stopped at msi
     ... rc=-35`). On jetson-nano-2 it never fails on UEFI (Phase 2b /
     the entry run, #1252 comments). Write the entry's condition and
     comment so classify accepts it only where it is expected, if
     `classify.sh` supports a condition. If it doesn't, say so in the
     comment and in your final message, and don't extend classify.sh
     beyond what this needs.
   - Update every caller of the old names: `classify.sh` usage text,
     scripts, the deploy skill's references, if any (report them; P4 owns
     `.claude/skills/`), and `docs/testing.md`'s known-failures text (you
     own that part of `docs/testing.md`; P5 owns the rest, D6.1).
     `grep -rn 'known-failures-jetson' --exclude-dir=archive .` must
     return no reference to a removed name outside `docs/archive/`.

## Bar (a blind critic grades it)

1. `make test` (QEMU ARM64), `make test PLATFORM=X86_64`,
   `make test-qemu-uefi`, `make runtime-test` and
   `make test-ga10b-bringup` pass on your head. Report each result line.
   The new test appears in the ARM64 and x86-64 suite output.
2. The critic finds no deleted test that covered code still present after
   P2's deletions. Deliverable for that check:
   `docs/archive/structural/sunset-3/P3/test-map.md` on your branch, one
   row per deleted test: test | file:line at the benchmark | the function(s)
   it covered | the §6.1 row that deletes them.
3. One merged Jetson list; #1273's entry re-scoped; no stale reference.
