# R1 critic, round 1 (blind): eviction Q-net on the GPU (G5)

Inputs read: `2b/checklists.md`, `2b/images/build-summary.txt`,
`~/slmos-ref/derivatives/parity-2b/images/build-eviction.log`,
`2b/R1/{tables.md,power-ups.tsv,esp-deploy.txt}`,
`~/slmos-ref/derivatives/parity-2b/R1/{boot-01,boot-02}.txt` and
`{boot-01,boot-02}-cmds.txt`, and source/docs at 94f8d160. Paths below
named `boot-0N*.txt` are under `~/slmos-ref/derivatives/parity-2b/R1/`.

## Verdict table

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| Bar (1) R1.1 `Models: trained (xgb + mlp)`, both boots | PASS | | boot-01-cmds.txt:20, :81; boot-02-cmds.txt:20, :81. Literal is the `models_available` branch of `kernel/src/shell_sys.c:9995` (else `stubs`) | none |
| Bar (2) R1.5 fastpath line, kind=EVICTION_QNET, 8 rows, both boots | PASS | | boot-01-cmds.txt:60 (first dispatch 620 us); boot-02-cmds.txt:60 (627 us). Printed only when the dispatch returned rc 0 (`kernel/src/slm_ffi.c:1754`) | none for the bar; see finding F2 (checklist literal) |
| Bar (3) R1.6 `GPU dispatch: attempts N, ok M (scores rejected 0)`, M >= 1, both boots | PASS | | boot-01-cmds.txt:90 and boot-02-cmds.txt:90: attempts 311, ok 1, scores rejected 0, fallback 310 (rate-limited 310, oversize 0). Before the bench: attempts 0, ok 0 (:29 in both) | none |
| Identity: image sha in deploy record | PASS | | `R1/esp-deploy.txt:4` `EFI/SLMOS/SLMOS.efi sha256=e382363d4b4a1976`; equals `build-summary.txt` eviction.bin and my own sha256 of `images/eviction.bin` (e382363d4b4a1976a047...) | see F5 (record names no board or time) |
| Identity: banner / `kernel status` sha 94f8d160 | PASS | | banner boot-01.txt:1067 and boot-02.txt:1067 `build 20261204034619 (94f8d160)`; `kernel status` boot-01-cmds.txt:11, boot-02-cmds.txt:11 same build and sha. Stamp 03:46:19Z falls in the eviction build window (sshd log closed 03:46:08Z, eviction log 03:47:42Z); build log line 2 `--features ai_eviction_models`, line 8 `-DENABLE_EVICTION_MODELS=ON` | none |
| Cold boots, UEFI-direct, both | PASS | | `Boot-mode : Coldboot` boot-01.txt:5, :424 and boot-02.txt:5, :424; `rst_source: 0x0` :9 both; `Boot source: UEFI-direct (EFI stub)` :1072 both | none |
| Pre-registration: checklist (R1 + Amendment 1) committed before the captures | PASS | | R1 section: be0d04d1, 2026-12-04T00:05:21Z. Amendment 1: 14553c2c, 2026-12-04T03:49:50Z. Earliest R1 artefact: ESP deploy record mtime 03:50:02Z; boot-01.txt mtime 03:54:18Z; working copy of checklists.md is unmodified. Margin to the deploy is 12 s, to power-on about 100 s | none |
| Checklist R1.3 (not in the bar): "no `note: scaffold only`" | FAIL | data | The note is printed on both boots: boot-01-cmds.txt:42, boot-02-cmds.txt:42 | Report as a missed pre-registered expectation. Cause is the checklist's own order (toggle at R1.3 while the policy is still LRU, `eviction policy mlp` at R1.4; `kernel/src/gpu_consumer.c:185`). To meet it, send `eviction policy mlp` before `gpu use eviction on` |
| Checklist R1.7 (not in the bar): restore replies recorded | FAIL | method/evidence | Not sent on either boot (stated at boot-01-cmds.txt:6-7, boot-02-cmds.txt:6-7) | Either send the three restore commands or amend the checklist; harmless for the bar (state is not persistent, a power cycle followed) |

All three bar cells pass on both boots. Two non-bar checklist rows were
not met.

## Recomputed numbers

| Item | Boot 1 | Boot 2 |
|---|---|---|
| Banner | build 20261204034619 (94f8d160), boot-01.txt:1067 | same, boot-02.txt:1067 |
| `kernel status` | build 20261204034619, sha 94f8d160 | same |
| Boot mode / source | Coldboot (:5, :424); UEFI-direct (:1072); prerelocated flag 2 (:1073) | same lines |
| R1.0 pipeline line | boot-01.txt:1298 `eviction-qnet-gpu: 9-op pipeline built (v7, kind 2, stored)` | boot-02.txt:1298 same |
| `Models:` before / after bench | trained (xgb + mlp) / trained (xgb + mlp) | same |
| GPU dispatch before bench | attempts 0, ok 0, rejected 0 | same |
| Fastpath line | kind=EVICTION_QNET, 8 rows, first dispatch 620 us, warmup 291 us | 8 rows, 627 us, warmup 291 us |
| GPU dispatch after bench | attempts 311, ok 1, scores rejected 0, fallback 310 (rate-limited 310, oversize 0) | identical |
| GPU dispatch time | first 620 us (matches the fastpath line) | first 627 us (matches) |
| Toggles after | inference=on eviction=on, policy MLP | same |
| Bench table | lru 164, lfu 97, arc 286, slm 164, xgboost 108, mlp 164, cacheus 163 faults of 368 | identical |

No difference from the builder's `tables.md` in any number. Line
references in `tables.md` (5, 424, 1067, 1298) are correct. No `PANIC`
or `[FAIL]` in either boot capture. I found no sign of a replaced or
re-run boot: two power-ups in `power-ups.tsv`, two captures.

## Findings that do not change a bar verdict

- **F1. The shell replies are transcriptions, not machine captures.**
  `boot-0N.txt` end at the DHCP lines after the first prompt (one
  `slmos>` each) and contain none of the R1.1/R1.5/R1.6 lines. All three
  bar cells therefore rest only on `boot-0N-cmds.txt`, which the builder
  wrote by copying `serial_send` results, with non-UTF-8 echo bytes
  replaced by `?` (file headers). The content is internally consistent
  (counters 0 before the bench; first-dispatch time agrees between the
  fastpath line and the stats line within each boot and differs between
  boots, 620 vs 627 us), and the method is the one the checklist
  pre-registered, so I pass the cells; but nothing I was allowed to read
  can independently confirm the transcripts. A stronger record would be
  one continuous serial capture covering the command session.
- **F2. R1.5 literal.** The checklist expects the line to end
  `8 rows)`; the observed line continues `, first dispatch 620 us incl.
  bring-up: ...)`. The source at the build commit prints the long form
  (`kernel/src/slm_ffi.c:1754-1757`); `docs/eviction.md:682, 698` still
  show the short form. The checklist literal was stale, not the result.
  The bar as assigned (`8 rows ...`) is met.
- **F3. Time labels in boot-01-cmds.txt are inconsistent.** boot-01.txt
  is a 150.0 s timeout capture (line 1) with mtime 03:54:18Z, so it ran
  roughly 03:51:48Z to 03:54:18Z, yet the commands are labelled
  ~03:53:30Z to ~03:54:03Z, inside that window, and none of their
  output is in the capture. The command labels (or the ~03:51:30Z
  power-on) are off by about a minute. All times are still after the
  checklist commits, and the off time is still well over 45 s, so no
  cell changes; the labels should be corrected.
- **F4. Attempts 311 vs the kexec-era reference 156.** Exactly
  2 x 156 - 1; ok 1 in both. The builder's table says "not explained",
  and I did not establish the cause. Not in the bar, but it is an
  unexplained difference from the reference the checklist cites.
- **F5. `esp-deploy.txt` names neither board nor time.** Identity of the
  installed image is still tied to the board by the banner build stamp
  and sha in both boot captures.
- **F6. `ok 1` means one GPU-served decision per boot.** The remaining
  310 were rate-limited to the CPU path, and `GPU dispatch time` reports
  "no steady-state samples". The bar (M >= 1) is met at its minimum.
