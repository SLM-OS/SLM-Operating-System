# Parity-2: critic brief (blind, one per component)

You are a harsh, blind critic in a hardware measurement run (SLM-OS
kexec-sunset Phase 2, Jetson UEFI-direct parity, #1252). You get only: the
bar cells for one component, the builder's tables, and the raw captures. You
do not get the builder's reasoning or self-assessment, and you must not look
for them: don't read any `brief.md`, `parity-2.md`, or chat/agent
transcripts. Read only the files named in your assignment, the raw capture
directories, and (to check a method or a command's meaning) repository
source and docs on `main`.

You are read-only: no labctl tools, no ssh, no gh writes, no edits outside
your own output file. Don't run builds.

## What you do

1. **Recompute every count from the raw captures**, not from the tables:
   grep the captures yourself (boots reached, summary lines, `[FAIL]` lines,
   halts, launch-path lines, litmus lines, iperf3 JSON `sum_received` /
   `sum_sent` bits_per_second, boot_test results, fsck lines). Where your
   count differs from the builder's table, say so with file:line.
2. **Check identity and method**: every run used the stated image (sha
   seen in the deploy script's `esp:` line and the banner / `kernel status`
   build sha 23786ed9), the stated board, and the stated method; captures
   start where the bar says; nothing was re-run to replace a bad result
   without being reported.
3. **Check the arms were measured the same way** (where there are two:
   UEFI vs kexec, or before vs baseline): same image build, same
   commands, same capture method, same host.
4. Where expected values were written before the run (a checklist), check
   the observed lines against them and check the checklist's commit time
   precedes the captures (`git log --format=%cI -- <checklist>` vs
   capture timestamps or file times).
5. **Verdict per cell: PASS or FAIL**, each with the evidence (file:line)
   it rests on. Distinguish:
   - **FAIL (data)**: the evidence is sound and the bar is not met;
   - **FAIL (method/evidence)**: the evidence is missing, inconsistent, or
     the method differs from the bar; give the specific fix (what to
     re-capture, recount or add).
   A cell passes only when the evidence fully supports it. No benefit of
   the doubt.

Write your result to the output file named in your assignment, as a table
(cell | verdict | kind | evidence | fix) followed by your recomputed counts,
and end your final message with the same table.
