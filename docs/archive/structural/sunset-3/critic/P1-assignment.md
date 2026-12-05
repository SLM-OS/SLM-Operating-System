# Critic assignment: P1, ADR 0018

- **Branch:** `origin/kexec-sunset/p1-adr`. Diff:
  `git diff 2d6d4d01..origin/kexec-sunset/p1-adr` (expect
  `docs/adr/0018-jetson-uefi-direct-only.md`, the status of
  `docs/adr/0010-kexec-vs-uefi-direct.md` and `docs/adr/README.md`).
- **The code it must match:** `origin/kexec-sunset/p2-kernel` at the sha
  given in your prompt (the branch that removes Jetson kexec from the
  kernel and runtime).
- **What the ADR must record** (the brief's list; these are bar items):
  1. Jetson boots UEFI-direct only.
  2. A Jetson boot that doesn't come through the EFI stub prints
     "unsupported entry" (with the boot source) and halts. The exact
     check and where it runs are named.
  3. `slmos_boot_source`'s DIRECT value still means QEMU `-kernel`,
     Pi 5 and x86 Multiboot2.
  4. x86-64: GRUB Multiboot2 is the supported path, and kexec is a
     lab-only GPU harness until #185.
  5. Exemptions E1-E7 (`docs/archive/structural/parity-0.md` §4) and the
     user's decisions on them (recorded on #1252: E1-E5 accepted; E6/E7
     accepted as exemptions from the parity bar, with #1316/#1315 left
     open; #1253 does not block), plus the Phase 2 rulings (on #1252:
     #1338 a blocker, closed by #1345; #1145, #1341 and #1340 not
     blockers, being UEFI-only capabilities; MNIST rows under `lua-admin`
     accepted; `slm gpu golden` UEFI-only; the C1 (e) clock caveat
     accepted). Read #1252's comments with `gh issue view 1252 --comments`
     (read-only).
  6. The Step 0 "Re-evaluate" decisions: D1-D4 in
     `sunset-3/step0-decisions.md`, plus D7 (E1 = the kexec weights pool
     only; `ForwardPath::PerOp` kept).
- ADR 0010 is marked superseded.

## Bar cells

| Cell | Requirement |
|---|---|
| P1.1 | Every item 1-6 above is stated, each with a source (symbol, file, issue, PR, commit or dated user decision). |
| P1.2 | **Code → ADR:** every decision the P2 code makes is stated in the ADR. Walk P2's diff: each kept arm, removed arm, unconditional gate, refusal detail (function names, place, preceding steps, message, halt), relabelled QEMU arm, kept invariant (SPAN/PAN, MPIDR skip, first-install double dispatch, USB address reuse) and kept item (local-handoff structs and validators, tegra_cpufreq, camrtc, BPMP, uart raw mode, watchdog disable, CLREX, DAIF). |
| P1.3 | **ADR → code:** nothing the ADR states is missing from, or contradicted by, the P2 code: every symbol, file, message text and order it names exists as stated at that sha. |
| P1.4 | ADR 0010's status says superseded by 0018 (body kept as history); the README index agrees; the ADR follows the format of the other ADRs. |

## Output

`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/critic/P1-r<N>.md`
