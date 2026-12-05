# Post-sunset triage: the backlog the kexec-sunset chain filed (2026-12-04)

The kexec-sunset chain (#1252: parity-0, parity-2 with Phase 2b,
sunset-entry, sunset-3) left about 45 open issues, plus three bodies of work
the structural review names as next: lock discipline, the x86 half of
#1252, and this backlog. This document groups them into a work plan,
recommends the next five sessions, and lists the decisions only the owner
can make. Nothing here has been applied, except the tracker changes listed
under "Done in this triage".

- **Base:** main `84aeed15`. PR #1360 (Jetson kexec removal) is open and
  not merged. Where an item depends on it, the item says so.
- **Sources:** #1252 and its comments; `docs/archive/structural/`
  `parity-0.md`, `parity-2.md`, `sunset-entry.md`; `sunset-3.md` on
  `kexec-sunset/phase-3`; the structural review's "Outcome, 2026-12-04"
  section, Finding 8 and Recommendations 4, 7 and 9 (claude.ai doc
  "SLM-OS Structural Review: Why the Ticket Count Grows").
- **Legend.** Size: S (under half a session), M (one session), L (more
  than one session, or a gauntlet). Lab: the board a session needs, or
  "-". Session type: **one** (a session of its own), **batch** (rides
  along with others in one session), **gauntlet** (builders plus blind
  critics against bars).

## Done in this triage

- **Labels (A1).** Every issue from #1296 on now has priority, kind
  (`kind:gap` / `kind:regression`), type, sub, origin and milestone labels.
  The origin rule follows Recommendation 7. `origin:hardware` marks
  defects seen on a lab run, `origin:review` marks findings from a critic,
  a review or an inventory, and `origin:agent-followup` marks follow-ups
  an agent filed while doing other work. `kind:regression` is used only
  where an earlier working state is shown: #1326 (deploy `--check`) and
  #1359 (test-oplib-shaders, broken when `slm_gqa_hmma.cu` landed). 34
  issues were relabelled. #1329 also got `sub:ci`.
- **Phase 2 Step 0 issues** both exist: #1336 (launch-test fixture,
  deterministic non-zero weights) and #1337 (xHCI interrupt-driven
  completions).
- **Filed:** #1361, "Entry-order check can be bypassed" (P3, sunset-3
  integration critic T1: three `main.c` edits pass
  `check-jetson-entry-order`), and #1362, "Design question: should new SLM
  sessions default to the GPU program instead of `ForwardPath::PerOp`?"
  (options A-D, no decision).
- **#1357 vs parity-0 row G16 (A2).** These are **different quantities**.
  G16's 0.41 ms (UEFI) and 0.30 ms (kexec) time one **GPU** v7 MNIST
  dispatch (`jetson-uefi-direct.md` #1092 item 13). #1357's 2.06 ms is
  `model bench mnist`, the **CPU** ONNX engine, with the GPU fastpath off
  by default (`engine.rs:1212-1235`). Both docs are right about what they
  measure, so no docs PR was opened, and #1357 stays P3. The finding
  and a lead are commented on #1357: #1086 (86e1bc41, 2026-11-03) made
  the CPU Conv honour SAME padding, so the graph went from 28→24→12→8→4
  to 28→28→14→14→4. Every CPU MNIST figure #1357 compares against (Jetson
  0.746 ms, Pi 5 0.483 ms) predates #1086.

## 1. GPU correctness and observability

The production GPU program is checked (`slm golden`, `slm outcheck`), but
the per-op tier, which the golden tests run, can fall back to the CPU and
say nothing (#1349). The suite's GPU-program fixture is all zeros (#1336).
Those two together mean a passing suite does not show which backend
computed what.

| Issue | What | Size | Pri | Depends on | Lab | Session |
|---|---|---|---|---|---|---|
| #1349 | Hybrid ops fall back to the CPU silently: add per-wrapper fallback counters, print them in `slm stats`, and make golden tests assert the backend they expect | M | P2 | #1362 decision changes which tests assert what, but the counters do not wait on it | nano-2, 1-2 suite boots | one, with #1336 |
| #1336 | Launch-test fixture: seeded non-zero weights, host reference output, mutation must fail | M | P2 | - | nano-2, 1-2 suite boots | batch with #1349 |
| #1362 | PerOp vs GPU program as the `Session::open` default (decision; then S-M to implement) | S (+S-M) | P3 | owner decision | - | decision first, then batch with #1349 |
| #1186 | `nvgpu cold race`: one wrong oplib RMSNorm in 18,375 rounds (2026-11-08). Same symptom class as the stale read #1345 fixed (oplib RMSNorm read before the GPU finished). Re-run the race on post-#1345 main; close if 0 wrong over at least the same round count | S | P2 | #1345 (merged) | nano-2, ~10 min of race | batch with #1349 |
| #1185 | Cold channel: a consumer's own dispatch timeout starts no recovery | M | P3 | - | nano-2 | later batch |

## 2. Networking

No hardware suite boot runs any of its 25 live network tests, on either
path (#1347; #1273 on kexec). Networking evidence today comes from
production and sshd images only (Phase 2b R3, two cold boots of one
board). usb0 is a polled device (#1337).

| Issue | What | Size | Pri | Depends on | Lab | Session |
|---|---|---|---|---|---|---|
| #1347 | Test kernel, UEFI-direct: `rtl8168` init fails in `net_init`, 25 live network tests ignored on 10/10 boots. **Recommend P3 → P2**: it is the reason the suite says nothing about networking | M | P3 (→P2) | - | nano-2 | one |
| #1273 | **Re-scope.** Its cause (no CDC-ECM device on kexec) is gone with kexec. On UEFI, nano-2 passes `test_net_driver_registered` 10/10, and nano-1 fails it only when #1340 hits. Proposal: re-point the known-failures entry (`scripts/hw-suite/known-failures-jetson.txt`, on the #1360 branch) to #1340, then close #1273 (see Closures) | S | P3 | #1360 merged | - | batch (post-merge sweep) |
| #1346 | `bulk send` after a failed send transmits 0 bytes: track receive failure apart from send failure; host test | S | P3 | - | - (host test; optional nano-2 check) | batch with #1347 |
| #1337 | xHCI interrupt-driven completions on Jetson (IMAN.IE, IMOD, SPI routed); `cdc_ecm` wakes `net_pump` | L | P2 | - | nano-2 (iperf3, ping, idle CPU), nano-1 sanity | one (long) or a small gauntlet |
| #1334 | usb0 idle ping 9-14 ms: covered by #1337's done-when (see Closures) | - | P3 | #1337 | - | close as duplicate |
| #1335 | usb0 host→board loses ~6k segments per 10 s (4-deep RX URB ring). K3: on both paths, not a UEFI regression | M | P3 | best after #1337 (measure on the interrupt path) | nano-2 iperf3 | batch with #1337 |
| #1351 | TCP shell sessions accepted after a litmus run never get a banner; 4 ready tasks on CPU 0 never run. Both paths, 3/3. Its likely area (`coh_enter`/`coh_leave` priority and affinity restore) is scheduler, so it is also listed in group 7 | M | P2 | - | nano-2 | one, or group 7's gauntlet |

Adjacent networking issues from #25 that this chain did not file, for
completeness: #1305 (usb0 RX stops after ~11.5 h, P2), #1306, #1301,
#1302, #1300, #1319, #1355.

## 3. Lab and tooling

Every UEFI deploy still goes through SD Linux. On jetson-nano-2 that means
the F11 boot manager over serial, a 5 s window that an agent round trip
misses about 1 time in 7 (R4: 2 of 14).

| Item | What | Size | Pri | Depends on | Lab | Session |
|---|---|---|---|---|---|---|
| #1329 | Dead board after OS poweroff + 15 s `power_cycle`. The workaround is codified (PR #1343: `power_off`, ≥ 45 s, `power_on`). What remains is optional: N ≥ 10 of {15 s} vs {45 s} to find whether the off time is the cause | S | P2 (→P3 proposed) | - | nano-2, about 1 h of power cycles | decision: close or batch |
| labctl#83 | `serial_expect_send`: wait for a console pattern, send keys within N ms, no agent round trip. Fixes the F11 misfires | M | (labctl) | - | labctl repo; verify on nano-2 | one, in the labctl repo |
| F11 misfires | **Untracked in SLM-OS.** 2 of 14 F11 attempts missed in Phase 2b R4. After labctl#83 lands, the deploy skill's 2J.1 step switches to it. Proposal: file a P3 `sub:ci` issue that links labctl#83 and holds the skill change | S | P3 | labctl#83 | nano-2 | batch |
| Capture identity | **Untracked.** `boot_test` returns only a summary, and no `output_dir` was set. sunset-entry's dissent 3: the image per run was *inferred* from the ESP write log. Proposal: (a) labctl `boot_test` with `output_dir` and a per-boot banner line in the summary, filed in the labctl repo; (b) the deploy skill writes the image sha256 and build stamp into every capture file's header. File both | S + S | P3 | - | - | batch |
| #1339 | `slm-xload.py` hangs when done, loaded and prompt arrive in one `recv`. Client-side, 3/10 UEFI and 1/5 kexec | S | P3 | - | - (socket-level unit test) | batch with #1347 |
| #1353 | Remove Linux-era GPU tools left after the sunset | S | P3 | #1360 merged | - | batch (post-merge sweep) |
| Board-side cleanup | `slmos-kexec` and the auto-kexec extlinux entries still on both Jetsons' SD Linux (Part B of this triage) | S | - | #1360 merged | nano-1, nano-2 | batch (post-merge sweep) |

## 4. Board-specific

| Issue | What | Size | Pri | Depends on | Lab | Session |
|---|---|---|---|---|---|---|
| #1340 | nano-1: PCIe C8 cold bring-up stops at MSI (`rc=-35`), RJ45 not registered; 3/3 in Phase 2 (warm resets from SD Linux), 4/5 in K5. Boundary first: is it the warm reset or the board? One test splits it: nano-2 warm reset from SD Linux (as nano-1), then nano-1 cold power-on into a session image | M | P2 | - | nano-1 and nano-2, about 6 boots | one |
| #1341 | csidiag `frame_id` restarts at 2 after the #1299 restream; the `cmd_csidiag` comment predates it. Recommend fixing the comment (the counter restarts with the stream, as the Lua run shows: 4, 6, ..., 42) | S | P3 | owner decision (comment vs behaviour) | - | batch |
| #1298, #1297 | IMX219 zero band at the right edge; cam I2C cold-order check gap | S-M | P3 | - | nano-1 (#1298) | later batch |

## 5. Docs and benchmarks

| Issue | What | Size | Pri | Depends on | Lab | Session |
|---|---|---|---|---|---|---|
| #1357 | CPU MNIST ~2.06 ms. Next step (in the #1357 comment): Pi 5 `model bench mnist 200` at 86e1bc41^ vs 86e1bc41. If Pi 5 also moves about 4x, re-baseline `docs/benchmarks.md` on one graph and close. Otherwise look at the conv path | S | P3 | - | pi-5-N (2 images) | batch with #1358 |
| #1358 | Re-measure g13 (work stealing on/off), g14/g15 (eviction GPU, `EVICTION_MODELS=ON`), g22 (1-core) on UEFI-direct: 3 extra images | S-M | P3 | #1360 merged (docs labels) | nano-2 | one benchmark session, with #1357 |
| #1359 | `test-oplib-shaders` real-nvcc arm: block[1] rule doesn't know `slm_gqa_hmma_dec` | S | P3 | - | - (nvcc host) | batch (post-merge sweep) |
| #1354, #1356 | `bench conv` unit label; Makefile WORK_STEALING comment and the stale "29-check" count | S | P3 | - | - | batch (post-merge sweep) |
| #1355 | sshd/adduser output only to the UART | S | P3 | - | - | batch with #1347 |
| #1191 | Re-scope: the operator-library-after-kexec bullet goes away with #1360; the ramdisk bullet stays | S | P3 | #1360 merged | - | batch (post-merge sweep) |

## 6. Feature items

| Issue | What | Size | Pri | Depends on | Lab | Session |
|---|---|---|---|---|---|---|
| #1253 | Runtime model-weight loading (ADR 0016, "regretted"). The scope is open: MNIST only, or also the scheduler and eviction arrays (the user confirmed both apply) | L | P3 | owner scope decision | nano-2 + pi-5-N at the end | gauntlet |
| #1315 | MNIST FC on HMMA in the cold pipeline: 0.41 vs 0.30 ms per run, exempted (E7) | M | P3 | - | nano-2 | one, if kept |
| #1316 | Selectable capped power mode after UEFI-direct (E6). Would also let benchmarks be compared at kexec-era clocks | M | P3 | - | nano-2 | one, if kept |

## 7. Phase 4: lock discipline (Recommendations 4 and 9)

Finding 8: the kernel runs five synchronization regimes (C `spinlock_t`,
Rust locks, the lwIP core lock, `g_gpu_dispatch_lock`, the UART lock), and
no tool records a lock order or lock class. Preemption became real
with #1047 (2026-10-31), after about 200,000 lines were written assuming
tasks weren't preempted. #1065, #1093 and #1142 all traced back to it.
Recommendation 4 converts the top prose rules into checks. Recommendation
9 treats #1047 as an epic and audits lock sections instead of waiting for
each to fail on hardware.

### 7.1 Inventory of open lock, ordering and preemption issues

| Class | Issue | Pri | Summary |
|---|---|---|---|
| Scheduler correctness (intermittent, hardware) | #1262 | P1 | R3 wake NOT-FINISHED: READY workers on CPU 5 not run for 2 s (1 of 600, Jetson UEFI) |
| | #1284 | P1 | Worker read `preempt_disabled[c]` nonzero for its own CPU, IRQs open (1 of 1400) |
| | #1287 | P3 | Land the `PD_WITNESS` debug check (#1284 follow-up), add a wrong-CPU mutation |
| | #1351 | P2 | Ready TCP session tasks on CPU 0 never run after a litmus (group 2) |
| Scheduler correctness (code reading) | #1241 | P2 | `sched_migrate_task` rewrites `assigned_cpu` of a task queued on a third CPU |
| | #1216 | P2 | `sched_try_steal` `preempt_disabled[victim]` early-out stalls thieves; needs release/acquire |
| | #1122 | P2 | Work stealing can take a `pi_mutex` waiter that is still running |
| | #139 | P2 | Steal vs task-slot recycle ABA |
| | #1147 | P2 | `kill` of a `pi_mutex` waiter leaves the freed slot queued |
| | #1210 | P3 | `STEAL_DEQUE_CAPACITY` 32 < `MAX_TASKS` 64, contrary to its comment (#101 asked for the assert that would catch it) |
| | #1138, #1121 | P3 | `yield()` polls under a boosted holder; one-level priority inheritance |
| Test-only scheduler intermittents | #1233, #1260 (QEMU WORK_STEALING), #1184 (`test_runner_parks_without_a_lock`) | P2 | Tests that assume no steal, or race their own setup |
| Performance (not correctness) | #1288, #1279, #669 | P2/P3/P2 | Wake stickiness with the padded layout; true-shared global counters; pinned workers serialize |
| #1047 class: IRQs-off path meets a preemptible holder | #1104 | P2 | Audit Rust spinlocks reachable from IRQs-off paths (`xgb` `STORE_LOCK`, `sched/inference.rs`, `mm/eviction/store.rs`, ...) |
| | #1074 | P2 | `bench eviction-e2e --all` hangs Pi 5 (cites #1047) |
| | #559 | P2 | `model gpu` hangs the serial console (UART lock re-entry) |
| UART under a lock with IRQs masked | #1201 | P3 | `uart_tegra` unbounded LSR wait under the UART lock |
| | #1127 | P3 | `pi_mutex` INFO prints under the guard |
| | #1140 | P3 | GPU dispatch failure diagnostics under `g_gpu_dispatch_lock` |
| | #1152 | P3 | GA10B inherit failure print: the inherit path is deleted by #1360 (Closures) |
| GPU dispatch lock coverage | #1143, #1148 | P3 | Shell bring-up verbs without the lock; widen the guard |
| Driver locks | #467, #466, #802 | P3/P3/P2 | xHCI unlocked pointer; camrtc IRQ-off window; FatFs mount concurrency |

The #1047 children closed so far: #1050, #1051, #1058, #1065 (and #1093,
#1142 from the review). No tracking issue for the class exists yet
(Recommendation 9).

State of the four checks Recommendation 4 names, at main `84aeed15`:
`TASK_CONTEXT_OFFSET` is `#define`d as 0x20 in both `context.S` files,
with only an x86 runtime test (`test_x86_boot.c:663-666`) and no C
`_Static_assert`; no lockdep exists; the "no UART under
`g_gpu_dispatch_lock`" rule lives in prose (`slm_ffi.c:924`, root
`CLAUDE.md`) and `check-gpu-shell-lock.py` covers shell verbs only;
`make test` does not run `make runtime-test` (`Makefile:1841`).

### 7.2 Proposed gauntlet scope and components

One gauntlet, six components, each on its own branch from one benchmark
sha, each graded by a blind critic. The hardware cells (both boards) run
once at integration, so that labctl calls are not interleaved across
boards.

| # | Component | Scope | Bars (a critic grades each from raw output) |
|---|---|---|---|
| L1 | `TASK_CONTEXT_OFFSET` assert (warm-up, S) | Move the constant to one header that both `context.S` files and C include; `_Static_assert(offsetof(struct task, context) == TASK_CONTEXT_OFFSET)` on ARM64 and x86-64 | Mutation: a field inserted before `context` fails the **build** on both arches; `make test` (both arches) green; objects unchanged otherwise (`__LINE__`-neutral hash compare) |
| L2 | Lockdep-lite, C (L) | `LOCKDEP=ON` debug option. Each `spinlock_t` gets a class (static-init macro); a per-CPU held-lock stack; checks for: class order inversion (first-seen pair matrix), a lock taken both with IRQs on and from IRQ context, `schedule()`/sleep while holding a spinlock, unlock on another CPU, held at task exit. `make test` runs one `LOCKDEP=ON` QEMU ARM64 build | (a) ≥ 6 seeded violations (ABBA, IRQ-unsafe, sleep under lock, cross-CPU unlock, held at exit, recursion), each detected with the class names printed; (b) QEMU ARM64 + x86-64 suites under `LOCKDEP=ON`: 0 reports, or each report filed and listed; (c) `LOCKDEP=OFF` objects identical to the benchmark; (d) QEMU suite wall-clock overhead reported |
| L3 | Rust guard counterpart (M-L, covers #1104) | One shared lock type in `runtime/` (IRQ-saving or try-lock, with the same class and IRQ-state assertion under `LOCKDEP`); migrate the 38 `lock()` sites; a `make test` check that rejects a plain spin lock outside the allowlist | (a) a plain lock taken on the `net_pump` path (the #1093 shape) is caught by the check and by the runtime assertion; (b) `make runtime-test` passes; (c) every migrated site listed with its old and new kind |
| L4 | No UART under `g_gpu_dispatch_lock` (S-M) | A per-CPU "dispatch lock held" flag checked in the UART output path under `LOCKDEP` (or always, if cheap), plus a static rule extending `check-gpu-shell-lock.py` past shell verbs | (a) a mutation that adds a `uart_printf` under the lock is caught statically and at run time; (b) Jetson suite boot under `LOCKDEP=ON`: 0 reports, or each one filed (expect #1140-class hits) |
| L5 | `make runtime-test` inside `make test` (S) | Add it as a `make test` prerequisite without colliding with concurrent builds (`runtime/target` is shared) | (a) a failing runtime test fails `make test`; (b) wall-clock delta of `make test` measured and stated; (c) CI matrix green |
| L6 | #1047 lock-section audit and epic (M) | Open the #1047 tracking epic (Recommendation 9). Inventory every lock section reachable from both a preemptible task and an IRQs-off path; classify each (safe / unsafe / unknown, with the reason); file an issue per unsafe row | (a) the audit covers 100% of `spin_lock_irqsave`, `spin_lock` and Rust `lock()` sites counted by grep at the benchmark sha (the review counted 221, 6 and 38 at `c69438a2`), with the grep and counts in the record; (b) the blind critic samples 20 rows and finds 0 misclassified; (c) every unsafe row has an issue linked from the epic |

**Integration bar:** `make test` both arches with L1-L5 in; `LOCKDEP=ON`
suite boots on jetson-nano-2 (10) and pi-5-1 (5): summary reached, 0
halts, no unlisted failure, every lockdep report filed. The #1262 and
#1284 occurrence counts are report-only (their rates are 1 in 600 and 1
in 1400, below what 15 boots can show).

**Not in scope:** fixing the code-reading scheduler defects (#1241,
#1216, #1122, #139, #1147). Lockdep-lite will not find them (they are
state races, not lock-order faults). They fit a later scheduler-correctness
gauntlet that uses `PD_WITNESS` (#1287) and the switch-gauntlet harness.

## 8. x86-64: the remaining half of #1252

The decision is recorded (user, 2026-12-02; ADR 0018 §4): GRUB Multiboot2 is the
supported x86-64 path, and the x86 kexec variants stay as a lab-only GPU
research harness until #185 is answered. parity-0 §7: apart from the dGPU,
nothing works under x86 kexec that doesn't work under GRUB. The only
dGPU gap is SEC2's priv-lock. The work goes into a new epic (section 9).

| Item | What | Size | Pri | Depends on | Lab | Session |
|---|---|---|---|---|---|---|
| Wording | Docs, `/deploy-and-test`, CI cell names and root `CLAUDE.md` describe GRUB as supported and kexec as the harness; fix the "29-check" count (#1356 item 2) | S | P3 | - | - | batch |
| #241 | test-pc Ubuntu SSD drops to initramfs; the kexec harness needs that Linux | S-M | P2 (proposed) | - | test-pc | one, before any GPU session |
| WprMeta | Booter Load past `GspFwWprMeta` under the harness: take Stage A's MAILBOX0 reading (never taken since 2026-04-18), then Stage B | M-L | P3 | #241 | test-pc | one per stage |
| #185 | Cold SEC2 unlock spike: widen bpftrace to find the nouveau/GSP step that relaxes the PLM; can SLM-OS replay it? | L | P2 | #241 | test-pc | gauntlet or 2-3 sessions |
| #188, #147 | WPR2 encoding; `gsp_platform_ops` into the HAL | M | P3 | - | test-pc (#188) | later |
| Removal | Delete `kernel-kexec`, `kernel-bzimage`, `kexec-verify`, `kexec-deploy`, their linker scripts, `bzimage_entry.S`, scripts and CI cells (parity-0 §6.3), keeping the MB2-header half of `verify-kexec-build.sh` | M | - | a cold unlock (#185) | - | gated |

#243 (test-pc RTL8168 NIC) is path-agnostic, but it got cheaper. The
Jetson RTL8168H driver (#25) is the same chip family.

## 9. Proposals for #1252 (A4, not applied)

### 9.1 Close #1252 for Jetson once #1360 merges

Proposed closing comment:

> Jetson is done: PR #1360 (merged as `<sha>`) removes the kexec boot path;
> Jetson boots UEFI-direct only (ADR 0018, superseding ADR 0010). Gates:
> (a) UEFI-direct initializes everything Linux did (parity-0, Phase 1);
> (b) the lab tooling runs UEFI-only (#1309-#1312, #1187); (c) parity holds
> (Phase 2b verdict, sunset-entry, sunset-3 P6 on both Jetsons and Pi 5).
> The x86-64 half moves to #<new epic>, "x86-64: Linux-free boot and GPU
> bring-up". Follow-ups: #1353, #1358, #1361. Closed as completed for
> Jetson.

Prerequisite: the new epic exists, so the x86 half has a tracker before
#1252 closes. The board-side cleanup (Part B) is a lab chore and doesn't gate
the close.

### 9.2 New epic, drafted

**Title:** Epic: x86-64: Linux-free boot and GPU bring-up

**Labels:** `enhancement`, `platform:x86-64`, `sub:boot`, `sub:gpu`,
`P2-medium`, `origin:user`, `kind:gap`; milestone Backlog.

**Body:**

> ## Summary
>
> Finish the x86-64 half of #1252. GRUB Multiboot2 is the supported x86-64
> boot path. The two kexec loaders (Multiboot2 kexec at `0x20000000`, the
> Linux-bzImage wrapper) are kept only as a lab-only GPU research harness,
> because a Linux nouveau boot is today the only way to get an unlocked
> SEC2 on the RTX 3050 (#185). The GPU bring-up chain runs under that
> harness until a cold unlock exists. Removing x86 kexec is gated on that
> cold unlock.
>
> Decision source: user, 2026-12-02 (recorded on #1252); ADR 0018 §4
> ("x86-64 is unchanged"); parity-0 §7 (apart from the dGPU, nothing works
> under x86 kexec that does not work under GRUB).
>
> ## Work
>
> - ☐ **GRUB is the supported path, in writing.** Docs (`docs/building.md`,
>   `docs/deploy/README.md`, `docs/deploy/x86-64-ssd.md`,
>   `docs/x86-64-gpu-inference-status.md` §1.6), the `/deploy-and-test`
>   skill, root `CLAUDE.md` and the CI matrix wording describe GRUB
>   Multiboot2 (`make kernel`, `make x86-disk`) as the supported x86-64
>   boot. `kernel-kexec`, `kernel-bzimage`, `kexec-verify` and
>   `kexec-deploy` are described as the GPU research harness (ADR 0018),
>   not as boot paths. The `kexec-verify` check count is corrected (23,
>   #1356).
> - ☐ **Lab prerequisite: test-pc's Ubuntu SSD boots** (#241). The harness
>   needs that Linux.
> - ☐ **GPU chain under the harness: Booter Load past WprMeta.** Take Stage
>   A's MAILBOX0 reading (minimum `GspFwWprMeta` + radix3 chain, in tree,
>   never measured on hardware), then Stage B, then GSP-RM RISC-V start and
>   first RPC. `docs/x86-64-gpu-inference-status.md` §0, §4.2.l-m.
> - ☐ **#185 cold-unlock spike.** Answer in order (parity-0 §7 (c)):
>   (1) which nouveau / GSP step relaxes SEC2's PLM, about 3.4 s after
>   `modprobe nouveau modeset=1` (wider bpftrace: `nouveau_drm_*`,
>   `r535_gsp_*`, `*booter*`); (2) whether that step needs a running Linux
>   driver stack (circular) or can be replayed from SLM-OS; (3) whether a
>   VBIOS DEVINIT replay is needed at all (UEFI POST already ran DEVINIT,
>   and the lock is present after it); (4) the WprMeta item above, since a
>   cold path is worth nothing if the downstream stages fail anyway.
> - ☐ **Removing x86 kexec is gated on a cold unlock.** When #185 yields
>   one, delete the parity-0 §6.3 inventory (Makefile targets, `KEXEC_BUILD`
>   / `BZIMAGE_BUILD`, both linker scripts, `bzimage_entry.S`, the
>   Multiboot v1 header kept for kexec-tools, the scripts, CI cells
>   `kexec` / `bzimage`), keeping the bare-metal MB2-header checks of
>   `verify-kexec-build.sh` under another target. If #185 concludes that no
>   cold unlock exists, the owner decides between keeping the harness and
>   dropping x86 GPU work.
>
> ## Not in scope
>
> The x2APIC and PIT recovery code (`lapic.c`, `timer_x86.c`) stays: it
> also covers firmware that leaves x2APIC on (parity-0 §6.3). Path-agnostic
> x86 issues (#73, #110, #147, #172, #238, #243, #847, #870, #1246-#1248,
> #1304) are not children.
>
> Related: #1252 (parent; Jetson half done in PR #1360), #185, #188, #241,
> ADR 0010, ADR 0018.

## 10. Proposed closures (none applied)

| Issue | Proposal | Reason |
|---|---|---|
| #1334 | Close as duplicate of #1337 | Its done-when (idle usb0 ping under 1 ms through an xHCI interrupter) is one of #1337's three done-when items; #1334 itself already says so |
| #101 | Close as duplicate of #1210 | #101 asked for `static_assert(STEAL_DEQUE_CAPACITY >= MAX_TASKS)` "before a future bump breaks it". #1210 is that break (`MAX_TASKS` 64, capacity 32), and its fix should add that assert |
| #1152 | Close as not planned after #1360 merges | The GA10B inherit path it prints from is deleted by #1360 (`ga10b_inherit` has no match in `kernel/` on `kexec-sunset/phase-3`) |
| #1273 | Close as not planned after #1360 merges and the known-failures entry is re-pointed to #1340 | Its cause (no CDC-ECM device on the kexec suite) went with kexec; on UEFI nano-2 passes 10/10 and nano-1's failure is #1340's consequence |
| #1186 | Close **if** a post-#1345 `nvgpu cold race` of ≥ 18,375 rounds shows 0 wrong | One wrong oplib RMSNorm is the symptom #1345 fixed (reading before the GPU finished); not shown to be the same until re-run |
| #1329 | Close as resolved by workaround (PR #1343), owner's choice | The 45 s rule is codified in the skill; every power-up under it booted. The cause is unknown and only matters if 45 s becomes a cost |
| #1315, #1316 | Owner's choice: keep as P3 features or close as not planned | Both were exempted from parity (E7, E6). #1315 is worth 0.11 ms per MNIST run. #1316 has no stated requirement |

Re-scopes rather than closures: #1191 (drop the kexec operator-library
bullet, keep the ramdisk one), #1128 (the kexec rows go; UEFI CPU 0 and Pi
5 still differ from secondaries), #1356 item 2 (x86 kexec stays, so just
fix the count).

## 11. Recommended order for the next five sessions

1. **Post-merge sweep (one session, S items, short lab).** It needs #1360
   merged. Close #1252 for Jetson and open the x86 epic (section 9). Run Part B
   board cleanup on both Jetsons. Batch: #1361 (checker rule), #1273
   re-point and close, #1152 close, #1353, #1359, #1354, #1356, #1191
   re-scope. Every item is small and touches files #1360 just changed, so
   doing them together avoids five rebases.
2. **GPU correctness and observability (one session, nano-2).** #1349 +
   #1336, with #1186's race re-run. Decide #1362 before it starts. This
   makes the suite say which backend computed each golden result, so
   the lock gauntlet's suite runs (session 4) mean more.
3. **Networking in the suite (one session, nano-2).** #1347 (P2), with
   #1346, #1339 and #1355 batched. After it, suite boots run the 25 live
   network tests, which the lock gauntlet needs to cover the lwIP and
   `net_pump` lock paths on hardware.
4. **Phase 4 lock-discipline gauntlet (gauntlet, both boards at
   integration).** Section 7.2, L1-L6. It goes after 2 and 3 because its
   integration bar is "suite boots with `LOCKDEP=ON`", and those boots are
   worth more once the suite exercises the GPU backend and the network.
5. **Owner's pick.** One of: (a) #1340 + #1341 on nano-1 (one session,
   board-specific); (b) #1337 + #1335, xHCI interrupts (one long session,
   nano-2); (c) the x86 epic's first steps: wording + #241 (one session,
   test-pc). This plan recommends (a): #1340 leaves nano-1 without its
   RJ45 on most boots, and nano-1 is now the second UEFI-only board.

The benchmark session (#1357 + #1358) can run on any day the boards are free.
It needs no code change, only images.

## 12. Decisions only the owner can make

1. **Merge #1360,** accepting that P2 and P5 are reported "blocked at the
   round limit" with their last items fixed in separate orchestrator commits.
2. **#1252:** close for Jetson after the merge, and open the x86 epic with
   the text in 9.2 (or edit it).
3. **#1362:** the `Session::open` default, options A-D.
4. **#1347 priority** P3 → P2, and what the Jetson suite requires of
   networking (onboard RJ45 only, or also a CDC-ECM adapter on usb0, which
   would make usb0 suite-tested).
5. **#1329:** close as resolved by the 45 s workaround, or fund the N ≥ 10
   off-time comparison.
6. **#1341:** fix the comment (recommended) or make the frame counter carry
   across a restream.
7. **#1315 / #1316:** keep as P3 features or close as not planned.
8. **#1253 scope:** MNIST only, or also the scheduler and eviction weight
   arrays; and when it starts.
9. **Lock gauntlet:** lockdep-lite debug-only or always on; whether `make
   test`'s added wall-clock for L5 is acceptable; whether L6 opens the
   #1047 epic.
10. **Untracked lab items:** file the F11 misfire and capture-identity items
    (in SLM-OS, in the labctl repo, or both).
11. **x86:** fund the #185 spike now (test-pc lab days), or park it behind
    the wording and #241.
12. **Session 5:** (a), (b) or (c) in section 11.
