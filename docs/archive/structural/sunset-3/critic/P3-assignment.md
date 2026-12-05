# Critic assignment: P3, tests and the Jetson known-failures lists

- **Branch:** `origin/kexec-sunset/p3-tests`. Diff:
  `git diff 2d6d4d01..origin/kexec-sunset/p3-tests`. The first commit is
  the shared base commit `953f738b`; it is graded with another
  component, so check only that it is unchanged here.
- **Code it is judged against:** the kexec code is deleted on another
  branch, `origin/kexec-sunset/p2-kernel`. Use that branch's head
  (record its sha) as "the code still present".
- **Inventory:** `docs/archive/structural/parity-0.md` §6 intro (DIRECT
  also means QEMU, so the QEMU DIRECT rows of `test_c8_guard.c`,
  `test_camera.c` and `test_slm_prog.c` stay, relabelled), §6.1 "Tests"
  and §6.2 row `known-failures-jetson-1109.txt`. Amendments:
  `sunset-3/step0-decisions.md` D5 (the test of the decision logic), D6.6
  (merged list name: `scripts/hw-suite/known-failures-jetson.txt`) and D7
  (`ForwardPath::PerOp` stays, so its tests stay).
- **Re-scope requirement:** #1273's known-failures entry fails on
  jetson-nano-1 only when #1340's RJ45 bring-up fails (`pcie-c8: cold
  bring-up stopped at msi ... rc=-35`). On jetson-nano-2 it never failed on
  UEFI. The entry must say so, and be conditioned that way if
  `scripts/hw-suite/classify.sh` supports a condition. Check what it
  supports.

## Bar cells

| Cell | Requirement |
|---|---|
| P3.1 | Every §6.1-listed dead test is deleted, with its registration, build wiring and helpers. |
| P3.2 | No deleted test covered code that is still present on the P2 branch head. Check every row of `docs/archive/structural/sunset-3/P3/test-map.md` (on the branch) against the P2 head, and look for deleted tests missing from the map. |
| P3.3 | The QEMU DIRECT rows of the three test files are kept and relabelled (names, comments, messages); their assertions are unchanged. |
| P3.4 | The refusal decision-logic test covers `boot_entry_supported_on` for `jetson` in {true, false} x src in {DIRECT, UEFI, 0, 3, 0xFFFFFFFF} with the expected results, plus `boot_entry_supported(slmos_boot_source)` on the running boot, and is registered on QEMU ARM64 and x86-64. |
| P3.5 | One merged Jetson list (`known-failures-jetson.txt`) carries every entry of the old UEFI list. The old names are gone. #1273 is re-scoped. `grep -rn 'known-failures-jetson' --exclude-dir=archive .` shows no reference to a removed name. `docs/testing.md`'s known-failures text matches the files. |
| P3.6 | **Run them yourself** in a scratch worktree of the branch head, under `nice -n 10`, one at a time, with PATH including `/opt/arm-gnu-toolchain/bin` and `~/.cargo/bin`: `make test`, `make test PLATFORM=X86_64`, `make test-qemu-uefi`, `make runtime-test` and `make test-ga10b-bringup`. All pass, and the new test shows in the ARM64 and x86-64 output. Compare the counts with the benchmark. |

## Benchmark results

`/tmp/claude-1000/s/616464702231/scratchpad/benchres/` (`make-test-arm64.log`,
`make-test-x86.log`, `runtime-test.log`, `ga10b.log`).

## Output

`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/critic/P3-r<N>.md`
