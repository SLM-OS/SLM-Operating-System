# Critic assignment: P2, Jetson kernel and runtime deletions

- **Branch:** `origin/kexec-sunset/p2-kernel` (fetch it). Diff:
  `git diff 2d6d4d01..origin/kexec-sunset/p2-kernel`. Its first commit is
  the shared base commit `953f738b` (`boot_entry_supported_on` /
  `boot_entry_supported`); review it as part of the diff.
- **Inventory:** `docs/archive/structural/parity-0.md` §6 intro (the
  `slmos_boot_source` point) and §6.1, every row, including "Shell verbs
  and help" (the E3 verbs) and "Tests". Amendments:
  `sunset-3/step0-decisions.md` D1-D7 (D7: `ForwardPath::PerOp` stays;
  E1 = only the kexec per-op weights pool, its staging and its staging
  messages).
- **Also in scope for this component:**
  - The cold gates (EMC floor in `kernel_main`, GA10B cold run in
    `kernel_main`, XUSB cold bring-up in `xhci.c`) become unconditional
    on Jetson.
  - `JETSON_XHCI_REBOOT_ON_NOOP` is removed from CMake and `xhci.c`. Its
    CI cell belongs to another component.
  - The #1344 pre-v7 path in `ga10b_bringup_launch_kernel` is removed.
  - The "unsupported entry" refusal and `make check-jetson-entry-order`,
    per D5.
  - The QEMU DIRECT arms in `i2c_tegra_cold.c`, `imx219.c`,
    `pcie_c8_guard.c` and `slm_prog.c` stay, relabelled as QEMU, not
    kexec.
  - The code-comment rows of parity-0 §3.3 (`CMakeLists.txt` "canonical
    kexec workflow", `kernel/include/spinlock.h`).
- **Not this component's:**
  - `kernel/src/help.c` wording, except the help entries of deleted
    verbs.
  - Docs and `scripts/`.
  - Tests beyond those the build forced. A separate component owns the
    test list: a §6.1 test deleted here is fine; a test deleted here that
    is not on the §6.1 list is a finding.

## Bar cells

| Cell | Requirement |
|---|---|
| P2.1 | Every §6.1 Dead item is gone. Go row by row, and list each row with its evidence. |
| P2.2 | Every §6.1 Keep item is kept, and D1, D2, D3, D4 and D7 are applied as written. |
| P2.3 | The cold gates are unconditional on Jetson. The refusal matches D5 exactly: the function, its place in `kernel_main`, what runs before it, the message text, and the halt (no PSCI, no reset, no other MMIO). `check-jetson-entry-order` exists, has a self-test, and is a `make test` prerequisite. |
| P2.4 | `JETSON_XHCI_REBOOT_ON_NOOP`, the E3 verbs and their help entries, the #1344 pre-v7 path, and the E1 weights pool and staging messages are gone. `ForwardPath::PerOp` remains, with a reworded doc comment. |
| P2.5 | The QEMU DIRECT arms in the four files are kept and relabelled. No kexec wording remains in them except history. |
| P2.6 | Builds and tests. **Run them yourself** in a scratch worktree of the branch head: `make test`, `make test PLATFORM=X86_64`, `make runtime-test`, `make test-ga10b-bringup` and `make check-braces`; and the builds `make kernel PLATFORM=JETSON_ORIN_NANO`, `make kernel PLATFORM=RASPI5`, `make kernel-kexec PLATFORM=X86_64` and `make kernel-bzimage PLATFORM=X86_64`. Put `/opt/arm-gnu-toolchain/bin` and `~/.cargo/bin` on PATH. Run under `nice -n 10`, one at a time (never two builds at once in one worktree), with long runs in the background, and wait for them. Compare the suite counts with the benchmark results below: every drop must be a deleted test on the §6.1 list. |
| P2.7 | Residue: run `grep -rniE 'kexec\|inherit\|handoff_v1\|helper channel\|slmos-kexec' kernel/ runtime/ host-tools/` yourself at the branch head. Every hit must appear in `docs/archive/structural/sunset-3/P2/residue.md` (on the branch) with a justification you accept: x86 harness, local handoff, QEMU DIRECT, comment history, or a stated generic use. Any Jetson kexec-only line that is code, not history, is a FAIL. Count the hits and compare the count with the file. |
| P2.8 | No behaviour change on the UEFI path, on Pi 5, on QEMU or on x86-64 beyond what §6.1 and D1-D7 state. Look at every changed line in code that runs on those paths. No change to `kernel/sched/`, the context switch or the task lifecycle; if there is one, name it as a finding. |

## Benchmark results (the benchmark sha, run by the orchestrator in this run)

`/tmp/claude-1000/s/616464702231/scratchpad/benchres/`: `make-test-arm64.log`,
`make-test-x86.log`, `runtime-test.log` and `ga10b.log`. Each ends with
`exit=<code>`.

## Output

Write `/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/critic/P2-r<N>.md`,
where N is the round number given in your prompt.
