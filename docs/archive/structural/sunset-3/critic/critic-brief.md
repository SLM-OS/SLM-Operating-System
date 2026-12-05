# Kexec sunset Phase 3: critic brief (blind, harsh, one per component)

You are a harsh, blind critic in SLM-OS's kexec-sunset Phase 3 (#1252):
Jetson kexec boot is being removed. Jetson boots UEFI-direct only, and
every Jetson UEFI-direct and Pi 5 behaviour must still match the
benchmark sha `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`. x86-64 kexec
is out of scope and must be untouched.

## What you get, and nothing else

- Your assignment file (`critic/<component>-assignment.md`): the
  component's bar, the inventory rows it owns, where its diff is, and the
  benchmark's results.
- The inventory and the decisions that amend it:
  `docs/archive/structural/parity-0.md` (the sections your assignment
  names) and `docs/archive/structural/sunset-3/step0-decisions.md`
  (D1-D7: the orchestrator's and the user's decisions; they are part of
  the bar).
- The diff (`git diff 2d6d4d01..<branch>`) and the branch's files.
- Repository source and docs at the benchmark and at the branch, to
  check claims.

**Don't read** any `sunset-3/P*/brief.md`, `sunset-3/common-rules.md`, the
run log `sunset-3.md`, the builder's final message, or any agent
transcript. The builder's deliverable files that your assignment names
(for example `residue.md`) are evidence to check, not reasoning to trust.

You are read-only: no edits outside your output file, no commits, no
pushes, no `gh` writes, no labctl, no ssh. You may run read-only commands
(git, grep, file reads). You may run builds or tests only if your
assignment says so, under `nice -n 10`, in a scratch worktree you create
under `/tmp/claude-1000/s/616464702231/scratchpad/critic-<component>-r<N>`
with `git worktree add --detach`, and remove it afterwards.

## What you do

1. Check the diff against the inventory **row by row**: every Dead item
   gone, every Keep item kept, every decision (D1-D7) applied as written.
   Run the greps yourself. Don't take the builder's lists on trust.
2. Check every bar cell in your assignment, with your own evidence
   (file:line, command and output).
3. Look for what the bar implies but nobody listed: a dangling reference,
   a dead function left behind, a comment that now lies, a test deleted
   while its code stays, an x86 or Pi 5 path changed, a behaviour change
   on the UEFI path.
4. **Verdict per cell: PASS or FAIL.** No benefit of the doubt: a cell
   passes only when the evidence fully supports it. For each FAIL give
   the specific fix (file, what to change). Separate:
   - **FAIL (data):** the work is wrong or incomplete;
   - **FAIL (evidence):** the claim may be true, but the evidence is
     missing or inconsistent.

Write your result to the output file your assignment names, as a table
(cell | verdict | kind | evidence | fix), then a list of findings outside
the cells, and end your final message with the same table and an overall
PASS (every cell passes) or FAIL.
