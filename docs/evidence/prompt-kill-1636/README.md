# #1636: a killed SLM prompt gives back what it holds

Evidence for the fix to #1636: after the task running an SLM prompt was
killed, every later prompt was refused until a reboot.

## Cause

A prompt's resources were given back only by Rust destructors and by code
at the end of `rust_slm_prompt_ex_seq`: the one-prompt gate
(`ffi_cb::try_install`, cleared by `ffi_cb::clear()`, `runtime/src/lib.rs`
lines 7878 and 7895 on main `20ca0aaf`), the session lease
(`impl Drop for SessionLease`, `runtime/src/slm/session.rs:758`), the
`slm::registry` lock guard and the prompt's heap. `task_kill`
(`kernel/sched/task.c`) stops the task where it is, and the runtime is
`panic = "abort"` with no unwinding, so none of them ran. The gate stayed
set (every later prompt got `SLM_ERR_BUSY`, "a prompt is already
running"), the session stayed busy, and about 9.5 KB of Rust heap leaked
per kill.

## Fix

A prompt runs in a kill-deferred section (`kernel/include/kill_defer.h`).
The shell's `kill` and Lua's `slm.task_kill` go through
`task_kill_deferring()`: a kill of a task inside a section becomes a
request, the decoder's poll sees it and stops as for `slm stop`, the
prompt returns through its normal release, and the task ends at
`kill_defer_exit()`. Normal end, error, `slm stop` and kill now leave
through the same code.

## Files

- `fix-proof-qemu.txt`: the 7 new tests in `kernel/tests/test_prompt_kill.c`
  with the fix reverted (the prompt called directly instead of through
  `kernel_ffi::kill_deferred`): all 7 fail, with the session left busy,
  the next prompt refused (`rc -3`) and the heap grown. With the fix all
  pass in `make test`.
- `main-20ca0aaf-pi-5-2.txt`: pi-5-2, main `20ca0aaf` (image sha256
  `f6e86bb7...`): 2 kill-then-prompt cycles, both refused ("a prompt is
  already running").
- `fix-cfa6e253-pi-5-2.txt`: pi-5-2, fix `cfa6e253` (image sha256
  `7b19d72a...`): 5 kill-then-prompt cycles, all pass; the ARM clock
  reads 2400 MHz during each prompt and 1500 MHz right after each kill
  and after each following prompt.
- `boots/`: runs 2-10 of the 10-cold-boot series of the fix image
  (`boot_test`, 3 calls of 3); run 1 was the boot before the cycles.
  Each reached `slmos>`, and the only `[ERROR]` line is the known pcie1
  link training timeout (#1622).
- `tools/pi_kill_cycles.py`: the board script (telnet shell, uses the
  #1544 upload and shell helpers).

Model: SmolLM2-135M-Instruct Q4_K_M, sent over the network with
`slm-xload`, `slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu`.
