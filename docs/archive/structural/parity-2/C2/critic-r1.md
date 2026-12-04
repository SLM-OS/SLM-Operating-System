# C2 critic, round 1 (blind)

Inputs read: `C2/tables.md`, `boot-test-results.txt`, `power-ups.tsv`,
`esp-transactions.tsv`, `before-check.txt`, `esp-01-check.txt`, `esp-02-deploy.txt`,
`C1/after-check.txt`, the raw captures under `~/slmos-ref/derivatives/parity-2/C2/`
(and their originals under `/var/lib/labctl/output/parity-2-C2-call1..7/`), the image
directory `~/slmos-ref/derivatives/parity-2/images/`, and `scripts/jetson-uefi-deploy.sh`
(for the meaning of the `esp:` lines). Not read: `parity-2.md`, any `brief.md`.

## Verdict

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| reach: 20/20 cold power-on boots of `production.bin` reach `slmos>` | PASS | n/a | 20 capture files (`run-01.txt` + 19 `bt-call<k>/run_0<j>.txt`), each with one `MB1 (version` line, `Boot-mode : Coldboot`, `rst_source: 0x0, rst_level: 0x0`, the banner `SLM-OS v0.4.0 build 20261203065925 (23786ed9)` (`run-01.txt:1067`, e.g. `bt-call7/run_01.txt:1066`), `Boot source: UEFI-direct (EFI stub)` (`run-01.txt:1072`) and a final `slmos>` line (`run-01.txt:1420`; lines 1418-1419 in the others). `boot-test-results.txt:14-16, 28-30, 42-44, 56-58, 70-72, 84-86, 98`: 19 PASS lines in 7 calls of 3,3,3,3,3,3,1; no "Stopped:". Deploy before run 1: `esp-02-deploy.txt:5` `esp: EFI/SLMOS/SLMOS.efi sha256=d4f4b91589f93531`, finished 09:30:20Z (line 8); `sha256sum production.bin` = `d4f4b915...a994`. | none |
| #1329 evidence: every power-up after an SD Linux `systemctl poweroff` recorded with off time and outcome | PASS | n/a (one evidence gap noted, not blocking) | `power-ups.tsv:2` and `tables.md:79`: one such power-up (run 1), off 15 s, firmware output, reached `slmos>`. Outcome confirmed by `run-01.txt:1` (1419 lines, 43.9 s), `:3` (MB1), `:1420` (`slmos>`). That it is the only one: the other 19 are `boot_test` power cycles (`power-ups.tsv:3-21`), consecutive in time with no room for an SD Linux boot. SD Linux as the preceding state: `before-check.txt:4` `BootCurrent: 0001` at 09:29:51Z and the deploy over ssh finishing 09:30:20Z. | Optional: the poweroff send time (09:30:42Z), ping-stop time (09:30:52Z), the power-cut time (stated as an estimate) and the 15 s off time are the builder's record only; no raw transcript of the ssh `systemctl poweroff`, the ping watch or the `power_cycle` result is among the captures. If the #1329 row is to carry weight beyond "not silent", save those tool outputs next to `run-01.txt` on the next such power-up. |

## Recomputed counts (from the raw captures)

- Capture files: 20 (1 + 3+3+3+3+3+3+1). All 20 distinct (no duplicate md5). The 19
  `bt-call*` copies are byte-identical to `/var/lib/labctl/output/parity-2-C2-call<k>/`
  (`diff -rq` clean), and those directories hold exactly 19 files; no other directory
  under `/var/lib/labctl/output` changed between 01:25 and 02:00 PST, so there is no
  sign of an extra or replaced boot_test call.
- Reached `slmos>` (line starting `slmos>`): 20/20. Builder: 20/20. Agree.
- Banner `SLM-OS v0.4.0 build 20261203065925 (23786ed9)`: 20/20, no `-dirty`, no
  other build stamp in any capture. `strings production.bin` shows the same banner;
  PROVENANCE.md gives sshd.bin and test.bin different stamps (070115, 070353), so the
  stamp identifies the image. `kernel status` after run 1 (`run-01.txt`, last block)
  and after run 20 (`boot-test-results.txt:106`): `sha 23786ed9`, build 20261203065925.
- Cold power-on: `I> MB1 (version` 20/20 (once per file); `Boot-mode : Coldboot` in
  all 20 (two lines per file, 40 total); `rst_source: 0x0, rst_level: 0x0` 20/20.
- Boot path: `Boot source: UEFI-direct (EFI stub)` and `prerelocated flag: 2` 20/20.
- `[ERROR]` 0, `[FAIL]` 0, `[WARN]` 0, `panic` 0 in all 20. `L4TLauncher` and
  `Unhandled Exception`: 0 in the 19 boot_test files; 1 each in `run-01.txt`, both on
  line 1 (the capture header's own pattern text). Agrees with `tables.md:60-73`.
  Run 1 scan: `fault` 5, `exception` 1, `synchronous` 1, as tabled.
- Line counts: 1417-1418 for the 19 (`wc -l`), 1428 for `run-01.txt`. Agree.
- boot_test: 7 calls, 3+3+3+3+3+3+1 = 19 PASS, 0 FAIL, largest call 3. Reported boot
  times 41.9-44.1 s. Per-run file mtimes match the "files written" times in
  `boot-test-results.txt` and are 62-63 s apart inside a call (about 43 s boot plus
  about 19 s, consistent with a 15 s off time), 83-93 s across calls.
- Time order: check 09:29:51Z, deploy 09:30:17-09:30:20Z, run 1 capture file written
  09:32:26Z (`kernel status` 09:32:16Z), first boot_test file 09:34:11Z, last
  09:55:26Z. The deploy precedes every boot.
- ESP: `before-check.txt:2-8` identical to `C1/after-check.txt:2-8` (`SLMOS.efi`
  9193472 bytes `e639471193f089e7`, BootOrder `0009,0001,...`). Deploy: backup
  `e639471193f089e7` to `SLMOS.efi.prev`, new `SLMOS.efi` `d4f4b91589f93531` read back
  from a fresh mount, fsck clean before and after, exit 0. 2 transactions, as tabled.

## Notes (not affecting the verdicts)

- The `esp-*.txt` files carry builder-added `#` header and exit lines; the `esp:` /
  `efi:` lines match the script's output formats (`jetson-uefi-deploy.sh:345-348,
  384, 411-412`).
- Run 1's 43.9 s is measured from capture start and the boot_test times from
  boot_test's own capture start; the "power-on" column in `tables.md` is derived, as
  the table says. No bar cell depends on these times.
- The 15 s off time for all 20 power-ups is labctl's setting as stated by the builder;
  the captures corroborate it only indirectly (inter-run spacing).
- Only about 7 s separated ping stopping from the power cut before run 1 (builder's
  figure); the board still printed firmware output and booted, which is what the
  #1329 row records.
