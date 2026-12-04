# Kexec sunset, Phase 3 entry: last kexec reference captures (#1252)

Run log, 2026-12-04. This is a measurement run. The only code change is the
diagnostic PR #1350 (Step 1); every other defect found was filed, not fixed.
These are the last kexec measurements the project can take: once Phase 3
removes kexec, nothing here can be measured again on the kexec path.

Background:
- #1252's verdict comment (issuecomment-7404272655) and its Phase 3 entry list;
- `docs/archive/structural/parity-2.md` (Phase 2 and Phase 2b);
- issues #1204, #1335, #1344 and #1145; PR #1345.

## Verdict

**Ready for Phase 3** (2026-12-04). No entry item blocks it:

- K1 (#1204) was report only and is commented on #1204. At an equal 1344
  MHz clock, UEFI cross-cluster litmus rows take 0.763 times as long as
  kexec's.
- K2 is not a parity blocker under the ruling rule: 1 success on each of the
  4 boots, every fallback rate-limited by design (50 ms window).
- K3: usb0 retransmits on both paths, and more on kexec (3.2-3.8 %) than on
  UEFI (2.7 %) at the same clock. Not a UEFI regression; commented on
  #1335.
- K4: every row passes on both production boots after #1345 (MNIST, cold
  check, sched GPU dispatch, Qwen decode 53.685-53.802 tok/s, outcheck
  identical).
- K5: jetson-nano-1 on UEFI-direct. C1 (a) passes on 5 of 5 suite boots,
  and boot_test reaches `slmos>` on 10 of 10.
- Step 0: #1344's pre-v7 path is kexec-only, so it is not an entry item.

The blind critic (Fable, 2 rounds) confirmed every
number except a mislabelled K3 throughput column, now fixed. Its dissent is
below. New issue from the run: #1351 (TCP shell after a litmus run), on
both paths, not a parity item.

## Step 0 and Step 1

| Item | Result |
|---|---|
| PR #1348 (parity-2b log) | merged 2026-12-04 07:24Z (1a334332) |
| New issue "Hybrid ops fall back to the CPU silently" | **#1349** (P2, `sub:gpu`) |
| #1344 caller trace | **kexec-only.** The pre-v7 branch in `ga10b_bringup_launch_kernel` runs only with a v5/v6 handoff written by a Linux launcher before kexec. Nothing reachable after a UEFI-direct boot gets there. Labelled `kexec-sunset`, with the call sites commented on #1344; it stays P2 and is not an entry item. |
| Step 1 diagnostic PR | **#1350**, squash-merged as 2d6d4d01. It adds `coherency litmus [scale] rowtime` (one `ROWT pat= cpus= class= us=` line per row and a `# rowtime:` clock header) and the Jetson-only `cpu ndiv <n>` (writes every core's NDIV, within 9-135). `make test` passed on the head (a #1230 intermittent on the first run, a clean rerun). The default suite output is unchanged: 0 ROWT lines, and `cap.rowt == 0` is asserted. |
| Eviction fallback counters | Not added: `eviction stats` already splits fallbacks into rate-limited, oversize and the rest (`kernel/src/slm_ffi.c:503-588`). |

## Images (main 2d6d4d01, built 2026-12-04 07:49-07:54Z)

| Image | Build | File | sha256 (prefix) | Used for |
|---|---|---|---|---|
| production | `make kernel PLATFORM=JETSON_ORIN_NANO` | `production.bin` | `609e9465b80ebc83` | K4 (build 20261204075020) |
| production ELF | same | `production.elf` | `da172d7baa16de39` | not booted |
| eviction + diagnostics | `make kernel PLATFORM=JETSON_ORIN_NANO EVICTION_MODELS=ON` | `eviction.bin` | `2d5cc534d2d01679` | K1/K2/K3, UEFI arm (build 20261204075154) |
| eviction kexec ELF | same build | `eviction.elf` | `5960ef27a6982b8b` | K1/K2/K3, kexec arm (same build stamp) |
| SASS test kernel + diagnostics | `make kernel-test PLATFORM=JETSON_ORIN_NANO` | `test.bin` | `3fd2e7100f7ac677` | K5 |
| SASS test kernel ELF | same | `test.elf` | `097f9e8ca2808d63` | not booted (K5 has no kexec arm) |

The diagnostics went into main through #1350, so every image above has them;
there is no separate diagnostics build. Every boot's `kernel status` line was
checked against the expected build stamp and sha (captured at the top of each
K1/K2/K4 file).

The kexec arm used `slmos-kexec --helpers=mnist,sched,eviction
/root/slmos-sunset-entry.elf`. The ELF's sha256 was compared on the board
before each kexec, and `/root/slmos.elf` was never touched.

## K1: per-row litmus timing (#1204), jetson-nano-2

`coherency litmus 1 rowtime`: 187 rows per boot (84 same-cluster pairs, 96
cross-cluster pairs, 7 rows on all six CPUs), `coherency: PASS` on all 8
boots. Clusters per the `# rowtime:` header: CPUs 0-3 are cluster 0, CPUs 4-5
are cluster 1. The clock in each header matches its label: kexec at NDIV 105
as the kexec helper pins it; UEFI pinned with `cpu ndiv 105`; UEFI at 1728
MHz is the boot default, NDIV 135, unpinned.

| Path / clock | Boots | Rows per boot | Same-cluster median ms (pooled) | Cross-cluster median ms (pooled) | Same per boot | Cross per boot | P1 same / cross median ms |
|---|---|---|---|---|---|---|---|
| kexec-1344 | 3 | 187/187/187 | 33.477 | 88.242 | 33.578 33.419 33.344 | 88.322 88.242 88.568 | 95.203 / 368.279 |
| uefi-1344 | 3 | 187/187/187 | 32.323 | 67.313 | 32.323 32.381 32.211 | 67.334 67.310 67.311 | 92.108 / 272.459 |
| uefi-1728 | 2 | 187/187 | 25.666 | 59.949 | 25.496 25.666 | 59.963 59.904 | 84.912 / 262.361 |

cross-cluster ratio uefi-1344 / kexec-1344 = 0.763
cross-cluster ratio uefi-1728 / kexec-1344 = 0.679

Reading (report only): at the same 1344 MHz clock, UEFI cross-cluster rows
take 0.763 times as long as kexec's, and same-cluster rows are within 4 %.
So #1204's kexec/UEFI gap is not explained by the clock: kexec is the slower
path for cross-cluster rows at equal clocks. At the default 1728 MHz, UEFI is
faster again (0.679). Commented on #1204.

## K2: eviction GPU fallbacks, jetson-nano-2

Phase 2b R1's workload on the eviction image: `eviction stats` (Models:
`trained (xgb + mlp)` on every boot), `gpu use inference on`, `gpu use
eviction on`, `eviction policy mlp`, `bench eviction`, `eviction stats`.

| Boot | Path / clock | Attempts | ok | Fallback | rate-limited | oversize | other | First dispatch |
|---|---|---|---|---|---|---|---|---|
| kexec 1 | kexec, 1344 | 308 | 1 | 307 | 307 | 0 | 0 | 2824 us incl. bring-up |
| kexec 2 | kexec, 1344 | 311 | 1 | 310 | 310 | 0 | 0 | 2797 us incl. bring-up |
| UEFI 1 | UEFI, 1344 (pinned) | 312 | 1 | 311 | 311 | 0 | 0 | 628 us incl. bring-up |
| UEFI 2 | UEFI, 1344 (pinned) | 312 | 1 | 311 | 311 | 0 | 0 | 628 us incl. bring-up |

**Ruling: not a parity blocker.** The success rate is 1/308 and 1/311 on
kexec, 1/312 on UEFI. Kexec's rate is not twice UEFI's, and kexec has 2
successes, not 10. **Every fallback is by design:** each is rate-limited.
`GPU_EVICTION_DISPATCH_RATE_LIMIT_NS` (50 ms, `kernel/src/slm_ffi.c:471`,
PR-6 / #965) admits one GPU dispatch per 50 ms window, to bound the IRQ-off
load. The whole `bench eviction` (seven policies) returned in 0.1-0.2 s, and
every post-bring-up attempt landed inside the window of the one success
before it. So one dispatch is served on the GPU and the rest fall back to
the CPU. A limit of this workload, raised by the critic: with one GPU
dispatch per boot and no steady-state samples, it cannot show a
steady-state path difference. The only path difference in the data is the
first dispatch including bring-up: 2797-2824 us on kexec, 628 us on UEFI. No issue was
filed, since the code explains the fallbacks on both paths.

## K3: usb0 retransmits (#1335), jetson-nano-2

`iperf3 -c <board> -t 10 -J` from test-pc (wired) to the board's `iperf3d`
(host→board, so the board receives), three runs per row.
`end.sum_sent.retransmits` is the sender's (test-pc's) retransmit count.
Mbit/s is `end.sum_received.bits_per_second`, the board's receive rate
(the sender's `sum_sent` rate is 0.15-0.28 Mbit/s higher on every run).

| Boot | Clock | Run 1 | Run 2 | Run 3 |
|---|---|---|---|---|
| kexec 1 | 1344 (helper pin) | 274.4 Mbit/s, 8899 retr | 261.8 Mbit/s, 7154 retr | 270.2 Mbit/s, 8609 retr |
| UEFI 1 | 1344 (`cpu ndiv 105`) | 248.7 Mbit/s, 5837 retr | 260.1 Mbit/s, 6113 retr | 268.1 Mbit/s, 6153 retr |
| UEFI 1 | 1728 (`cpu ndiv 135`) | 310.6 Mbit/s, 5428 retr | 318.8 Mbit/s, 6024 retr | 293.0 Mbit/s, 5326 retr |

Both paths retransmit heavily: retransmits per segment sent, taking bytes
sent / 1448, are 3.2-3.8 % on kexec, 2.7 % on UEFI at 1344 MHz, and
2.0-2.2 % on UEFI at 1728 MHz. At the same clock, kexec retransmits more (7154-8899) than UEFI
(5837-6153) at similar throughput. So the retransmits are not a UEFI
regression; they are present on the kexec reference too. Commented on #1335.

Method note: on kexec boot 1, `iperf3d start` was sent over serial because
the TCP shell had stopped taking sessions after the litmus (#1351, below).

## K4: production image after #1345, jetson-nano-2

`production.bin` written in place as `SLMOS.efi` (`PREV=none`, keeping the
board's original as `SLMOS.efi.prev`), then 2 power cycles to UEFI-direct.
Both boots ran build 20261204075020, sha 2d6d4d01, every core at 1728 MHz.

| Row | Bar | Boot 1 | Boot 2 |
|---|---|---|---|
| MNIST (`slm.gpu_run_mnist()`) | `3	40` | `3	40` pass | `3	40` pass |
| `nvgpu cold check` | sched PASS argmax 8; eviction PASS | both PASS (argmax 8, 0/42 outside 1e-3; score 0x3f2c7335 vs 0x3f2c7334) | same, pass |
| `gpu use sched on` + `sched policy ai_mlp` + `bench sched-policy` | GPU dispatch ok > 0 | Attempts 1001, ok 1, rate-limited 1000: pass | Attempts 1001, ok 2, rate-limited 999: pass |
| Qwen2.5-1.5B Q4_K_M decode, `--gpu on` (backend=GPU program) | within 2 % of 53.7 (52.63-54.77) | 53.753 / 53.802 / 53.801 tok/s: pass | 53.690 / 53.691 / 53.685 tok/s: pass |
| `slm outcheck 0` | PASS, 16 tokens identical | PASS (identical), 16 steps: pass | PASS (identical), 16 steps: pass |

**K4: every row passes on both boots.**

## K5: jetson-nano-1 on UEFI-direct (#1311 loop)

nano-1's BootOrder was not changed. The #1311 loop ran with
`ENTRY_LABEL="SLM-OS Session"`, so `\EFI\SLMOS\SESSION.efi` and a Boot000E
"SLM-OS Session" entry (created with `efibootmgr -C`, so not in BootOrder)
carried the image under test. The board's own `SLMOS.efi` (2344cca7bd49a259)
was never written. Each loop boot is a warm reset from SD Linux.

**Model on the ESP.** nano-1's ESP held no `\slmos\models\*.gguf`, and at
536 MB it cannot hold nano-2's 1.1 GB Qwen. So SmolLM2-135M-Instruct
Q4_K_M (105 MB, sha256 8030f04528538d47) was added with `--put` and removed
at restore. Every suite boot logged `1 boot model(s) at /boot/models`. No
suite test loads a real delivered model; `test_boot_models.c` uses a fake
firmware. The model's purpose is to keep the stub's read path and the
memory reservation the same as on nano-2.

**Suite (SASS test kernel `test.bin` 3fd2e7100f7ac677, build
20261204075320).** Boot 1 came from `--session` and boots 2-5 from
`arm 4`. Each was classified with `classify.sh` against
`known-failures-jetson-uefi-1109-1231.txt`.

| Boot | Build | Summary | Failing | By issue | Unlisted | Halts (board lines) | launch path | C1 (a) |
|---|---|---|---|---|---|---|---|---|
| 1 | 20261204075320 | [FAIL] 10 total failure(s) | 10 | #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3, #1273 x1 | none | 0 | 2x program | pass |
| 2 | 20261204075320 | [FAIL] 10 total failure(s) | 10 | #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3, #1273 x1 | none | 0 | 2x program | pass |
| 3 | 20261204075320 | [FAIL] 10 total failure(s) | 10 | #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3, #1273 x1 | none | 0 | 2x program | pass |
| 4 | 20261204075320 | [FAIL] 9 total failure(s) | 9 | #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3 | none | 0 | 2x program | pass |
| 5 | 20261204075320 | [FAIL] 10 total failure(s) | 10 | #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3, #1273 x1 | none | 0 | 2x program | pass |

C1 (a) passes on 5 of 5 boots: each reached the Test Suite Summary, none
halted, and every failure is on the UEFI list. The named intermittents
(#1262, #1284) did not fail. #1124 (listed) did not fail on any boot.

The listed `test_net_driver_registered` (#1273) failed on boots 1, 2, 3 and
5. On nano-1 its cause is the RJ45 cold bring-up stopping at the MSI step
(`pcie-c8: cold bring-up stopped at msi: no interrupt delivered (rc=-35)`,
then `rtl8168: ... RJ45 driver not registered`), which is open issue #1340,
not #1273's own cause (no CDC-ECM device on nano-2). On boot 4 the MSI test
delivered 500/500, the RTL8168 registered, and the test passed. So #1340 is
intermittent on nano-1 (4 of 5 failing here), not 3 of 3. The RJ45 is out
of scope for K5, and the test is on the list either way.

Method note: classify reported `halts: 1` on boot 1. The match is labctl's
capture-header line, which repeats the capture's stop pattern; that pattern
included "KERNEL PANIC". No board line in that capture matches
`System halted|PAGE FAULT|KERNEL PANIC`. Later captures used a pattern
without the word.

**boot_test to `slmos>`: 10/10 PASS.** The production image
(609e9465b80ebc83) was the session image and the loop was armed for 10.
The runs were `boot_test(runs=3, timeout=240)` three times and then once
with `runs=1`, taking 104.7-107.3 s each (power-on, SD Linux, hook,
reboot, SLM-OS). Afterwards the loop read `remaining=0`, so the hook fired
on all 10 runs.

## Issues filed or commented

- **#1351** (new, P2): after `coherency litmus` over the TCP shell, later TCP sessions get no banner (4 ready tasks on CPU 0 never run). Seen on 3 of the 3 boots probed, on both paths. Not a parity item: it happens on kexec and UEFI alike.
- #1204: K1 table commented.
- #1335: K3 table commented.
- #1252: verdict commented.

## Board states

| Board | Before | After |
|---|---|---|
| jetson-nano-2 | power off; recovery_mode released (relay open). `--check`: ESP holds only `SLMOS.efi` 9193472 B `e639471193f089e7`; BootCurrent 0001; BootOrder `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`; Boot0009 SLM-OS Direct, Boot000E SLM-OS NVMe; no BootNext. `/root/slmos.elf` 098f3163, `slmos-kexec` 3d5e1901, autokexec config `SLMOS_KERNEL=/root/slmos.elf` | the same, `--check` identical (`state/nano2-after-check.txt`). `--restore` put the original back and left no `.prev`. `/root/slmos-sunset-entry.elf` deleted; `slmos.elf`, `slmos-kexec` and autokexec config unchanged. SD Linux `systemctl poweroff`, 45 s, `power_off`. Health: power off. Relay open. Claim released |
| jetson-nano-1 | power off; recovery_mode released (relay open). `--check`: `SLMOS.efi` 8930304 B `2344cca7bd49a259`; BootCurrent 0001; BootOrder `0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C`; Boot000D SLM-OS NVMe; loop not armed; ESP top level `EFI/` only (no models) | the same: `--check` and loop status identical. The #1311 hook was disarmed (unit, hook and state removed). `--session-clear` removed `SESSION.efi` and deleted Boot000E. The model and the `slmos/` folder were removed (ESP tree `EFI/SLMOS/SLMOS.efi`, `EFI/L4T/l4t.efi`). SD Linux `systemctl poweroff`, 45 s, `power_off`. Health: power off. Relay open. Claim released |

Every ESP write went through `scripts/jetson-uefi-deploy.sh`, and fsck was
clean before and after every transaction (`state/esp-*.txt`,
`state/nano1-esp-*.txt`). No BL31/TF-A was flashed, and no files.lfs was
read through labctl.

## Evidence index

Raw captures are in the local evidence tree
`~/slmos-ref/derivatives/sunset-entry/` (not in the repo):

| Folder | Contents |
|---|---|
| `images/` | `build-summary.txt` (shas), build logs, the six images |
| `K1/` | `kexec-1344-{1,2,3}.txt`, `uefi-1344-{1,2,3}.txt`, `uefi-1728-{1,2}.txt` (full TCP-shell transcripts with ROWT lines), `k1-table.md`, post-litmus probes |
| `K2/` | `kexec-0{1,2}.txt`, `uefi-0{1,2}.txt`, `k2-table.txt` |
| `K3/` | `*_dutrx_run{1,2,3}.json` (iperf3 -J), `k3-table.txt`, `kexec-01-tcpshell-stall.txt` |
| `K4/` | `uefi-0{1,2}.txt` |
| `K5/` | suite captures, classify output, boot_test results |
| `state/` | before/after `--check`, ESP transaction logs, kexec fire logs, board file listings, `final-health-relays.txt` |
| top level | `critic-brief.md`, `critic-r1.md`, `critic-r2.md` (blind critic, Fable) |

## Dissent

Raised by the blind critic (`critic-r1.md`), with the disposition of each:

1. **#1273 row on nano-1 is #1340.** Accepted and corrected in K5: the
   failures are the RJ45 MSI stop, and #1340 is intermittent (4 of 5 here).
2. **K2's workload cannot show a steady-state parity difference.** One GPU
   dispatch per boot, no steady-state samples. Accepted and noted in K2.
   The ruling rule is applied as written. The only measured path difference
   is the first dispatch with bring-up: 2.8 ms on kexec, 0.63 ms on UEFI.
3. **boot_test evidence is transcribed, not raw.** labctl's boot_test
   returns a summary only, and no output_dir was set. Each run's image is
   inferred from the ESP write log (`SESSION.efi` 609e9465) and the loop
   counter going from 10 to 0. nano-1's BootOrder reaches SD Linux, so
   `slmos>` could only come from the hook's session boot. Accepted as a
   weaker row than the rest.
4. **K1 run order differs by arm on boot 1.** The UEFI litmus ran after six
   iperf3 runs and a 105 -> 135 -> 105 clock round trip; the kexec litmus
   ran first. Per-boot medians agree within 0.7 % inside each arm
   (cross-cluster within 0.4 %), so the
   result does not move. Not corrected.
5. **K4's sched row passes on ok = 1 and 2 of 1001.** The bar (ok > 0) is
   met. Like K2, this shows that a dispatch happens, not steady-state
   behaviour.
6. **Power, relay and claim restore were asserted without a capture.**
   Accepted: the labctl results are now saved in
   `state/final-health-relays.txt`. Round 2 noted its limits: it transcribes
   MCP result fields rather than holding a raw capture; nano-2 has no
   before-run health capture in this session's evidence (its off state at
   the start rests on the session record); and nano-2's relay
   `last_changed_at` (08:29:25Z) falls inside the run, with no earlier
   cycle count to compare. The relay reads open at the end.

Correction applied: K3's Mbit/s column is `end.sum_received` (the board's
receive rate) and is now labelled so. Retransmit counts and percentages
were confirmed.
