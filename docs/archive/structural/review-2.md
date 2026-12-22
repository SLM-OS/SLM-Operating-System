# Structural review 2 (2026-12-22)

A fresh review of the whole codebase after the December cleanup: the scheduler gauntlet, the bug session, the stabilise session and the documentation refresh. It reports what is wrong now. Nothing was fixed.

- **Reviewed commit:** `505487179eb3494186fb8f64edf5e589f870851f` (main, 2026-12-22).
- **Predecessor:** the November 2026 review, "SLM-OS Structural Review: Why the Ticket Count Grows", at commit `c69438a2` (2026-11-07). It is a claude.ai document, not a file in this directory; `triage-2.md` and `remeasure-1.md` cite it.
- **Limits:** no board was used. Hardware statements come from code, or from evidence already in the repository.

## Summary

**51 findings survive: 0 P0, 3 P1, 17 P2 and 31 P3.** Each P1 and P2 has an issue labelled `origin:review-2`; the P3s are listed here only.

- **The three P1s are each reachable in a default build.** A Pi 5 supervisor discards the run queue of a busy CPU ([#1686](https://github.com/SLM-OS/SLM-Operating-System/issues/1686)). Re-uploading a changed file keeps the old bytes and reports success ([#1706](https://github.com/SLM-OS/SLM-Operating-System/issues/1706)). A web server's reply can overflow a kernel stack buffer ([#1683](https://github.com/SLM-OS/SLM-Operating-System/issues/1683)).
- **The most common pattern is failure reported as success.** It appears in uploads, downloads, `mv`, `slm.task_pin`, late BPMP replies and GPU dispatch.
- **The second pattern is model files that the parsers trust.** Three P2s and two P3s come from GGUF, ONNX or KV-cache sizes that are not checked before use.
- **The areas the cleanup worked on held up.** The review found no new defect in the context switch, the hand-over of a stolen task, the sleep queue, the persistent store's write order or kernel promote.
- **The structural hubs the November review named are still there and larger**, except the non-cacheable-memory axis, which was removed (one file still names its macro).
- **Epic #1534 is not ready to start.** One of its four conditions holds (see "Readiness for epic #1534").

| Area | P0 | P1 | P2 | P3 | Total |
|---|---|---|---|---|---|
| Boot and platform | 0 | 0 | 2 | 4 | 6 |
| Memory | 0 | 0 | 2 | 4 | 6 |
| Scheduler, SMP, locking | 0 | 1 | 0 | 3 | 4 |
| IPC, syscalls, user tasks | 0 | 0 | 3 | 4 | 7 |
| Storage | 0 | 1 | 3 | 3 | 7 |
| Networking, SSH, telnet | 0 | 1 | 2 | 4 | 7 |
| GPU and inference | 0 | 0 | 3 | 3 | 6 |
| Build, CI, tests | 0 | 0 | 2 | 6 | 8 |
| **Total** | **0** | **3** | **17** | **31** | **51** |

## Method

One reviewer per area (Opus) read the code at the reviewed commit and wrote findings with file and line, evidence, severity and confidence. A separate critic per area (Fable) then tried to refute each one against the same commit.

- **Blinding.** The critic did not get the reviewer's severity, confidence or suggested fix. One slip: the boot critic opened a working file by accident and saw those fields for BOOT-2 to BOOT-5. It disclosed this and stated its own severities.
- **Rounds.** Two were allowed per area; one was enough in all eight. A narrowed finding is reported in the critic's own words.
- **Severity.** Where reviewer and critic differed, the critic's rating stands. That raised SCHED-1 from P2 to P1. It lowered GPU-1, IPC-1 and IPC-2 from P1 to P2, and GPU-4, GPU-5, IPC-4, IPC-5, NET-3, CI-2 and CI-3 from P2 to P3.
- **Counting.** The reviewers wrote 55 findings. Two were merged with the same defect found in another area, and two were rejected.
- **Before filing,** each P1 and P2 was compared with the newer commit on main (`f8c8a987`, documentation) and the open PRs (#1647, #1681). None fixes any of them.

Evidence is in [`docs/evidence/structural-review-2/`](../../evidence/structural-review-2/): reproduction patches, scripts, logs and the critics' verdicts. The verdict files name scratch paths of the review session that no longer exist. The trigger for NET-1 is left out on purpose.

"Reproduced" below means a run showed it: in QEMU ARM64 unless the text says host.

## Findings: P1

| Id | Issue | Finding | Where | Evidence |
|---|---|---|---|---|
| SCHED-1 | #1686 | Pi 5: `cpu_supervisor` takes a secondary CPU that stays busy for about 6 s for dead and empties its run queue. The tasks on it never run again. In every default Pi 5 image, in no test kernel. | `kernel/sched/cpu_supervisor.c:230-256`, `sched.c:445-472` | Loss reproduced in QEMU with the supervisor's Pi 5 `#if` widened. The false alarm is in a pi-5-2 log of 2026-12-21; loss was not seen on a board. Found by two reviewers independently. |
| STOR-1 | #1706 | `slm-put` keeps the old bytes and reports success when the file on the board is not larger than the new one. | `kernel/src/shell_fs.c:1088-1110` | Reproduced, and again by the critic for equal sizes. |
| NET-1 | #1683 | lwIP's HTTP client copies two fields of a server's reply into stack buffers of 10 and 16 bytes without a bound. | `kernel/lib/lwip/src/apps/http/http_client.c:218-235`, `:264-267` | Reproduced for both fields: the kernel faults and halts. |

## Findings: P2

| Id | Issue | Finding | Where | Evidence |
|---|---|---|---|---|
| BOOT-2 | #1691 | Jetson BPMP: after a timeout whose reply arrives late, every later call returns the previous call's reply as success. The Pi 5 twin was fixed in #1280. | `kernel/drivers/bpmp/mrq.c:135-156` | Reproduced on the host against a model. A reply later than 100 ms has not been seen on a board. |
| BOOT-3 | #1692 | CPUs that did not start stay placement targets; tasks queued on them do not run. | `kernel/sched/smp.c:858`, `sched.c:1298`, `:1386` | Reproduced with a 4-CPU kernel in a 2-CPU guest. |
| MEM-1 | #1693 | All kernel RAM is mapped writable and executable on ARM64 and x86-64. Documented, and assigned to #29 by the proposed ADR 0019, but #29 does not list it. | `kernel/mm/vmm.c:1505` | Code reading. |
| MEM-2 | #1694 | `model swap` during an inference: the engine can end up on weights nobody pinned, and the workspace is never pinned at all. Incomplete fix of #232. | `runtime/src/inference/engine.rs:1345`, `loader/registry.rs:614` | Weights: host test with the interleaving forced, repeated by the critic. Workspace: code reading. |
| IPC-1 | #1695 | A client that disconnects in `lua`, `top` or `admin` leaves its task running. 16 of them block new telnet sessions; `kill` frees one. | `kernel/src/lua_slm.c:5374`, `shell_top.c:164` | Reproduced over telnet. SSH by code reading. |
| IPC-2 | #1696 | Out of Lua memory during state set-up ends the shell task; with `lua-admin` the shell lock stays held. | `kernel/src/lua_slm.c:5205`, `lua_stubs.c:1273` | Reproduced, both forms. |
| IPC-3 | #1697 | A `msg_subscribe` callback that yields is called again for the same message, 198 times in the test. | `kernel/src/lua_slm.c:1040`, `:1104` | Reproduced. |
| STOR-2 | #1707 | LittleFS handles turn negative after 32,768 opens of a slot. The slot is lost, and after four losses no file on the mount opens. | `kernel/fs/littlefs_slm.c:264`, `:633` | Reproduced on the host, and again by the critic. |
| STOR-3 | #1690 | `mv dir dir/sub` prints "Moved" and loses the directory. | `kernel/fs/littlefs_slm.c:938` | Reproduced, and again by the critic. |
| STOR-4 | #1703 | `write`, `append`, `put` and `xput` share static buffers, so two sessions store each other's data. | `kernel/src/shell_fs.c:532`, `:612`, `:878`, `:1684` | Reproduced for `put` (32 of 160 samples in the critic's run). The others by code reading. |
| NET-2 | #1708 | `http get` stores a chunked reply with its framing and reports success. | `kernel/src/net_http.c:203`, `:309` | Reproduced. |
| NET-4 | #1687 | `NET_SSHD=ON`: after one lost segment an SSH connection can stall for good, because the 8 KB ring refuses a larger chain every time. | `kernel/net/ssh/sshd.c:365`, `:408` | Reproduced. |
| GPU-1 | #1698 | A KV cache that does not fit the heap halts the OS; the callers' error paths can't be reached. | `runtime/src/slm/kv_cache.rs:83-84` | Reproduced with a small heap. Board sizes by arithmetic. |
| GPU-2 | #1699 | Nested arrays in a GGUF file overflow the task stack into other tasks' stacks. | `runtime/src/slm/gguf.rs:843-875` | Reproduced with a 65.5 KB file. 24 KB is enough on the host. |
| GPU-3 | #1700 | ONNX: an initializer's shape is never compared with its data, so inference reads past the weight block. | `runtime/src/loader/registry.rs:325-371` | Reproduced on the host, and again by the critic. |
| CI-1 | #1701 | `make kernel LOCKDEP=ON` and `PD_WITNESS=ON`, both documented, do not link. | `kernel/tests/test_harness.c:292-302` | Reproduced (builds). |
| CI-4 | #1702 | CI never runs the ARM64 suite with the boards' defaults, AI_SCHED and WORK_STEALING on. 86 tests run only by hand. | `.github/workflows/build-matrix.yml:186-213` | Counted by reviewer and critic separately. The suite passes with both options today. |

## Findings: P3 (no issues filed)

### Boot and platform
- **BOOT-4.** `dtb_parse()` extracts no memory, UART, GIC, timer or CPU count: the tree walk records node names only at depth 0, where the name is empty. It then reports compile-time defaults as "parsed from DTB". `kernel/src/dtb.c:205-219`, `:636`. Reproduced on the host.
- **BOOT-6.** x86-64: the LAPIC spurious vector (0xFF) lies outside the 64-entry IDT, so a spurious interrupt would halt that CPU. `kernel/arch/x86_64/lapic.c:79`, `idt.c:101`. Code reading.
- **BOOT-7.** x86-64: `acpi_init()` reads table entries without the NULL and address checks that `acpi_find_table()` in the same file has. `kernel/arch/x86_64/acpi.c:155`, `:266-281`. Needs malformed firmware tables.
- **BOOT-8.** The `vmm` command prints QEMU's addresses as the memory regions on every platform. `kernel/src/shell_sys.c:3939`.

### Memory
- **MEM-3.** CACHEUS charges most fault feedback (2,831 of 3,462 in a host run) to the wrong eviction, because it matches by pool slot and slots are reused. `runtime/src/mm/eviction/cacheus.rs:169`, `:395`. Correcting it left the fault counts of all 8 traces unchanged. It belongs on epic #1534's correctness list.
- **MEM-4.** When creating a user task fails, its stack page is freed twice. The page allocator catches the second free unless another CPU took the page in between. `kernel/sched/task.c:672`, `:760`. Double free reproduced.
- **MEM-5** (also found as IPC-8). `elf_load()` lacks the `p_filesz <= p_memsz` check that `elf_load_user()` has. `kernel/src/elf.c`. Latent: its only caller loads embedded images.
- **MEM-6.** QEMU only: the boot map's PCIe ECAM block and EL0 user text use the same virtual address, and the comment at `kernel/include/vmm.h:57-60` says otherwise. `kernel/mm/vmm.c:1651`. No effect observed.

### Scheduler
- **SCHED-2.** `slm.task_pin` on a running task returns true, but the task stays on its old CPU until it sleeps or blocks. `kernel/sched/sched.c:3877-3900`. Reproduced.
- **SCHED-3.** The periodic rebalance moves unpinned tasks onto an isolated core. `kernel/sched/sched.c:2968-2990`. Only a bench command isolates a core today. Reproduced.
- **SCHED-4.** "Tasks" in the scheduler statistics counts enqueues, not tasks, and keeps growing. `kernel/sched/sched.c:1311`. Reproduced.

### IPC and user tasks
- **IPC-4.** `component swap` of a component with 9 to 16 topics reads past a stack array and subscribes to whatever is there. `kernel/src/component_runtime.c:1010-1031`. No component has that many topics unless they are added by hand. Reproduced.
- **IPC-5.** `slm.msg_unsubscribe` matches only the handle number, so it can remove another session's subscription. `kernel/src/lua_slm.c:1214-1229`. Reproduced; the possible corruption of the other Lua state was not.
- **IPC-6.** A failed `component swap` leaves the old component unregistered, without its topics. Wildcard subscriptions are lost even when a swap succeeds. `kernel/src/component_runtime.c:1017-1022`. The wildcard part is code reading.
- **IPC-7.** `msg subscribe` accepts a component index that does not exist. Every publish to that topic then waits about 5 s, and there is no `msg unsubscribe`. `kernel/src/shell_component.c:277`. Reproduced.

### Storage
- **STOR-5.** `find` never enters a subdirectory and `tree` prints files as directories, because both use the wrong type constant. `kernel/src/shell_fs.c:1945`, `:2370`. Reproduced. The tests check only the return code.
- **STOR-6.** Killing a session during `xput-bin` or `xget-bin` leaves that command "busy" until reboot and leaks a file handle. `kernel/src/shell_fs.c:1073`, `:1223`. Reproduced for `xput-bin`. Same class as #1500 and #1578.
- **STOR-7.** `model autoload set` on the FAT card uses `f_rename`, which `persistent_lfs_store.c` avoids because a power cut can leave two names on one cluster chain. In a host harness that happened at 0 to 3 of about 80 cut points. `kernel/src/blob_autoload.c:627-665`. The skipped policy after such a cut is #452.

### Networking
- **NET-3.** The `Content-Length` match is case-sensitive. With a lowercase header a transfer that was cut short is reported as a success. `kernel/lib/lwip/src/apps/http/http_client.c:260`. Reproduced. Noted in #1708.
- **NET-5.** A task killed inside `http get` leaves lwIP callbacks writing to its freed stack. `kernel/src/net_http.c:246`, `:309`. Code reading. Same class as #1500, which does not list it.
- **NET-6.** The SSH send callback treats every `tcp_write` error as fatal, where telnet retries ERR_MEM. `kernel/net/ssh/sshd.c:316-328`. No evidence that it happens under any tested load.
- **NET-7.** `adduser` and `passwd` do not reject a name that is empty, starts with `#` or contains `:`. They report ok and the account cannot log in. `kernel/net/ssh/passwd.c:572-598`. Other accounts are not affected.

### GPU and inference
- **GPU-4.** ONNX dimensions are cut from i64 to u32: 2^32 becomes 0 and Flatten divides by zero, which halts the OS. `runtime/src/loader/onnx_parser.rs:826`, `inference/engine.rs:974`. Reproduced on the host. Noted in #1700.
- **GPU-5.** When the GPU L2 evict times out, the scheduler, eviction and MNIST dispatches return the previous result as success. The operator library and the GPU program treat the same condition as an error. `kernel/gpu/nvidia/ga10b_bringup.c:3121-3139`. Never observed. It matters for #1534.
- **GPU-6.** A truncated GGUF loads as good and fails only at the first prompt. `runtime/src/slm/gguf.rs:408-450`. Reads stay bounded. Code reading.

### Build, CI and tests
- **CI-2.** `check-c8-guard` still passes when every PCIe C8 access bracket is removed from the RTL8168 driver. `CLAUDE.md` and `docs/jetson-bringup.md:214` present it as the check of that rule; the script's own header claims less. `scripts/check-c8-guard.py`. Mutation repeated by the critic.
- **CI-3.** With the five `vmm_invalidate_tlb*` functions made local to one CPU (two inline broadcasts, `vmm.c:499` and `:800`, left alone), the full ARM64 suite passes with unchanged counts. `test_tlb_broadcast_all_cpus` has no assertion and always ends in IGNORE. `kernel/tests/test_vmm.c:388-403`. Mutation run.
- **CI-5.** The suite verdict ignores the number of skipped tests. With the SD controller missing, 14 more tests are skipped and the run passes. `scripts/test-verdict.sh:42`.
- **CI-6.** `hw-suite/classify.sh` also exits 0 for an empty, truncated or halted capture. This extends open #1463; its fix should require the summary line and zero halts.
- **CI-7.** 12 build options have no entry in the matrix that claims one cell per option. `scripts/ci/build_matrix.py:10`. The broken ones are those of CI-1.
- **CI-8.** `jetson-uefi-deploy.sh` accepts any PE image, so a QEMU image left in `build/kernel/` can be deployed as the board's default. `scripts/jetson-uefi-deploy.sh:215-262`. The effect on a board was not tried.

## Rejected by the critics

| Id | Claim | Why rejected |
|---|---|---|
| BOOT-5 | EL0 loops are not preempted on Pi 5 and Jetson | Duplicate of #1673, item (b), filed on the day of the review. The code is as the finding said. |
| NET-8 | No TCP keepalive, so a vanished peer keeps its session slot | Duplicate: `docs/security.md:61-63` documents the missing idle timeout and #923 covers it. |

Narrowed, and reported above in the narrower form: BOOT-6 (the 8259 vectors can't be delivered), MEM-1 (ADR 0019 names the gap), NET-6 and NET-7 (smaller effect than claimed), STOR-7 (half of it is #452), CI-6 (extends #1463).

## What has improved since November

| Then (`c69438a2`) | Now | Evidence |
|---|---|---|
| No CI; a manual `/ci` command | One workflow, 118 build cells, 8 required checks, and a failed cell fails the run | `.github/workflows/build-matrix.yml`; ruleset of 2026-12-17; #1604, #1652 |
| 7 prerequisites of `make test` | 48 | Counted at both commits |
| 2,821 tests pass in the default ARM64 run | 3,523 pass, 0 fail (29 skipped, against 17) | Both kernels built and run with the same command |
| `PLATFORM_HAS_NC_MEMORY` in 22 kernel files | 1 | `git grep`; ADR 0007, #1225 |
| `TASK_CONTEXT_OFFSET` held only in prose | A static assertion | `kernel/include/task.h:456` |
| No record of lock order | lockdep-lite, on in test kernels, plus lint checks for Rust locks and prints under the GPU lock | `kernel/src/lockdep.c`; `make check-rust-locks`, `check-gpu-lock-print` |
| A migrated task could be switched in while its old CPU was still saving it, and `task_current()` could return another CPU's task | Both closed, with forced-race tests in CI | ADR 0008; `kernel/sched/task.c:973-987`; #1545 |
| EL0 stack and thread registers not saved per task | Saved and restored | #1586 |
| Idle Pi 5 and Jetson CPUs waited for their own tick to see new work | Woken by an interrupt | #1396; `kernel/include/smp.h:205-233` |
| Pi 5 `/mnt/files` was a RAM disk | On the SD card, saved by `sync`, `shutdown` and `reboot` | #1577, #1588 |
| A power cut during kernel promote could leave no bootable kernel | One single-sector switch | #1576 |
| Jetson booted two ways, with state left behind by Linux | UEFI-direct only; other entries are refused | ADR 0018; `main.c:276` |
| x86-64 gave the allocator reserved memory | Only usable ranges | #1569 |
| SLM decode on the CPU was scalar | NEON kernels, checked against a scalar reference at boot and in the build | #1632, #1669; `make check-neon-kernels` |
| A killed prompt kept its lock, session and memory | They are given back, in bounded time | #1640, #1659 |
| The architecture record was from April | Rewritten, with ADRs 0007 to 0018, and the documentation refresh finished | #1245, #1557, #1649 |

### What has not improved

| November measure | Then | Now |
|---|---|---|
| `kernel/src/shell_sys.c`, lines | 12,120 | 12,743 |
| `runtime/src/lib.rs`, lines | 10,697 | 11,863 |
| `kernel/sched/sched.c`, lines (`#if` lines) | 2,940 (84) | 4,188 (65) |
| CMake options | 29 | 44 |
| Makefile `?=` knobs | 24 | 42 |
| Separate Rust declarations of `shell_printf` | 13 | 13 |
| Entries in `kernel/src/` | 70 | 81 |
| Lines in the three CLAUDE.md files | 1,912 | 2,319 |
| Open issues | 214 (2026-11-08) | 314 (before this review filed 20) |

The counts use the same command at both commits, so some differ slightly from the figures printed in November.

November's recommendations 1 (coherency) and 8 (architecture record) are done. Recommendations 4 (rules into checks) and 9 (lock audit) are largely done, with follow-ups open under #1365. Recommendation 5 (configuration matrix) is half done: CI now builds the matrix, but 16 CMake options were added and one retired (`JETSON_XHCI_REBOOT_ON_NOOP`). Recommendation 7 (measure the ticket question) is still done by hand; this review repeats the counts once. Recommendations 2 (`shell_sys.c`), 3 (FFI) and 6 (`kernel/src`) have not started.

This review's findings support 4 and 5 again: CI-2 is a rule whose check does not check it, and CI-1 is an option nobody built. They give little new support to 2, 3 and 6. Of the 51 findings, one is in `shell_sys.c` and none is an FFI mismatch, though not every C/Rust structure pair was compared.

## Readiness for epic #1534

The start trigger has four conditions, and all must hold. **Verdict: not ready. One of four holds.**

| Condition | Holds? | Evidence |
|---|---|---|
| The scheduler gauntlet is merged and its follow-ups are closed | **No** | Merged 2026-12-15 (#1545). Still open: #1262, #1495, #1499, #1500, #1504, #1507, #1514, #1516, #1517, #1511, #1523, #1546, and epic #1365. The gauntlet's record (`sched-1.md`) also cites #1260, #1497 and #1498, which are open. |
| No open P0 or P1 bug in memory, the GPU path or the scheduler | **No** | Two scheduler P1s: #1262, and #1686 from this review. None in memory or the GPU path. |
| The D2 documentation refresh is finished | **Yes** | #1419 closed 2026-12-16; batches 7a and 7b in #1557, batch 9 in #1649. |
| `make test` and CI green on main for two weeks without a flaky rerun | **No** | See below. |

**CI history since 2026-12-08.** Of 15 nightly runs on main, 14 ended green on the first attempt and one was cancelled (47954804069). Six of the 14 tested the same commit. Only the 5 since 2026-12-17 prove a passing matrix: before that a failed cell left the run green (run 49198908877 is one example, and #1597 lists 10 such cells). On pull requests, 13 runs passed only on a second attempt, mostly for package-server errors (#1549). Three runs had an intermittent test failure:

- run 47953260721 (#1367);
- run 50003320401, `test_el0_sp_kept_with_two_tasks_on_one_cpu`, passed on a rerun of the same commit. This was a real race, found and fixed the same day (#1599, #1580);
- run 50023758823, `test_inject_p4_descending_writer_fails`, on a documentation branch.

No issue names the last test. CI has no run per merge, and local `make test` runs on main are not recorded. The earliest date this condition can hold is 2026-12-31, two weeks after the gate became real.

**What would make it ready:** fix #1686; decide #1262, whose suspected cause was fixed but never linked to the hardware failure; close the remaining gauntlet follow-ups or accept them by name, since the owner has already accepted the cost behind several; then two clean weeks.

**For the epic's own scope:** #1524, #1527, #1528 and #1530 are still open, as the epic expects. MEM-3 (feedback charged to the wrong eviction) should join its correctness list. GPU-5 and #1185 (no recovery after a dispatch timeout) should be fixed before eviction runs on the GPU.

## Coverage

Not covered, so silence about these is not a clean bill:

- **Boards:** SD card timing and removal, NIC and USB drivers under load, GPU behaviour.
- **x86-64:** read in part, not run.
- **Boot:** the kexec and Pi 5 linker scripts, part of PCIe C8 bring-up, `camrtc`.
- **Memory:** a field-by-field comparison of the C and Rust structures; the cause of #1074.
- **Scheduler:** `lockdep.c`, most of `runtime/src/sched`, parts of `kernel/sched/ai`, and builds with COOP_PREEMPT or `JETSON_HW_TICK=OFF`.
- **IPC and shell:** argument handling in `shell_sys.c`, about a third of `lua_slm.c`.
- **Storage:** no power-cut simulation of the persistent store or kernel promote (read only); most of `slm xload`.
- **Networking:** wolfSSH and wolfCrypt internals; the jitter entropy source (#1648).
- **GPU:** most of the GA10B cold bring-up, the operator-library pool, parts of `slm_shell.c`. Hailo is shelved.
- **Tests:** most test bodies were searched by pattern, not read one by one.
