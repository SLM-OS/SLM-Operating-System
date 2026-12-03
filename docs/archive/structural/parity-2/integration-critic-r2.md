# Parity-2 integration critic, round 2 (blind) (#1252)

Re-judges the revised `verdict-draft.md` against `integration-critic.md`
(round 1). Same inputs and rules. Round 1's recounts stand and were not
repeated; only statements new to the revision were checked against the raw
captures and source.

## Judgment

The revision takes in all ten round 1 corrections, and nine are accurate.
**One figure is wrong, and the error came from round 1 of this critic**:
"each restart's first frame is 2 (9/9 starts)" in finding 3. The captures
show 6 of 6, not 9 of 9. One heading states more than the evidence does.
Nothing else new is unsupported.

## Table

| Item | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| R1-1 S27 / G5 named, owner-ruled | PASS | | Item 4: `Models: stubs`, `attempts 0, ok 0` on 2/2 boots, both gradings quoted, kexec column 🟡 (#1094) as parity-0 §3 row G5. `kernel/src/help.c:1183-1185` does name `EVICTION_MODELS=ON`. "`nvgpu cold check` 4 times": `check eviction: PASS` twice in each of `C3/boot-01.txt` and `boot-02.txt` | none |
| R1-2 Question 2 rewritten | PASS | | Finding 2 matches round 1: `Session::open` -> `PerOp` (`session.rs:281`), `forward_one` (`golden.rs:518-540`), no `choose_path`, neither arm runs the GPU program; UEFI per-op operator-library dispatch, kexec all-CPU; the #1338 / #1292 / #1145 link is marked a hypothesis; `slm launch` never picks PerOp on UEFI | none |
| R1-3 #1340 / N2 reported | PASS | | Item 5: nano-2 pass, nano-1 `rc=-35` on 3/3, both on warm resets, outside C4's bar, kexec column ❌ (parity-0 row N2, refused -21) | none |
| R1-4 Not-verified list | PASS | | G5, B13, usb0 from-board bulk, networking on a power-cycle boot, `telemetryd` / telnet, `slm gpu golden`, the G3 ruling and the C4 extract caveat are all listed | none |
| R1-5 Qwen is speed only | PASS | | "Speed only: no output check of the production GPU program ran" | none |
| R1-6 Warm reboots, 2 + 3 | PASS | | Not-verified section and the iperf3 bullet ("warm reboots", "cold-boot baseline") | none |
| R1-7 11 power-ups, 10 suite boots | PASS | | C1 note | none |
| R1-8 Image wording, `test.elf` identity | PASS | | Header paragraph; stamp `20261203070353` is the test build's | none |
| R1-9 C1 (d) by test and by suite | PASS | | C1 note: #1292 1/0; 3 of 10 against 0 of 10 | none |
| R1-10 C1 (e) clocks | PASS | | Report figures: 1728 MHz against 1344 MHz | none |
| New: finding 3, "each restart's first frame is 2 (9/9 starts)" | **FAIL** | method/evidence (round 1's error, copied) | Per boot there are three stream starts: first `csidiag` (full bring-up) reads `frame_id=2`; second `csidiag` (restart logged) reads `frame_id=2`; the Lua run (restart logged) has `i=1 ... frame_id=4` as its first recorded capture (`C4/boot-01.txt:1517`, `boot-02.txt:3052`, `boot-03.txt:2218`). So `frame_id=2` is 6 of 6 `csidiag` captures; the 3 Lua starts read 4 first. `sensor streaming restarted` appears 2 times per boot, 6 in all | Write: "every `csidiag` capture reads `frame_id=2` (6 of 6: three after a full bring-up, three after a logged restart); the Lua run's first capture after its restart reads 4 on 3 of 3 boots". The conclusion that the counter restarts with the stream is unchanged |
| New: finding 3 heading, "Blocker 3's expectation is stale" | FAIL (wording) | method/evidence | The dates and captures show the comment predates the restream and the counter restarts with the stream. Whether the comment or the behaviour is wrong is open (#1341), as the finding's own last sentence says | Heading: "Blocker 3's expectation rests on a comment older than the restream code" |
| New: finding 3, "makes every `csidiag` restart the stream" | PASS with a limit | | Shown for the second `csidiag` on 3/3 boots; the first is a full bring-up, not a restart | Optional: "makes a `csidiag` after an earlier capture restart the stream" |
| New: finding 1, "Item 5 (N2) is in the same class. Item 4 and B13 are not" | PASS | | parity-0 §3: N2 K = ❌, G5 K = 🟡, B13 K = ✅ | none |
| New: component table details | PASS | | C1 (b), (c), (d)-with-flag and restore, C4 steps 1, 2, 4, 5 and restore, C2 20/20 cold: all as the component critics and the round 1 recount have them | none |
| New: #1187 scope note | PASS | | "26 exit statuses; no fsck text on record" matches the C5 critic | none |
| Blockers 1-3 and the verdict | PASS | | unchanged from round 1 | none |

## Note on round 1

Round 1's Question 3 finding said "the first frame captured after a start
is 2 on all 9 observed starts". That was wrong: it counted the three Lua
starts, whose first recorded `frame_id` is 4. `integration-critic.md`
should be read with this correction; nothing else in it depends on the
figure.
