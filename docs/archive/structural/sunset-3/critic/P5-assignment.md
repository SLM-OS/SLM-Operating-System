# Critic assignment: P5, docs

- **Branch:** `origin/kexec-sunset/p5-docs`. Diff:
  `git diff 2d6d4d01..origin/kexec-sunset/p5-docs`.
- **Against:** the code on `origin/kexec-sunset/p2-kernel` and ADR 0018 on
  `origin/kexec-sunset/p1-adr`, at the shas given in your prompt.
  Scripts deleted on `origin/kexec-sunset/p4-tooling`:
  `jetson-kexec-slmos.sh` (`slmos-kexec`), `slmos-autokexec.*`,
  `jetson-deploy-retry.sh`, `test-jetson-kexec.sh`,
  `test-jetson-kexec-networking-smoke*.sh`,
  `jetson-gpu-lockdown-probe.sh`, `gpu-channel-helper.c`,
  `gpu-kernel-*.c`, `gpu-launch-common.*`,
  `jetson-channel-helper-rollback.md`, `arm-smmu-noshutdown/`,
  `tegra-xusb-noshutdown/`, `slmos-pcie-keepalive/`,
  `tools/nvgpu-patches/`.
- **Inventory:** `docs/archive/structural/parity-0.md` §3.3 (every row
  except the two code-comment rows, `CMakeLists.txt:494` and
  `spinlock.h`, which belong to another component) and the §6.2 doc rows
  (`docs/deploy/jetson-kexec.md` and `docs/deploy/jetson-helper-setup.md`
  archived; `jetson-uefi-direct.md`'s setup step that checks a kexec
  boot; `lab-operations.md`, `jetson-boot.md`, `architecture.md`,
  `setup.md`, `testing.md` and the root `CLAUDE.md`).
- **Also in scope:** the Jetson sections of `getting-started.md`,
  `gpu.md`, `gpu-compute.md`, `demo.md`, `building.md`, the fact sheets,
  `kernel/CLAUDE.md`, `runtime/CLAUDE.md`, and `kernel/src/help.c`'s
  remaining kexec wording (not the help entries of deleted `nvgpu`
  verbs, which are removed elsewhere). `docs/testing.md`'s known-failures
  text belongs to another component. `docs/adr/` is not this
  component's. x86 docs keep their kexec content (the x86 kexec harness
  stays).
- **Figures:** the Jetson rows of `docs/benchmarks.md` and
  `docs/cross-platform-inference-bench.md` are replaced later from
  hardware measurements. In this round they must be marked
  `<!-- P6(g) pending -->`. Grade those cells "PENDING", not PASS or FAIL,
  unless your prompt says the measurements are in.

## Bar cells

| Cell | Requirement |
|---|---|
| P5.1 | Every §3.3 row in scope and every §6.2 doc row is handled (row by row, with evidence). |
| P5.2 | No touched doc claims kexec is available, primary or needed on Jetson. Run `grep -rniE 'kexec\|slmos-kexec\|helper channel\|inherit' docs CLAUDE.md kernel/CLAUDE.md runtime/CLAUDE.md kernel/src/help.c --exclude-dir=archive` yourself at the branch head, compare with `docs/archive/structural/sunset-3/P5/touched.md`, and judge every remaining hit. Also check docs that were **not** touched but make such a claim (grep the whole `docs/` tree outside `archive/`). |
| P5.3 | Every statement the touched docs make about current Jetson behaviour matches the P2 code and ADR 0018 (the refusal message and halt, the cold bring-ups, kept items, deploy flow, `ForwardPath::PerOp`). |
| P5.4 | No reference to a deleted script remains outside `docs/archive/`, except a single statement that board-side copies remain on the lab boards. Links to the two archived files point at their new paths. |
| P5.5 | No stale figure: every Jetson figure in the touched docs is either current or marked pending P6 (g). |
| P5.6 (later round) | The P6 (g) figures replace the pending rows, state their clocks and method, and match P6's raw captures. |

## Output

`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/critic/P5-r<N>.md`
