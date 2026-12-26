# Component Isolation

EL0/EL1 privilege separation: what isolates a user-mode task from the kernel,
and what does not yet.

**Status:** EL0 tasks work on every ARM64 platform, with their own page
tables, a syscall interface and fault containment. Components still run
inside the kernel and do not use any of it (see
[Known Limitations](#known-limitations)). x86-64 has no user mode.

---

## Overview

A task running at EL0 cannot execute privileged instructions, cannot read or
write kernel memory, and cannot reach device registers. It asks the kernel for
services with `SVC #0`. If it faults, the kernel ends that task and keeps
running.

Only the shell commands `run` (`kernel/src/shell_exec.c`), `usertest`,
`mmaptest` and `userelf` (`kernel/src/shell_sys.c`) create EL0 tasks today.
The example program is `user/hello/` (`start.S`, `main.c`, linked with
`user/user.ld`); the build embeds its ELF file through
`kernel/src/user_hello_embed.S`, and `run hello` and `userelf` run it. `run`
passes no arguments to a program and refuses any that are given.

On Pi 5 and Jetson the kernel runs at EL2 with VHE, and on QEMU at EL1. The
steps below are the same on both: "the kernel" means whichever of the two
applies, and `_EL1` register names follow the code
([`mmu.md`](mmu.md#exception-level)).

---

## Syscalls

| Register | Purpose |
|---|---|
| `x8` | Syscall number |
| `x0`-`x5` | Arguments |
| `x0` | Return value; negative means an error |

The ABI is SLM-OS's own, not Linux's. There are ten syscalls: `SYS_EXIT`,
`SYS_YIELD`, `SYS_SEND`, `SYS_RECV`, `SYS_INFER`, `SYS_SLEEP`, `SYS_LOG`,
`SYS_TOUCH_BLOCK`, `SYS_MMAP` and `SYS_MUNMAP` (numbers 0 to 9;
`SYS_MAX` is 10). An unknown number returns -1. Arguments, return values and
the interrupt state a syscall runs with are in
[`api/syscalls.md`](api/syscalls.md).

`kernel/include/user_syscall.h` has an inline stub for each one except
`SYS_TOUCH_BLOCK`. The stubs are forced inline because built-in EL0 code runs
from its own section (`.text.user`), and a stub compiled as a separate
function would land in kernel text, which EL0 cannot execute.

---

## Address space

Each EL0 task has its own top-level page table and an ASID. The kernel's
entries are copied into it, inaccessible from EL0; the task's own pages sit in
the user window that starts at 256 GB (`USER_VA_BASE`):

- code: `.text.user` for a built-in task, or the segments of an ELF file
- one 4 KB stack page
- anonymous memory from `SYS_MMAP`

`schedule()` loads the task's table and ASID when it switches to the task.
`task_destroy()` frees the pages the task owned, its tables and the ASID. The
layout is in [`mmu.md`](mmu.md#user-address-spaces).

---

## Exception Handling

Three EL0 exception vectors are installed in `kernel/arch/arm64/vectors.S`.
Their C handlers are in `kernel/arch/arm64/exceptions.c`.

### EL0 Synchronous (`el0_sync`)

`el0_sync_handler()` reads the Exception Class (EC) field of `ESR_EL1`:

- **EC 0x15 (SVC from AArch64):** a syscall. `syscall_dispatch()` runs the
  handler and writes the result to `frame->x0`; `restore_regs` and `ERET`
  return to EL0.
- **Any other EC** (data abort, instruction abort, illegal instruction,
  PC or SP alignment fault): `handle_user_fault()` ends the task.

### EL0 IRQ (`el0_irq`)

Uses the same handler as a kernel-mode interrupt (`el1_irq_handler()`). The
timer tick preempts an EL0 task: on QEMU inside the handler, on Pi 5 and Jetson
in `preempt_el0_irq_exit()` right after it (#1673). Pi 5 and Jetson builds
without `SECONDARY_PREEMPT` are not covered: an EL0 loop without system calls
can keep its CPU there.

### EL0 SError (`el0_serror`)

An asynchronous external abort. `el0_serror_handler()` calls
`handle_user_fault()`.

### Fault handling (`handle_user_fault`)

1. Finds the faulting task with `task_current()`.
2. Prints the exception type, the PC, the syndrome, the fault address (for
   aborts) and the saved processor state.
3. Calls `task_exit()`. The scheduler picks another task.

This contains a fault taken **at EL0**. A fault the kernel takes on a bad
pointer argument while it serves a syscall is fixed up and the call returns
-1 ([Pointer Validation](#pointer-validation)); any other fault taken in the
kernel is a kernel fault and stops the CPU.

---

## User Task Creation

```c
struct task *task_create_user(const char *name, task_entry_t user_entry,
                              void *arg, uint8_t priority);

struct task *task_create_user_elf(const char *name, const void *blob,
                                  size_t blob_len, uint8_t priority);
```

Both are ARM64 only and return a task that is ready but not queued; the
caller passes it to `scheduler_add_task()`.

1. The task is created as a kernel task whose entry is `user_task_wrapper()`.
   Its page table, ASID and stack page are set up, and `is_user` is set.
   `task_create_user_elf()` loads the ELF file with `elf_load_user()`
   (`kernel/src/elf_user.c`).
2. The first time the task runs, `user_task_wrapper()` runs in the kernel and
   calls `user_task_enter()` (`kernel/arch/arm64/user_entry.S`).
3. `user_task_enter()` masks interrupts, because one taken before the `ERET`
   would overwrite the two registers written next (#1580). It writes the
   entry point to the exception link register, sets the saved processor state
   to `SPSR_EL0T` (EL0, interrupts enabled), sets `SP_EL0`, puts the argument in `x0` and clears the other
   general-purpose registers so that no kernel values leak.
4. `ERET` enters EL0, where interrupts are on.

EL0 code ends with `sys_exit()`.

### State kept across a context switch

A user task can lose the CPU inside a syscall or, on QEMU, at an interrupt
taken from EL0, and can resume on another CPU. The exception frame on its
kernel stack holds `x0`-`x30`, the return address, the saved processor state
and the FP/SIMD registers. `SP_EL0` and `TPIDR_EL0` are per-CPU registers
that EL0 code uses and the frame does not hold, so `switch_to()` saves and
restores them with the rest of `struct cpu_context`, for kernel tasks too. A
kernel task carries zeros, so a new user task never starts with another
task's values. `schedule()` loads `TTBR0_EL1`. Before #1562 the two registers
were not saved, and a user task could resume with another task's stack
pointer.

---

## Pointer Validation

Syscall handlers never use a pointer from EL0 directly (ADR 0019 stage 1
part (a), #1673). They copy arguments in with `copy_from_user()` and results
out with `copy_to_user()` (`kernel/include/uaccess.h`). Both check that the
range lies in the user window and then access it with `LDTR` / `STTR`, which
the CPU checks against the calling task's own mappings and permissions. A
pointer that is NULL, a kernel address, unmapped, read-only where the kernel
must write, or that runs off the task's mapping makes the call return -1; the
fault inside the copy is fixed up and the kernel continues
([`api/syscalls.md`](api/syscalls.md#pointer-checks)). So an EL0 task can no
longer:

- make the kernel read or write kernel memory through a pointer argument;
- stop a CPU by passing an unmapped address.

The kernel also runs with Privileged Access Never set, so a handler that
forgot the copy routines faults instead of working, and the entry from EL0
clears the branch history ([`security.md`](security.md#user-memory-and-speculation)).

This is one part of one stage. EL0 tasks are still not a boundary against
hostile code: the ten calls of this page have no handles, rights or limits,
and everything else runs in the kernel.
[ADR 0019](adr/0019-user-mode-isolation.md) describes the rest; #1673 tracks
stage 1.

---

## Known Limitations

- **Kernel RAM must not be writable at EL0.** Arm treats any region writable at EL0 as PXN at EL1, so with AP=01 on the kernel's RAM mapping the kernel can't fetch its own code. This was measured on QEMU by forcing the AP bits with a temporary patch: `-d int` shows repeated Prefetch Aborts (ESR `0x8600000e`, permission fault) right after MMU enable, with no output because the vectors are on those pages too. With AP=11, which has the same AP[1]=1 but isn't writable at EL0, fetches work and the first fault is a Data Abort on a kernel write (ESR `0x9600004e`). `make_block_desc` rejects `VMM_FLAG_USER`, so setting that flag on the mapping panics before MMU enable. **The production design avoids this by construction**: kernel mappings stay AP=00, and user mappings go only in the user region of each per-task L1 table, which copies the kernel's entries unchanged.
- **Components run in the kernel.** The component runtime
  (`kernel/src/component_runtime.c`) creates ordinary kernel tasks, so a
  crashing component can still bring down the system.
- **No handles, rights or limits.** Pointer arguments are checked (above),
  but any EL0 task may make any of the ten calls with any numbers (#1673
  parts (b) and (c)).
- **x86-64:** no user mode. `task_create_user()` is ARM64 only.
- **No restart:** a faulting EL0 task is ended and not restarted.

---

## Source Files

| File | Purpose |
|---|---|
| `kernel/include/syscall.h` | Syscall numbers, dispatch prototype, `SPSR_EL0T` |
| `kernel/include/user_syscall.h` | Inline syscall stubs for EL0 code |
| `kernel/src/syscall.c` | Dispatch table and handlers |
| `kernel/include/trap.h` | Trap frame struct (matches `vectors.S`) |
| `kernel/arch/arm64/vectors.S` | Exception vectors |
| `kernel/arch/arm64/exceptions.c` | EL0 handlers and `handle_user_fault()` |
| `kernel/arch/arm64/user_entry.S` | Entry to EL0 through `ERET` |
| `kernel/sched/task.c` | `task_create_user()`, `task_create_user_elf()`, `user_task_wrapper()` |
| `kernel/src/elf_user.c` | ELF loader |
| `kernel/mm/vmm.c` | Per-task page tables and ASIDs |
| `kernel/src/user_smoke.c` | Built-in EL0 test programs |

How the per-task address spaces were built up is recorded in
[`archive/plans/pi5-el0-execution-plan.md`](archive/plans/pi5-el0-execution-plan.md).

---

*Last updated: 25 December 2026*
