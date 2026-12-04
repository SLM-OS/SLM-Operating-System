# R2 blind critic, round 1 (#1339 `slm xload`, parity row B13)

Inputs read: `2b/critic-brief.md`, `2b/checklists.md` (§R2, Amendment 1),
`2b/R2/tables.md`, `2b/images/build-summary.txt`, `2b/scripts/r2-xload.sh`,
`2b/scripts/rawtcp.py`, `scripts/tools/slm-xload.py`, `kernel/src/main.c`,
`kernel/src/slm_shell.c`, `kernel/tests/test_slm_shell.c`,
`cmake/gen_build_info.cmake`, the raw captures under
`~/slmos-ref/derivatives/parity-2b/R2/` and `R3/boot-01.txt`,
`R3/boot-02.txt`, `R3/boot-0{1,2}-cmds.txt`, `R3/esp-deploy.txt`, and a
read-only `gh issue view 1339`. Every number below was recomputed from the
raw files.

## Verdict

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| R2.1 xload completes, UEFI boot 1 | PASS | data | 3 of 5 exit 0 with `SLM-XLOAD done received=773280` and `[slm] loaded handle=0`: `uefi-01-xload-1.txt:3-4,6`, `-4.txt:3-4,6`, `-5.txt:3-4,6`. Attempts 2 and 3 exit 124, no done line: `uefi-01-xload-2.txt:3-4`, `-3.txt:3-4`. Bar is "at least one". | None. |
| R2.1 xload completes, UEFI boot 2 | PASS | data | 4 of 5 exit 0 with both literals: `uefi-02-xload-1.txt`, `-2.txt`, `-3.txt`, `-5.txt` (lines 3-4, 6). Attempt 4 exit 124: `uefi-02-xload-4.txt:3-4`. | None. |
| R2.2 model loads, UEFI boot 1 | PASS | data | `Loaded SLMs (1):` and a row `0 qwen2 266 0 tiny<k>` for k = 1..5, including after both hangs: `uefi-01-list-{1..5}.txt:8,11`. | None. |
| R2.2 model loads, UEFI boot 2 | PASS | data | Same, k = 1..5, including after the hang: `uefi-02-list-{1..5}.txt:8,11`. | None. |
| R2.3 short generation, UEFI boot 1 | PASS | data | `uefi-01-launch.txt:8` `[slm] session=0 backend=GPU program(launches=33 barriers=24 batch=64 arena=0MB weights=4KB) ...`; `uefi-01-prompt.txt:8-10` text, `[slm] ttft=1 ms  decode=3441.630 tok/s  total=3 ms tokens=8 bytes=12 stop=max`, `slmos>`; `uefi-01-close.txt:8` `Closed session 0`. | Correct the tables' note on the path line (finding 1). |
| R2.3 short generation, UEFI boot 2 | PASS | data | `uefi-02-launch.txt:8` same backend line; `uefi-02-prompt.txt:8-10` text, `decode=3321.490 tok/s ... tokens=8 bytes=12 stop=max`, `slmos>`; `uefi-02-close.txt:8`. | Same. |
| R2.4 unload, UEFI boots 1 and 2 (not in the bar) | PASS | data | `Unloaded SLM handle 0` in all 10 `uefi-0{1,2}-unload-{1..5}.txt:8`. | None. |
| Bar (operator's and checklist's): both UEFI boots complete, load, generate | PASS | data | The six cells above. | None. |
| Classification: boot-agnostic, not a parity item; comment on #1339, left open | PASS | data | Hang (exit 124, no done line, model then listed) on UEFI 3 of 10 and on kexec 1 of 5 (`kexec-01-xload-4.txt:3-4`, `kexec-01-list-4.txt:8,11`), same signature on both. #1339 is OPEN with one comment, issuecomment-7401440959, 2026-12-04T04:37:07Z, stating the result. | Add the missing kexec image sha capture or drop the claim (finding 2). |

No cell fails. Four findings need a correction in `tables.md`; none changes
a verdict.

## Recomputed numbers

Fixture: `scripts/fixtures/slm/tiny_qwen2.gguf`, 773,280 B, sha256
`32ed6cfd...a8fe4247`, recomputed from the worktree; equal to all three
`<boot>-fixture.sha256` files. `scripts/tools/slm-xload.py` is unchanged
between 94f8d160 and the worktree HEAD.

| Boot | k | Start / end (UTC, last line of `-xload-<k>.txt`) | Exit | Done line | Line after `ready` | `slm list` | `slm unload` |
|---|---|---|---|---|---|---|---|
| uefi-01 | 1 | 04:09:12 / 04:09:13 | 0 | yes | done, loaded handle=0 | (1) tiny1 | ok |
| uefi-01 | 2 | 04:09:13 / 04:11:13 | 124 | no | `kernel: slmos>` | (1) tiny2 | ok |
| uefi-01 | 3 | 04:11:13 / 04:13:13 | 124 | no | `kernel: slmos>` | (1) tiny3 | ok |
| uefi-01 | 4 | 04:13:13 / 04:13:13 | 0 | yes | done, loaded handle=0 | (1) tiny4 | ok |
| uefi-01 | 5 | 04:13:13 / 04:13:13 | 0 | yes | done, loaded handle=0 | (1) tiny5 | ok |
| uefi-02 | 1 | 04:27:27 / 04:27:28 | 0 | yes | done, loaded handle=0 | (1) tiny1 | ok |
| uefi-02 | 2 | 04:27:28 / 04:27:28 | 0 | yes | done, loaded handle=0 | (1) tiny2 | ok |
| uefi-02 | 3 | 04:27:28 / 04:27:28 | 0 | yes | done, loaded handle=0 | (1) tiny3 | ok |
| uefi-02 | 4 | 04:27:28 / 04:29:28 | 124 | no | `kernel: slmos>` | (1) tiny4 | ok |
| uefi-02 | 5 | 04:29:29 / 04:29:29 | 0 | yes | done, loaded handle=0 | (1) tiny5 | ok |
| kexec-01 | 1 | 04:34:22 / 04:34:22 | 0 | yes | done, loaded handle=0 | (1) tiny1 | ok |
| kexec-01 | 2 | 04:34:23 / 04:34:23 | 0 | yes | done, loaded handle=0 | (1) tiny2 | ok |
| kexec-01 | 3 | 04:34:23 / 04:34:24 | 0 | yes | done, loaded handle=0 | (1) tiny3 | ok |
| kexec-01 | 4 | 04:34:24 / 04:36:24 | 124 | no | `kernel: slmos>` | (1) tiny4 | ok |
| kexec-01 | 5 | 04:36:24 / 04:36:24 | 0 | yes | done, loaded handle=0 | (1) tiny5 | ok |

Hangs: uefi-01 2 of 5, uefi-02 1 of 5, kexec-01 1 of 5; total 4 of 15.
These match the builder's table. Every hang ran exactly 120 s (the
`timeout`), and none printed a Python traceback. File mtimes agree with the
recorded end times. No attempt was repeated or replaced: each boot has
exactly five `-xload-<k>.txt` files in sequence.

Generation (attempt 5):

| Boot | Session line | Stats line | Text bytes |
|---|---|---|---|
| uefi-01 | `session=0 backend=GPU program(launches=33 barriers=24 batch=64 arena=0MB weights=4KB)` | `ttft=1 ms decode=3441.630 tok/s total=3 ms tokens=8 bytes=12 stop=max` | `;.\x1a` U+FFFD `\xd0\x9b` U+FFFD `K` |
| uefi-02 | same | `ttft=1 ms decode=3321.490 tok/s total=3 ms tokens=8 bytes=12 stop=max` | identical to uefi-01 |
| kexec-01 | `session=0 backend=CPU(no GPU ops available)` | `ttft=267 ms decode=316.089 tok/s total=290 ms tokens=8 bytes=14 stop=max` | `;.\x1a` U+FFFD `\xd1\x94` U+FFFD U+FFFD |

## Identity and method

- **UEFI image.** `R3/esp-deploy.txt:4` `EFI/SLMOS/SLMOS.efi
  sha256=b7841fae71d39ec5`, equal to `sshd.bin` in
  `images/build-summary.txt`.
- **UEFI boots.** `R3/boot-01.txt:5,424` and `R3/boot-02.txt:5,424`
  `Boot-mode : Coldboot`; `:1067` `SLM-OS v0.4.0 build 20261204034434
  (94f8d160)`; `:1072` `Boot source: UEFI-direct (EFI stub)`; eth0 bound
  192.168.4.93 (`boot-01.txt:1432`, `boot-02.txt:1431`), the address the
  UEFI xload files name.
- **Kexec boot.** `R2/kexec-01.txt:12` `kexec_core: Starting new kernel`;
  `:16` `build 20261204034434 (94f8d160)`; `:21` `Boot source: direct load`
  (the non-UEFI branch of `kernel/src/main.c:308-309`); `:233` `rj45: kexec
  boot ... (rc=-21)`; `:355` usb0 bound 192.168.4.5, the address the kexec
  xload files name.
- **Same build on both arms.** The banner stamp and sha are identical on
  all three boots. `SLMOS_BUILD_STAMP` is regenerated on every build
  (`cmake/gen_build_info.cmake`, `make test-build-stamp`), and 03:44:34Z
  falls inside the build window in `build-summary.txt` (03:42:12Z to
  03:49:10Z), after `production` and consistent with `sshd` as the second
  of four builds. The `.bin` and `.elf` are therefore one build.
- **Same commands, host and capture method on both arms.** `r2-xload.sh`
  ran unchanged with tags `uefi-01`, `uefi-02`, `kexec-01`. The only
  difference is the interface (eth0 on UEFI, usb0 on kexec), which
  Amendment 1 states.
- **Pre-registration.** `checklists.md` committed in be0d04d1 at
  2026-12-04T00:05:21Z; Amendment 1 in 14553c2c at 2026-12-04T03:49:50Z.
  The first R2 capture is 04:09:12Z, the R3 boot-01 capture about 04:01Z
  and the ESP deploy about 03:59Z. Both commits precede every capture they
  govern, and `checklists.md` has no uncommitted change.

## The builder's explanation of the hang, checked against the client

Supported by the source.

- `slm-xload.py:234` `recv_until(sock, b"SLM-XLOAD done", ...)` returns
  only when the needle is in its buffer (`:76-77`); otherwise it raises
  `TimeoutError` or `EOFError`, which nothing catches at that call, so a
  traceback would appear in the capture (stderr is redirected into it).
  None does.
- `:235-236` print the last line of that stripped buffer. On a normal run
  the last line is the done line. On every hung run the printed line is
  `kernel: slmos>`, so the same buffer already held the done line, the
  load banner and the prompt.
- `recv_until` keeps no buffer between calls (docstring `:55-63` names the
  hazard), so `:242` `recv_until(sock, b"slmos>", timeout=args.load_timeout)`
  waits for a prompt already consumed, up to 600 s, and `timeout 120` ends
  it with exit 124.
- Kernel side: `slm_shell.c:516` prints the done line and `:530` the load
  banner; `slm list` after each hang shows the model and the next attempt
  loads at handle 0. The board completed every one of the 15 uploads.

The hang is a host client defect and matches the title of #1339 ("hangs
after a successful upload when done, loaded and prompt arrive in one
recv").

## Findings (corrections to `tables.md`, no verdict change)

1. **The note on the path line is wrong.** `tables.md:60-62` says a
   "console-only `[slm-launch-path]` line was not captured (the shell ran
   over TCP, not serial)". That line is printed only by the test kernel
   (`kernel/tests/test_slm_shell.c:394`, `docs/testing.md:232`); an `sshd`
   image never prints it, on serial or TCP. The path evidence for R2.3 is
   the `backend=` field alone, which `slm_shell.c:661-662` prints as
   `GPU program(...)` only when the session's path is `SLM_PATH_PROGRAM`.
   Fix: replace the sentence with that statement.
2. **No raw capture backs "sha256 checked on SD Linux after scp + sync"**
   for `sshd.elf` 1a08c14efb0a8547 (`tables.md`, Boots table).
   `kexec-01.txt` has no sha line, and the scp, `sha256sum` and
   `slmos-kexec` invocation are not in the evidence directory. Identity
   still holds through the banner stamp. Fix: add the SD Linux transcript
   to `R2/`, or reword to "identity by banner build stamp; the sha256 check
   was not captured".
3. **Undeclared method deviation.** The checklist header says every shell
   command goes through labctl `serial_send`; R2's `slm list`, `launch`,
   `prompt`, `close` and `unload` went through `rawtcp.py` to port 2323.
   Amendment 1 does not cover it. The transcripts are complete and the
   method is the same on both arms, so no cell depends on it, but no serial
   capture covers the xload windows on any boot (`boot-0{1,2}.txt` and
   `kexec-01.txt` stop at DHCP bound), so console-only output during the
   hangs was not recorded. Fix: state the deviation in `tables.md`.
4. **Order against Amendment 1.** The amendment puts the UEFI attempts
   "after every R3 step on that boot". On both boots they ran before R3.12
   (`iperf3d stop`): `R3/boot-01-cmds.txt` and `R3/boot-02-cmds.txt` show
   the R2 window before the R3.12 entry, so iperf3d was still listening
   during the UEFI attempts. Fix: state it.

## Observations outside the bar

- **The kexec arm did not generate on the GPU.** Kexec launched with
  `backend=CPU(no GPU ops available)` where UEFI launched `GPU program`.
  The generation step therefore ran on different backends on the two arms.
  This is a kexec shortfall and does not affect the UEFI bar or the hang
  classification.
- **The generated text differs between arms** from the fifth byte
  (`\xd0\x9b ... K`, 12 bytes on UEFI GPU; `\xd1\x94 ...`, 14 bytes on
  kexec CPU) with the same seed and sampler. The two UEFI boots are
  byte-identical to each other. The checklist only requires that text and
  a tok/s line come back, and the fixture has random weights, so this is
  recorded and not graded.
- **`uefi-01-summary.txt` is a hand copy** of the script's output (its own
  header says so). Nothing was graded from it; the per-attempt files are
  the evidence.
- **The fixture makes the hang likelier than a real model would.** It
  loads in well under a second, so the done line, banner and prompt
  coalesce readily. The reproduction rate here (4 of 15) says nothing
  about the rate with a model that takes seconds to load.
