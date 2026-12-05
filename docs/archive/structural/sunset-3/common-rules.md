# Kexec sunset Phase 3: rules every builder follows

Epic #1252. Goal of the whole run: kexec boot is removed from Jetson Orin
Nano. Jetson boots UEFI-direct only, and every Jetson UEFI-direct and Pi 5
behaviour still matches the benchmark sha. x86-64 kexec is **out of scope**:
every x86 kexec / bzImage target, CI cell, script, linker script and doc
stays and still builds.

- **Benchmark sha:** `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`.
- **Decisions to apply:**
  `/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/step0-decisions.md`
  (D1-D6). Read it first. Where it and your brief disagree, it wins. Report
  the disagreement.
- **Inventory:** `docs/archive/structural/parity-0.md` §6 (and §3.3 for
  docs), at the benchmark sha. Line numbers there are at an older sha, so
  find each item by name.

## Branch and build

1. In your worktree: `git checkout -b <your branch> 2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`.
2. Put `/opt/arm-gnu-toolchain/bin` and `~/.cargo/bin` on `PATH`. Run every
   build or test under `nice -n 10`. Run builds in the background when they
   may exceed 10 minutes, and wait for them. Other builders share the
   machine.
3. Never run QEMU except through the Makefile targets (`make test`,
   `make test PLATFORM=X86_64`, `make test-qemu-uefi`, ...). They apply the
   memory and CPU caps. Kill only processes you started.
4. Use `git -C <path>` or absolute paths, not `cd <dir> && git ...` chains.
   Never use bare `git stash`.

## What you may and may not do

- Edit only the files your brief assigns to you. If you find something
  that needs changing outside your assignment, or a bug outside the
  inventory, **don't fix it**: list it under "Outside scope" in your final
  message, and the orchestrator files or routes it.
- No hardware, no labctl, no ssh to lab boards, no `gh` writes (no issues,
  PRs, comments, merges or workflow runs). You may `git push -u origin
  <your branch>` when done.
- Commit in logical steps, with descriptive messages that reference #1252.
  Never write "fix", "close" or "resolve" followed by an issue number (it
  would auto-close it). End every commit message with:

  ```
  Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
  Claude-Session: https://claude.ai/code/session_014Q9as12YPy9eBw8kcjajNi
  ```
- Writing style for docs and comments: no second person ("you/your"),
  plain and specific. Follow the root `CLAUDE.md` formatting rules (emoji
  status markers in TODO lists, aligned ASCII boxes).
- Keep every interface your brief names. Don't reformat or reorder code
  you don't otherwise change.

## Deliverables

- Your branch, pushed, with its head sha.
- The files your brief names as deliverables (a critic reads them).
- A final message to the orchestrator with: branch and head sha; each bar
  cell and the command output that shows it (pass counts, exit codes; paste
  the summary lines, not whole logs); every deviation from the brief or
  from step0-decisions.md and why; and "Outside scope" findings.
  A critic grades your work blind: say what you did, and don't grade it
  yourself.
