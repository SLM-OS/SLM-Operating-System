# #1641: bounded kills of SLM prompts, and the gaps after #1636

Evidence for the #1641 changes. Each fix was turned off by itself in a
throw-away build (`mutations.patch.txt`, selected by `KD_MUT`), and the 22
tests of `kernel/tests/test_prompt_kill.c` were run in QEMU ARM64 (4 CPUs) in
two images, A (the first 11 tests) and B (the other 11). `fixed-qemu.txt` is
the same build with nothing turned off: 22 of 22 pass.

The runs are from 2026-12-21, on the sources of commit `0c802ce9`. The review
fixes after it (`0bdd7fa8`) changed one line these logs show: the "cannot be
killed by force" message now includes the 1000 ms retry (1030 ms, not 30 ms).

`fix-proof-qemu.txt` has the output for each value:

| `KD_MUT` | Turned off | What fails |
|---|---|---|
| 1 | Item 1: the request is kept for `TASK_KILL_LEAKED` | `test_leaked_kill_keeps_the_request`: "a TERMINATED task opened a section" |
| 2 | Item 2: a claim whose killer is gone binds nobody | `test_abandoned_claim_binds_nobody`: "a dead killer's claim still refuses the prompt" |
| 3 | Item 3: load, unload, configure and GPU profile in a section | the configure and profile tests ("the task was killed inside its prompt", next prompt refused); the load test never ends (rc 124: the registry lock stays taken); the forced-unload test |
| 4 | #1636 itself: no section at all | 9 tests of image A, among them `test_kill_while_holding_the_registry_lock` (item 4), after which image A hangs (rc 124); 8 tests of image B |
| 41 | Item 4: the request is dropped when the exit refuses | `test_mutex_held_at_the_end_refuses_the_kill` |
| 42 | Item 4: the request is dropped when `task_kill()` refuses | the two mutex tests and `test_abandoned_claim_binds_nobody` |
| 43 | Item 4: a word is read only for its own generation | `test_request_does_not_outlive_its_task` and 8 others, among them the count assert of `test_kill_races_the_prompt_start` ("no kill came before the prompt") |
| 5 | Item 5: a `pi_mutex` holder is refused before the request | `test_mutex_holder_is_refused_and_its_prompt_goes_on`: "the refused kill stopped the prompt" |
| 61 | Escalation: the hard kill after the bound | the stuck, spinning, registry-lock, unload and bound tests |
| 62 | Escalation: the recovery after the hard kill | the stuck and spinning tests; the registry-lock test hangs (rc 124), which is the silent hang the recovery prevents |
| 7 | Escalation: a section's own longer bound | `test_section_bound_extends_the_wait` |

A mutation can also fail tests after the first one it breaks, because a task
or lock is left over.

## On pi-5-2

2026-12-21, build `49276958` (image sha256 `da39a8a8...`), one cold boot,
SmolLM2-135M-Instruct Q4_K_M with `--gpu cpu`:

- `pi-5-2-cycles-49276958.txt`: 5 of 5 kill-then-prompt cycles pass
  (`../prompt-kill-1636/tools/pi_kill_cycles.py`); each kill took 0.06 to
  0.10 s.
- `pi-5-2-forced-kill-49276958.txt`: `tools/pi_forced_kill.py` starves a
  running prompt of its CPU with a priority-7 task, so it never reaches its
  stop check. The kill ends it by force after 5.06 s; the ARM clock is back at
  1500 MHz, the session asks for a reload, and a prompt runs after `slm close`
  and `slm launch`.
- `pi-5-2-console.txt`: the serial console during that forced kill.

An earlier build of the branch, `c2d03490`, passed the same cycles and two
forced kills on the same day, before `main` was merged in again.

## Console lines

The console lines of a forced kill, from `fixed-qemu.txt`:

```
[WARN] kill: task 'prompt_kill' (id=34) did not stop within 200 ms; killed without its cleanup (#1641)
[slm] session 0 was lost with the killed task that used it and needs a reload: slm close 0, then slm launch
```
