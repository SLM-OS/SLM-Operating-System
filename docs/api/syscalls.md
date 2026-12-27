# System Call API Reference

The system calls that EL0 (user-mode) tasks use to ask the kernel for
services. There are ten. They exist on ARM64 only; x86-64 has no user mode.
How EL0 tasks are created and contained is in
[`../component-isolation.md`](../component-isolation.md).

**Source files:**
- `kernel/include/syscall.h`: numbers, `mmap` constants, dispatch declaration
- `kernel/include/user_syscall.h`: user-mode stubs
- `kernel/src/syscall.c`: handlers and dispatch table
- `kernel/include/trap.h`: trap frame layout

---

## Calling convention

| Register | Purpose |
|---|---|
| `x8` | Syscall number (0-9) |
| `x0`-`x5` | Arguments |
| `x0` | Return value; negative means an error |

`SVC #0` raises a synchronous exception into the kernel, which runs at EL1 on
QEMU and at EL2 with VHE on Pi 5 and Jetson. `el0_sync_handler()`
(`kernel/arch/arm64/exceptions.c`) sees exception class `0x15` and calls
`syscall_dispatch()` with the saved trap frame.

**Interrupt state:** the exception masks D, A, I and F; `el0_sync_handler` then
gives the syscall the DAIF a kernel task started on the same CPU runs with
(`arch_el0_syscall_daif` in `kernel/include/arch.h`): D, A and F from the state the task
had at EL0 (SPSR), and I from SPSR too unless the task runs masked by design
(`task_runs_masked`), when I stays masked. EL0 runs with all four clear, so the syscall
runs with DAIF 0x000, or 0x080 for a masked task. A kernel task runs with 0x000 where
`task_entry_unmasks_irq()` is true for the CPU it starts on: QEMU, and every CPU of a
Pi 5 or Jetson build with `SECONDARY_PREEMPT` or `PI5_FIQ_TIMER` (the default builds).
On a Pi 5 or Jetson build without either (for example Jetson `JETSON_HW_TICK=OFF`) it
is true on CPU 0 only, and a task started on a secondary keeps `context.daif = 0x080`
(I masked) and is marked masked. FIQs are therefore open in a syscall exactly as in
any kernel task, Jetson included (`arch.h` gives the argument);
`test_s5_syscall_infer_with_engine_lock_held` reads DAIF inside a kernel task and inside
the syscall on the same CPU and requires them equal and equal to the rule's value. So a
syscall of an unmasked task runs with interrupts on, can be preempted by the tick, and
yields and sleeps like any task, and masks them again before `restore_regs` + `ERET`
(#1439). Before #1439 syscalls ran masked end to end: `SYS_INFER` spun on runtime locks (the inference
engine lock) without yielding, and a holder preempted on the same CPU never ran again.
A task that runs masked by design (`task_runs_masked`) keeps IRQs (only) masked, and its
syscall still yields on those locks: `lock_yielding` tests `irq::task_irqs_on()`
(`runtime/src/sync.rs`), which is true for such a task, so it is descheduled at its own
yields as in its own code (measured on a Jetson `JETSON_HW_TICK=OFF` build, DAIF 0x080).

**Return path:** the handler's result is written to `frame->x0`. `ERET`
restores the registers from the trap frame and continues after the `SVC`. All
other registers keep their values.

---

## Syscall table

| Number | Name | Stub | Description |
|---|---|---|---|
| 0 | `SYS_EXIT` | `sys_exit(code)` | End the calling task |
| 1 | `SYS_YIELD` | `sys_yield()` | Give up the CPU |
| 2 | `SYS_SEND` | `sys_send(topic, data, len)` | Publish a message |
| 3 | `SYS_RECV` | `sys_recv(topic_out, buf, len, timeout_ms)` | Take a waiting message |
| 4 | `SYS_INFER` | `sys_infer(model_idx, in, in_len, out, out_len)` | Run a model |
| 5 | `SYS_SLEEP` | `sys_sleep(ms)` | Sleep |
| 6 | `SYS_LOG` | `sys_log(str, len)` | Print to the console |
| 7 | `SYS_TOUCH_BLOCK` | none | Mark a model memory block as recently used |
| 8 | `SYS_MMAP` | `sys_mmap(hint, len, prot, flags)` | Map zero-filled pages |
| 9 | `SYS_MUNMAP` | `sys_munmap(addr, len)` | Unmap pages from `SYS_MMAP` |

`SYS_MAX` is 10. A number at or above it prints `[SYSCALL] Invalid syscall`
with the task's name and returns -1.

Kernels built with `USER_BENCH=ON` (ARM64 test kernels, and production images
only on request) also answer the numbers `0x100` to `0x10b`, which belong to
the `ubench` command
([`../benchmarks.md`](../benchmarks.md#user-mode-system-call-and-round-trip-ubench)).
They are not an interface for programs: all but the empty call (`0x100`)
return -1 to any task that `ubench` did not start. They are listed in
`kernel/include/bench_user.h`; `0x103`, `0x104` and `0x106` were the calls
without the kernel's checks and are no longer answered (#1673). Test kernels
also answer `0x200` (`SYS_TEST_DIRECT_READ`), a deliberately wrong handler
that the PAN tests call ([Pointer checks](#pointer-checks)); it is not in any
other image.

---

## Syscall descriptions

### SYS_EXIT (0)

```c
void sys_exit(int code);
```

Prints the task's name and `code`, then ends the task with `task_exit()`. The
code goes nowhere else. Does not return.

### SYS_YIELD (1)

```c
void sys_yield(void);
```

Calls `yield()`. Returns 0.

### SYS_SEND (2)

```c
int sys_send(const char *topic, const char *data, uint32_t len);
```

| Argument | Register | Description |
|---|---|---|
| `topic` | `x0` | NUL-terminated topic; the NUL must be within the first `MSG_ROUTER_TOPIC_LEN` (16) bytes |
| `data` | `x1` | NUL-terminated payload |
| `len` | `x2` | Payload size **including** the NUL, 1 to 512: `data[len - 1]` must be 0 |

The kernel copies the topic (up to its NUL) and the `len` payload bytes into
its own memory, checks the copies, publishes them through the Rust message
router (`msg_router_publish()`) and waits for the subscribers, one after the
other. For each subscriber it waits up to 5 seconds for room in that
subscriber's mailbox (a message it has not acknowledged yet) and then up to
5 more for the acknowledgement of this one, so the call can take up to 10
seconds per subscriber. A topic has at most 4 subscribers and the router 8
wildcard subscribers, which bounds one call at 12 subscribers, 120 seconds
(`publish_wait()` in `runtime/src/msg_router.rs`). The caller yields its CPU
while it waits.

**Returns** the number of subscribers that acknowledged; 0 means that nobody
did. -1 means that an argument was rejected: a pointer the kernel could not
read ([Pointer checks](#pointer-checks)), a topic without a NUL in its first
16 bytes, `len` 0, a payload whose last byte is not 0, or `len` above 512.
The router's payloads are at most 511 bytes; before #1673 a longer one
returned 0 instead of -1.

### SYS_RECV (3)

```c
int sys_recv(char *topic_out, char *buf, uint32_t len, uint32_t timeout_ms);
```

| Argument | Register | Description |
|---|---|---|
| `topic_out` | `x0` | Buffer for the topic, at least 16 bytes |
| `buf` | `x1` | Buffer for the payload |
| `len` | `x2` | Size of `buf`, at least 1 |
| `timeout_ms` | `x3` | Ignored |

Takes one waiting message addressed to the component that the calling task
runs, copies it to `buf` and acknowledges it. The call never waits.

The payload in `buf` is always NUL-terminated. At most `len - 1` bytes of it
are copied; the rest of a longer payload is lost without an error. The router's
payloads are at most 511 bytes, so a 512-byte buffer always holds a whole one.

A task that runs no component gets -1. Built-in components are kernel tasks and
an EL0 task cannot be started as a component or subscribe to a topic, so today
the call returns -1 for every EL0 task (#1568).

**Returns** 0 if a message was copied. -1 means that none was waiting, that the
task runs no component, or that an argument was rejected; `len` 0 is rejected.
No message is taken in any of these cases. That includes a buffer the kernel
cannot write (unmapped or read-only memory, [Pointer checks](#pointer-checks)):
the copy fails, the message is not acknowledged, and the next call gets it
again. The caller's buffers may then hold part of it.

### SYS_INFER (4)

```c
int sys_infer(uint32_t model_idx, const void *input, uint32_t in_len,
              void *output, uint32_t out_len);
```

| Argument | Register | Description |
|---|---|---|
| `model_idx` | `x0` | Index in the model registry |
| `input` | `x1` | 32-bit float input |
| `in_len` | `x2` | Number of input floats, 1 to 65536 (`SYS_INFER_MAX_FLOATS`) |
| `output` | `x3` | 32-bit float output buffer |
| `out_len` | `x4` | Size of `output` in floats, 1 to 65536 |

Copies the input into kernel memory, runs the model on the copy with
`rust_infer()` and copies the floats the model produced back to `output`. The
rest of `output` is left as it was. The limit of 65536 floats (256 KiB) per
buffer is new with the copies (#1673); the largest model input in the tree is
the 784-float MNIST image.

**Returns** the number of floats written, -1 if an argument was rejected (a
length of 0 or above the limit, or a pointer the kernel could not use,
[Pointer checks](#pointer-checks)) or no kernel memory was left for the
copies, or -2 if the inference engine failed. A model index the registry does
not have is the engine's error.

**Order of work, which is also the order of the errors:**

1. the lengths, then `output` against the user window (NULL or outside it):
   -1, nothing done;
2. the two kernel buffers: -1 if memory is short, nothing done;
3. the copy of the input: -1 if `input` cannot be read, nothing done, no model
   looked up;
4. the inference: it looks the model up, runs it and counts it; -2 if it
   fails;
5. the copy of the result to `output`: -1 if the buffer is unmapped, read-only
   or leaves the task's mapping part of the way.

So a bad `input` wins over a bad model index, and a bad model index wins over
an `output` that is inside the window but cannot be written. A fault at step 5
is the one case where a pointer error does not mean "nothing happened": the
inference has run and stays counted (`infer` statistics), and the floats
before the faulting page may have been written. The call still returns -1.

The two kernel buffers belong to the calling task while the call runs
(`struct task`'s `sys_buf[]`), so a task killed inside the call, for example
while it sleeps on the engine's lock, gives them back when its slot is
destroyed (`test_sys_infer_killed_caller_leaks_nothing`).

### SYS_SLEEP (5)

```c
void sys_sleep(uint32_t ms);
```

Blocks the task for at least `ms` milliseconds (`slm_sleep_ms()`). Returns 0.

### SYS_LOG (6)

```c
void sys_log(const char *str, uint32_t len);
```

Prints up to 256 characters of `str`. A longer string is cut, and only the
bytes that are printed have to be readable. The kernel returns 0, or -1 if
`len` is 0 or the pointer was rejected ([Pointer checks](#pointer-checks));
the stub discards it.

### SYS_TOUCH_BLOCK (7)

| Argument | Register | Description |
|---|---|---|
| `block_index` | `x0` | Block number (16 bits) |
| `pool_id` | `x1` | Model memory pool (8 bits) |
| `generation` | `x2` | Generation of the handle (32 bits) |

Updates the block's last-used time, which the eviction policy reads
([`../model-memory.md`](../model-memory.md)). A stale generation is rejected.
There is no stub.

**Returns** 0, or -1 for an invalid handle.

### SYS_MMAP (8)

```c
void *sys_mmap(void *hint, uint64_t len, int prot, int flags);
```

| Argument | Register | Description |
|---|---|---|
| `hint` | `x0` | Ignored |
| `len` | `x1` | Bytes, rounded up to 4 KB pages; 1 byte to 64 MB (`SYS_MMAP_MAX_LEN_BYTES`) |
| `prot` | `x2` | `PROT_READ`, `PROT_WRITE`, `PROT_EXEC`, combined |
| `flags` | `x3` | Ignored; every mapping is private and anonymous (`MAP_ANONYMOUS`) |

Maps zero-filled pages in the calling task's address space. Addresses start
at `USER_MMAP_VA_START` and only go up: unmapping does not make an address
available again. Physical pages are allocated immediately. If they run out,
the part already mapped is undone.

`PROT_WRITE` and `PROT_EXEC` are honoured. Pages are always readable, even
with `PROT_NONE`.

**Returns** the address, or `(void *)-1`.

### SYS_MUNMAP (9)

```c
int sys_munmap(void *addr, uint64_t len);
```

Unmaps the pages from `addr`, which must be page-aligned and in the
`SYS_MMAP` window, for `len` bytes rounded up to pages (at most 64 MB). The
pages go back to the allocator after the TLB has been invalidated (#1070).

**Returns** 0, or -1 if an argument was rejected or some page in the range was
not mapped. In the second case the mapped pages of the range are still
unmapped.

---

## User-mode stubs

EL0 code includes `kernel/include/user_syscall.h`. Each stub puts the
arguments in registers and executes `SVC #0`. The stubs are always inlined,
because a separate function would be placed in kernel text, which EL0 cannot
execute. Every syscall overwrites `x0`, so a stub with an argument in `x0` has
to declare it as an input and an output (`"+r"`), even if it returns nothing.

```c
#include "user_syscall.h"

void user_main(void)
{
    static const char hello[] = "Hello from EL0\n";
    sys_log(hello, sizeof(hello) - 1);

    int acks = sys_send("status", "ready", sizeof("ready"));
    if (acks < 0) {
        static const char failed[] = "Send rejected\n";
        sys_log(failed, sizeof(failed) - 1);
    }

    sys_exit(0);
}
```

Such code is built as an ELF program. `user/hello/` is a complete one, and
the `run hello` shell command runs it. Code in the kernel image's `.text.user`
section (`kernel/src/user_smoke.c`) cannot use string literals like these:
only that section is mapped, and literals are placed elsewhere.

---

## Trap frame

`vectors.S` saves the registers on the task's kernel stack. C code sees them
as `struct trap_frame`:

| Field | Size | Contents |
|---|---|---|
| `x0`-`x30` | 248 bytes | General-purpose registers |
| `elr` | 8 bytes | Address to return to |
| `spsr` | 8 bytes | Processor state to return to |

The struct is `TRAP_FRAME_SIZE` = 264 bytes. The stack space is
`TRAP_FRAME_ALLOC` = 800 bytes, because the assembly also saves the FP/SIMD
registers (`q0`-`q31`, `FPCR`, `FPSR`) above the struct.

---

## Pointer checks

```c
int  copy_from_user(void *dst, const void *usrc, size_t len);   /* 0 or -1 */
int  copy_to_user(void *udst, const void *src, size_t len);     /* 0 or -1 */
long strncpy_from_user(char *dst, const char *usrc, size_t max);
bool user_range_ok(uint64_t va, uint64_t len);
```

(`kernel/include/uaccess.h`, `kernel/src/uaccess.c`,
`kernel/arch/arm64/user_copy.S`; ADR 0019 stage 1 part (a), #1673.)

No handler uses a pointer from EL0 directly. Each copies its arguments into
kernel memory with these routines, once, and checks the copy; results go back
the same way. A routine first checks that the whole range lies in the user
window (`0x4000000000` to `0x8000000000`), then reads or writes it with the
unprivileged instructions `LDTR` / `STTR`, which the CPU checks with the
calling task's own EL0 permissions. A call therefore returns -1 when a pointer
is:

1. NULL, or anywhere else outside the user window: every kernel address is
   outside it;
2. inside the window but not mapped in the calling task;
3. read-only for the task where the kernel has to write;
4. the start of a range that leaves the task's mapping part of the way
   (the bytes before that point may have been copied).

What the call has done by then depends on where the failing copy sits in the
handler. A copy in comes first, so a call that fails there has done nothing
else. A copy out comes last: `SYS_RECV` leaves the message in the queue when
its copy out fails, and `SYS_INFER` has already run the model
([SYS_INFER](#sys_infer-4) lists its order).

A fault inside a copy is not a kernel fault: `user_copy_fixup()` finds the
faulting instruction in the copy routines' exception table, the routine
returns -1 and the kernel goes on. A fault anywhere else in the kernel still
prints a dump and halts ([`../mmu.md`](../mmu.md#page-faults)); a fault that
the task takes itself at EL0 ends only the task.

The kernel runs with Privileged Access Never set, so kernel code that reads
or writes a user address in any other way faults instead of working
([`../security.md`](../security.md#user-memory-and-speculation)). `SYS_MMAP`,
`SYS_MUNMAP` and `SYS_TOUCH_BLOCK` take addresses and handles as numbers and
do not read user memory.

Tests: `kernel/tests/test_uaccess.c` (each pointer kind against each call
from the kernel side, and from a real EL0 program), `kernel/tests/test_syscall.c`.

---

*Last updated: 25 December 2026*
