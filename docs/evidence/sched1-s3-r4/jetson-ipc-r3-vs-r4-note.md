# Jetson `bench ipc same` round 3 → round 4: what changed on the path

Hardware (orchestrator, boot means, n = 4 a side, base fbbd0ebf): jetson-nano-2 `bench ipc same 1000` 622.25 → 683.08 ns (+60.83) at 1594e5d2, against +50.67 at round 3 (1db0da4e, production code = 731bf2ce). Pi: +38.75 at round 4, +39.67 at round 3. So Jetson is about 10 ns worse at round 4 and Pi is unchanged. Base on Jetson: 622.67 (round-3 session) and 622.25 (round-4 session).


> **Round 5 update (measured).** The (a)/(b) part of the test below was run on jetson-nano-2 in one session, with 4 + 4 alternating boots (`docs/evidence/sched1-s3-r5/`). The conditional clear (a) was 7.17 ns slower per `bench ipc same` round trip than the unconditional clear (b): 682.83 against 675.67 ns, t −13.4. `bench context` did not differ beyond the boot spread (+0.67 ns for (b), t 1.89). So most of the ~10 ns round-3 → round-4 Jetson rise was the conditional clear itself, not the 2 to 4 ns estimated below. The code-layout hypothesis is largely superseded; at most it covers the remaining few ns of a cross-session difference, which has not been tested. The final code stores unconditionally.

## Method

JETSON_ORIN_NANO production images built in this scratch area (`make kernel PLATFORM=JETSON_ORIN_NANO BUILD_DIR=build-j`):
- `trees/r3j` at 731bf2ceb634fdcf58e232641d00c84b5d518053;
- `trees/r4j` at 1594e5d2579761b0c3c055837835336d966c0859.

Both are clean checkouts; the only untracked path is build-j/. Functions are compared with `objdump -d --no-show-raw-insn` after masking addresses, symbol names in `<>` and `#0x` immediates. "Same" below means the same instruction sequence under that masking, not byte-identical: branch targets and adrp pages differ because the code moved.

## Findings

1. **No changed instructions in the path's other functions.** These have the same instruction sequence and the same size in both images:
   - task_wake_locked, task_block_begin, task_wait_quiesce;
   - msg_send, msg_recv;
   - schedule, switch_to, pick_next_task, sched_finish_switch, scheduler_add_task_to_cpu.

   struct task is unchanged: task.h adds only `TASK_INSPECT_BACKOFF_MIN/MAX` and a prototype.
2. **task_inspect_backoff is not on the path.** Only task_kill, scheduler_terminate_task and sched_set_task_affinity call it, and `bench ipc same` calls none of them.
3. **The one changed function is add_to_cpu_queue_locked (216 → 260 bytes).** A woken task reaches it with in_transit = 1.
   - Round 3 runs `add` + `stlrb wzr`, unconditionally.
   - Round 4 runs `ldrb w0, [x0, #969]` and `cbnz w0` (taken) into an out-of-line copy of the rest of the function, which starts with `add x0, x20, #0x3c9` + `stlrb wzr, [x0]`.
   - Per wake that is +2 instructions (the `ldrb` and the `cbnz`) and one taken branch; `bench ipc same` has two wakes per round trip.
   - The store-release is still executed on this path in both rounds.
   - The `ldrb` reads a byte the waker stored shortly before on the same CPU. In this benchmark the branch always goes the same way.
4. **QEMU icount agrees** (`qemu-icount-ipc-*.txt`, 1 instruction = 1 ns): 1733 (base fbbd0ebf), 1803 (round 3, round-3 evidence), 1809/1810/1809 (round 4, c81b2148 = 6f513042 production source). That is +6 to +7 instructions per round trip.
5. **Expected cost of item 3: about 2 to 4 ns per round trip.** This is a rough estimate (a few cycles per wake at the Jetson's clock), not a measurement. It does not account for +10 ns.

## Hypothesis (not a finding): code layout

The functions on the path sit at different addresses in the two images. Per function, the round-3 and round-4 address, the offset within a 64-byte block in parentheses, and the size:

| Function | 731bf2ce (round 3) | 1594e5d2 (round 4) |
|---|---|---|
| task_wake_locked | 0x80025a28 (line +40), 52 B | 0x80025a68 (line +40), 52 B |
| task_block_begin | 0x800259e8 (line +40), 64 B | 0x80025a28 (line +40), 64 B |
| task_wait_quiesce | 0x800259cc (line +12), 28 B | 0x800259cc (line +12), 28 B |
| msg_send | 0x8003ec90 (line +16), 12 B | 0x8003ed30 (line +48), 12 B |
| msg_recv | 0x8003eca0 (line +32), 884 B | 0x8003ed40 (line +0), 884 B |
| schedule | 0x80028fa0 (line +32), 3624 B | 0x80029020 (line +32), 3624 B |
| switch_to | 0x800112a8 (line +40), 264 B | 0x800112a8 (line +40), 264 B |
| pick_next_task | 0x800265cc (line +12), 100 B | 0x8002662c (line +44), 100 B |
| sched_finish_switch | 0x80027520 (line +32), 16 B | 0x800275c0 (line +0), 16 B |
| scheduler_add_task_to_cpu | 0x80027b20 (line +32), 36 B | 0x80027bc0 (line +0), 36 B |
| add_to_cpu_queue_locked | 0x80026830 (line +48), 216 B | 0x80026890 (line +16), 260 B |

The 64-byte block is a reference granularity chosen for this table. The A78AE's real fetch, micro-op cache and branch-predictor granularities are not established here.

**Hypothesis:** part of the Jetson rise is a front-end effect of these shifts, and the Pi's layout change happens not to cost anything. Nothing here tests that.

Two observations are consistent with it but do not prove it:
- The Pi runs the same +2 instructions and did not change.
- The Jetson base was stable across the two sessions, so the rise is not drift in the board or the session.

The figures also mix two sessions on 2026-12-14 (round 3 from 07:14Z, round 4 from 10:56Z, 3.7 h apart; first Jetson capture of each), so the 10 ns is a cross-session comparison.

## Test that would separate them (not run)

One alternating jetson-nano-2 session, 4 boots each:
- (a) 1594e5d2;
- (b) 1594e5d2 with the unconditional clear restored (one source change, `add_to_cpu_queue_locked` only; not pushed);
- (c) 731bf2ce.

Reading:
- (b) ≈ (a): the instructions are not the cause, and layout or noise stays the candidate.
- (b) ≈ (c): the conditional clear is the cause. Then the trade is `bench context` without the store-release against `bench ipc same` with it.
- If (a), (b) and (c) are all equal, the 10 ns was between sessions.
