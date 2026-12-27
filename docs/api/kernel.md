# SLM-OS C Kernel API Reference

This document provides a concise reference for the SLM-OS C kernel API. Each section names the header under `kernel/include/` that declares the functions; the header comments are the full contract.

Signatures are the same on every platform unless a section says otherwise. Functions that Rust calls are covered in [`../ffi.md`](../ffi.md).

---

## Task Management (`task.h`)

### Types and Constants

| Constant | Value | Description |
|----------|-------|-------------|
| `CPU_AFFINITY_ANY` | `(uint32_t)-1` | Task may run on any CPU |
| `TASK_PRIORITY_IDLE` | 0 | Background/idle tasks |
| `TASK_PRIORITY_LOW` | 2 | Low priority |
| `TASK_PRIORITY_NORMAL` | 4 | Default priority |
| `TASK_PRIORITY_HIGH` | 6 | High priority |
| `TASK_PRIORITY_CRITICAL` | 7 | Highest priority |

Task states: `TASK_READY`, `TASK_RUNNING`, `TASK_BLOCKED`, `TASK_TERMINATED`, `TASK_DESTROYED`.

### Functions

```c
struct task *task_create(const char *name, task_entry_t entry, void *arg);
```
Create a task with default priority (`TASK_PRIORITY_NORMAL`). Returns task pointer or `NULL`. The task is not queued: pass it to `scheduler_add_task()`.

```c
struct task *task_create_with_priority(const char *name, task_entry_t entry, void *arg, uint8_t priority);
```
Create a task with specified priority (0--7). Returns task pointer or `NULL`.

```c
struct task *task_create_user(const char *name, task_entry_t user_entry, void *arg, uint8_t priority);
```
Create a user-mode (EL0) task from code in the kernel image's `.text.user` section. ARM64 only. The task enters EL0 via ERET when it first runs. See [`../component-isolation.md`](../component-isolation.md).

```c
struct task *task_create_user_elf(const char *name, const void *blob, size_t blob_len, uint8_t priority);
```
Create an EL0 task from an ELF file in memory. ARM64 only.

```c
void task_exit(void);
```
Terminate the current task. Does not return.

```c
struct task *task_current(void);
```
Return a pointer to the currently running task.

```c
struct task *task_get(uint32_t id);
```
Look up a task by ID. Returns `NULL` if not found.

```c
struct task *task_slot(uint32_t idx);
```
Return slot `idx` of the task table (0 to `MAX_TASKS` - 1), for listing all tasks. A slot whose `id` is 0 is empty.

```c
void task_set_affinity(struct task *task, uint32_t cpu);
```
Pin a task to a specific CPU, or pass `CPU_AFFINITY_ANY` for any CPU. Only for a task that is not queued yet, or for the caller itself. For any other task use `sched_set_task_affinity()`, which also moves it.

```c
uint32_t task_get_affinity(struct task *task);
```
Return the task's CPU affinity setting.

```c
void task_set_priority(struct task *task, uint8_t priority);
```
Set the base priority (clamped to 7). A higher value raises the effective priority at once; a lower one does not lower it immediately. The task is not moved within its run queue.

```c
uint8_t task_get_priority(struct task *task);
```
Return the task's base priority.

```c
uint8_t task_get_effective_priority(struct task *task);
```
Return the priority the scheduler uses. It can be above the base priority because of a deadline or priority inheritance.

```c
void task_set_deadline(struct task *task, uint64_t deadline_ns);
```
Set an absolute deadline in nanoseconds (0 = no deadline).

```c
uint64_t task_get_deadline(struct task *task);
```
Return the task's deadline in nanoseconds.

```c
void task_destroy(struct task *task);
```
Free a terminated task's stack, page tables and slot, and run its cleanup callback. It refuses, with a warning, the calling task and any task that is not in `TASK_TERMINATED`; it panics on an idle task. It waits up to 2 s for the CPU that ran the task to switch away. If that does not happen, the slot is leaked with a warning.

```c
int task_destroy_gen(struct task *task, uint32_t generation);
```
Destroy the task only if its slot still has the given generation. Returns 1 if it was reclaimed, 0 if not.

```c
int task_kill(struct task *t, uint32_t generation);
```
End another task from any state and reclaim it. A blocked task is first removed from what it waits on. The caller must hold no spinlock. Returns one of:

| Code | Value | Meaning |
|------|-------|---------|
| `TASK_KILL_OK` | 0 | Ended and reclaimed |
| `TASK_KILL_REFUSED` | -1 | The caller itself, or an idle task |
| `TASK_KILL_GONE` | -2 | The slot no longer holds that task |
| `TASK_KILL_ALREADY` | -3 | Already terminated |
| `TASK_KILL_HOLDS_LOCK` | -4 | Holds a `pi_mutex`; not ended |
| `TASK_KILL_BUSY` | -5 | Could not be settled in time; not ended |
| `TASK_KILL_LEAKED` | -6 | Ended, but the slot was not reclaimed |
| `TASK_KILL_INCONSISTENT` | -7 | Its wait state is inconsistent; not ended |

Details: [`../scheduler.md`](../scheduler.md).

```c
void task_set_cleanup(struct task *task, task_cleanup_t cleanup, void *cleanup_arg);
```
Register a cleanup callback invoked when the task is destroyed, a killed task included. A background task that a shell command allows only once at a time uses `struct bg_task` (`kernel/include/bg_task.h`), whose state goes back to idle when the task is gone, not a flag the task clears at its end: a kill would leave the flag set.

### Sleeping

```c
void task_sleep_ms(uint32_t ms);
```
Block the calling task for at least `ms` milliseconds. Task context only, with interrupts enabled and no spinlock held.

```c
void task_sleep_wake(struct task *t);
```
Wake a sleeping task early. Safe from an interrupt handler. If the task is not asleep yet, its next sleep returns at once.

```c
void task_wake_sleepers(void);
```
Wake every task whose sleep has ended. Called from the tick.

---

## Scheduler (`sched.h`)

### Functions

```c
void scheduler_init(void);
```
Initialize the scheduler on the boot CPU. Must be called before other scheduler functions.

```c
void scheduler_init_secondary(uint32_t cpu);
```
Initialize the scheduler for a secondary CPU. Creates the idle task for that CPU.

```c
int scheduler_is_initialized(void);
```
Return nonzero if `scheduler_init()` has completed.

```c
int scheduler_add_task(struct task *task);
```
Queue a ready task. The active policy selects the CPU unless the task is pinned. Returns 0, or -1 if the task is pinned to a CPU that is not running (or is not ready): it is then on no queue and still belongs to the caller, which can free it with `scheduler_terminate_task()` and `task_destroy()`. An unpinned ready task is always queued. Success hands the task over: it may run, and even finish, before the call returns, so read anything needed from it (such as its ID) first.

```c
int scheduler_add_task_to_cpu(struct task *task, uint32_t cpu);
```
Add a ready task directly to a specific CPU's run queue. Returns 0, or -1 as above if that CPU is not running.

```c
void scheduler_wake_task(struct task *task);
void scheduler_wake_task_on(struct task *task, uint32_t cpu);
```
Queue a task that was just woken. These never refuse: an unpinned task goes to a running CPU, a pinned one to its own CPU's queue even if that CPU is off ([`../smp.md`](../smp.md), "Which CPUs get tasks").

```c
void scheduler_remove_task(struct task *task);
```
Remove a task from its run queue.

```c
void scheduler_terminate_task(struct task *task);
```
Mark another task `TASK_TERMINATED` and take it off its run queue or wait list, so that `task_destroy()` can reclaim it. A task that cannot be settled within 1 s is left as it is, with a warning. It does not refuse a task that holds a `pi_mutex`; use `task_kill()` for a task that might.

```c
void schedule(void);
```
Select the next task and switch to it. Called by `yield()` and on preemption. On Pi 5 and Jetson a timer interrupt does not call it directly; it returns through `resched_trampoline`, which does ([`../scheduler.md`](../scheduler.md)).

```c
void yield(void);
```
Voluntarily yield the CPU. The current task moves to the back of its run queue.

```c
void scheduler_start(uint32_t cpu);
```
Start scheduling on the given CPU. Enables the timer, unmasks interrupts, and switches to the first task. Does not return.

```c
void scheduler_get_stats(struct sched_stats *stats);
```
Fill a `sched_stats` struct with task count, ready count, context switches, and timer ticks.

```c
int sched_migrate_task(struct task *task, uint32_t target_cpu);
```
Move a task to another CPU's run queue. Returns 0 if it was moved, is already there, or is blocked and will wake there; 1 if it is ready but between two queues and was not moved; -1 if it is running, pinned elsewhere, or the CPU is invalid.

```c
void scheduler_tick(void);
```
Timer tick handler. Decrements time slices and triggers preemption.

```c
void scheduler_dump(void);
```
Print scheduler state to UART for debugging.

### Core Isolation

```c
int sched_isolate_core(uint32_t cpu);
```
Isolate a core from general scheduling and route shared peripheral interrupts away from it. Returns 0 on success, -1 for an invalid CPU or CPU 0.

```c
int sched_unisolate_core(uint32_t cpu);
```
Return a core to general scheduling. Returns 0 on success, -1 for an invalid CPU.

```c
int sched_is_core_isolated(uint32_t cpu);
```
Return 1 if the core is isolated, 0 otherwise.

```c
uint32_t sched_get_isolated_cores(void);
```
Return a bitmask of isolated cores (bit N set = CPU N isolated).

```c
int sched_set_task_affinity(struct task *task, uint32_t cpu);
```
Set a task's CPU affinity and move it if needed. Returns 0 on success, -1 for an invalid CPU, 1 if the affinity was recorded but the task was still between two queues after `SCHED_AFFINITY_TRANSIT_US` (100 ms).

### Context Switch (Assembly)

```c
extern struct task *switch_to(struct task *old, struct task *new);
```
Save the context of `old` and restore that of `new`. Returns, on the new task's stack, the task that was switched away from. Implemented in `kernel/arch/arm64/context.S` and `kernel/arch/x86_64/context.S`.

---

## Scheduler Policies (`sched_policy.h`)

Policies control CPU assignment for new tasks via a vtable. The scheduler core (run queues, locking, context switch) is unchanged across policies.

### Policy Operations Struct

```c
struct sched_policy_ops {
    const char *name;
    int  (*init)(void);
    void (*shutdown)(void);
    uint32_t (*assign_cpu)(struct task *task);
    void (*tick)(uint32_t cpu);
    bool has_gpu_backend;
};
```

- `assign_cpu` -- Select a CPU for a new task with `CPU_AFFINITY_ANY`. Required.
- `tick` -- Per-tick callback for rebalancing. Optional (may be `NULL`).
- `init`/`shutdown` -- Called when the policy is activated and deactivated. Both may be `NULL`. A negative result from `init` refuses the activation.
- `has_gpu_backend` -- True if the policy can run its model on the GPU. Only `ai_mlp` sets it.

### Functions

```c
int sched_register_policy(const struct sched_policy_ops *policy);
```
Register a policy for selection by name. Returns 0 on success, -1 if the registry is full (`SCHED_POLICY_MAX`, 8).

```c
int sched_set_policy(const struct sched_policy_ops *policy);
```
Switch to a different policy. Calls the new policy's `init()`, switches, then calls the old policy's `shutdown()`, with interrupts masked throughout. Returns 0 on success. Returns -1 and keeps the old policy if `policy` is `NULL`, has no `assign_cpu`, or its `init()` fails.

```c
const char *sched_get_policy(void);
```
Return the name of the currently active policy.

```c
const struct sched_policy_ops *sched_find_policy(const char *name);
```
Look up a registered policy by name. Returns `NULL` if not found.

```c
int sched_policy_count(void);
```
Return the number of registered policies.

```c
const struct sched_policy_ops *sched_policy_get(int index);
```
Return a registered policy by index for enumeration.

Built-in policy: `sched_policy_heuristic` (`kernel/sched/sched_heuristic.c`). Builds with `AI_SCHED=ON` (the default on Pi 5 and Jetson) also register `ai_mlp`, `ai_ppo`, `ai_xgb` and, on ARM64, `ai_hailo` (`kernel/sched/ai/sched_ai.c`). The policies are described in [`../scheduler.md`](../scheduler.md).

---

## Locks (`spinlock.h`, `pi_mutex.h`)

The rules for using locks, and the lock order, are in [`../lockdep.md`](../lockdep.md). With `LOCKDEP=ON` (the default in test kernels) the `spin_*` names are macros that also record the call site. There is no reader-writer lock.

### Spinlocks

```c
void spin_init(spinlock_t *lock);
void spin_lock(spinlock_t *lock);
int  spin_trylock(spinlock_t *lock);
void spin_unlock(spinlock_t *lock);
```
`spin_trylock` returns 1 if it took the lock, 0 if the lock was held. Static locks use `DEFINE_SPINLOCK(name)`, or `SPINLOCK_INIT` as the initial value. `spin_lock` masks neither interrupts nor preemption. Never yield, sleep or block while holding a spinlock.

```c
irq_flags_t spin_lock_irqsave(spinlock_t *lock);
void spin_unlock_irqrestore(spinlock_t *lock, irq_flags_t flags);
```
Mask interrupts on this CPU and take the lock; release it and restore the earlier interrupt state. Required for any lock that an interrupt handler can take.

```c
irq_flags_t irq_save(void);
void irq_restore(irq_flags_t flags);
```
Mask and restore interrupts without a lock.

`SPINLOCK_ARRAY(name, count)` declares an array of locks with one cache line each, and `SPINLOCK_AT(name, i)` returns element `i`. Use them for per-CPU locks.

On ARM64 a spinlock only issues barriers until `vmm_init()` sets `spinlock_hw_enabled`; until then only the boot CPU runs.

### Ticket locks

```c
void ticket_init(ticket_lock_t *lock);
void ticket_lock(ticket_lock_t *lock);
void ticket_unlock(ticket_lock_t *lock);
```
A spinlock that is granted in arrival order.

### Priority-inheritance mutex

```c
void pi_mutex_init(pi_mutex_t *mutex);
void pi_mutex_lock(pi_mutex_t *mutex);
int  pi_mutex_trylock(pi_mutex_t *mutex);
void pi_mutex_unlock(pi_mutex_t *mutex);
bool pi_mutex_held_by_self(pi_mutex_t *mutex);
```
A lock that blocks the caller instead of spinning. Task context only. While a higher-priority task waits, the holder is raised to that task's priority (one level deep). It keeps the raised priority until it releases its last `pi_mutex`. Unlocking hands the mutex to the highest-priority waiter. It is not recursive. `pi_mutex_trylock` returns 1 if it took the mutex, 0 if not. Static mutexes use `PI_MUTEX_INIT`.

---

## IPC -- Message Queues (`ipc.h`)

### Error Codes

| Code | Value | Meaning |
|------|-------|---------|
| `IPC_OK` | 0 | Success |
| `IPC_ERR_NOMEM` | -1 | Out of memory |
| `IPC_ERR_FULL` | -2 | Queue full (non-blocking) |
| `IPC_ERR_EMPTY` | -3 | Queue empty (non-blocking) |
| `IPC_ERR_TIMEOUT` | -4 | Operation timed out |
| `IPC_ERR_INVALID` | -5 | Invalid parameter |
| `IPC_ERR_BUSY` | -6 | Resource busy |

### Priority Levels

`MSG_PRIO_LOW` (0), `MSG_PRIO_NORMAL` (1), `MSG_PRIO_HIGH` (2), `MSG_PRIO_URGENT` (3). Starvation prevention triggers after 8 consecutive high-priority receives.

### Functions

```c
void ipc_init(void);
```
Initialize the IPC subsystem. Must be called before creating queues or buffers.

```c
struct msg_queue *msg_queue_create(size_t capacity, size_t msg_size);
```
Create a message queue. `capacity` is the number of messages **per priority level**, so a queue holds up to four times as many. A `msg_size` of 0 uses `MSG_SIZE_DEFAULT` (64 bytes). Returns `NULL` on failure, including when `MSG_QUEUE_MAX` (32) queues exist.

```c
int msg_queue_destroy(struct msg_queue *queue);
```
Destroy a queue. Returns `IPC_OK`, `IPC_ERR_INVALID`, or `IPC_ERR_BUSY` if tasks are waiting.

```c
int msg_send(struct msg_queue *queue, const void *msg, int timeout_ms);
```
Send a message at normal priority. Timeout: 0 = do not wait; negative = block until there is room; positive = yield and retry until that many milliseconds have passed. Returns `IPC_OK`, `IPC_ERR_FULL`, `IPC_ERR_TIMEOUT` or `IPC_ERR_INVALID`.

```c
int msg_send_priority(struct msg_queue *queue, const void *msg, int priority, int timeout_ms);
```
Send a message at a given priority (`MSG_PRIO_LOW` through `MSG_PRIO_URGENT`; other values are clamped).

```c
int msg_recv(struct msg_queue *queue, void *msg, int timeout_ms);
```
Receive the highest-priority message into the caller's buffer. Timeouts work as for `msg_send`. Returns `IPC_OK`, `IPC_ERR_EMPTY`, `IPC_ERR_TIMEOUT` or `IPC_ERR_INVALID`.

```c
size_t msg_queue_count(struct msg_queue *queue);
```
Return the number of pending messages in the queue.

```c
struct msg_queue *msg_queue_lookup(uint32_t id);
```
Look up a queue by its ID. Returns `NULL` if not found.

```c
void msg_queue_stats(struct msg_queue *queue, uint64_t *msgs_sent, uint64_t *msgs_recv, size_t *high_water);
```
Retrieve per-queue statistics. Any output pointer may be `NULL` to skip that field.

```c
void ipc_get_stats(struct ipc_stats *stats);
```
Retrieve global IPC statistics (queue count, buffer count, total messages).

---

## IPC -- Shared Buffers (`ipc.h`)

### Flags

| Flag | Description |
|------|-------------|
| `SHM_READ` | Buffer is readable |
| `SHM_WRITE` | Buffer is writable |
| `SHM_RDWR` | Read and write |
| `SHM_GPU_ACCESSIBLE` | Map with GPU-visible attributes |
| `SHM_MODEL_PAGE` | Mark as model weight storage |
| `SHM_INFERENCE_HOT` | Mark as hot inference data |

### Functions

```c
struct shared_buffer *shared_buffer_create(size_t size, uint32_t flags);
```
Create a shared buffer. Size is rounded up to 2 MB. Starts with refcount 1 (owner).

```c
void *shared_buffer_map(struct shared_buffer *buffer, struct task *task, uint32_t perms);
```
Record that a task uses the buffer, and return its address. Pass `NULL` for the current task. The address is the buffer's identity-mapped kernel address, the same for every task; `perms` is recorded, not enforced. Returns `NULL` if the task already has it mapped.

```c
int shared_buffer_unmap(struct shared_buffer *buffer, struct task *task);
```
Undo `shared_buffer_map`. Decrements the refcount. Returns `IPC_OK` or `IPC_ERR_INVALID`.

```c
int shared_buffer_destroy(struct shared_buffer *buffer);
```
Destroy a buffer. Returns `IPC_ERR_INVALID` if the caller is not the owner, and `IPC_ERR_BUSY` while it is mapped.

```c
struct shared_buffer *shared_buffer_lookup(uint32_t id);
```
Look up a shared buffer by ID.

```c
void *shared_buffer_phys_addr(struct shared_buffer *buffer);
```
Return the physical address of a buffer's backing memory. Useful for GPU operations.

---

## Timer (`timer.h`)

```c
void timer_init(void);
```
Configure the timer for periodic interrupts at `TIMER_HZ`. Does not start the timer.

```c
void timer_start(void);
```
Begin generating periodic timer interrupts.

```c
void timer_stop(void);
```
Disable timer interrupts.

```c
void timer_handler(void);
```
Timer IRQ handler. Reloads the timer and calls `scheduler_tick()`.

```c
uint64_t timer_get_count(void);
```
Return the current hardware timer counter value. Always advances regardless of IRQ mask state.

```c
uint64_t timer_get_frequency(void);
```
Return the timer frequency in Hz.

```c
void timer_percpu_init(void);
```
Per-CPU timer initialization. Called by each secondary CPU after boot.

```c
void sleep_ms(uint32_t ms);
```
Sleep for the given number of milliseconds. Task context only. On ARM64 the task blocks (`task_sleep_ms()`); on x86-64 it yields in a loop until the time has passed.

```c
void sleep_us(uint64_t us);
```
Wait for the given number of microseconds by yielding in a loop on the hardware counter. The task stays runnable.

```c
static inline void timer_busy_wait_us(uint64_t us);
```
Wait without yielding. For short hardware delays.

```c
void timer_wake_sleepers(void);
```
Forwards to `task_wake_sleepers()`.

---

## SMP (`smp.h`)

### Data Structures

```c
struct per_cpu {
    uint32_t cpu_id;
    uint64_t mpidr;
    volatile bool online;
    void *stack_top;
    uint64_t boot_time_ns;
};
```

Global state: `cpu_data[MAX_CPUS]`, `cpu_count`, `cpus_online`.

### Functions

```c
void smp_init(void);
```
Discover the CPUs and start the secondary cores (PSCI on ARM64, INIT/SIPI on x86-64).

```c
uint32_t cpu_id(void);
```
Return the current CPU's logical ID. Inline function (reads MPIDR on ARM64, LAPIC ID on x86-64).

```c
struct per_cpu *this_cpu(void);
```
Return the per-CPU data structure for the current CPU.

```c
int cpu_logical_id(uint64_t mpidr);
```
Map a physical CPU identifier (MPIDR or LAPIC ID) to a logical ID. Returns -1 if not found.

```c
void smp_notify_cpu(uint32_t logical_cpu);
```
Tell another CPU that it has work, so that an idle one runs it without waiting for its next tick. Sends an interrupt: `SGI_RESCHED` on ARM64, the reschedule IPI on x86-64. ARM64 builds whose idle loop waits with `wfe` use `sev` instead. Does nothing for the calling CPU or an invalid one. See [`../smp.md`](../smp.md).

```c
int psci_cpu_on(uint64_t target_mpidr, uintptr_t entry_point, uintptr_t context_id);
```
Power on a secondary CPU via PSCI. Returns 0 on success.

```c
int psci_affinity_info(uint64_t target_mpidr);
```
Ask PSCI for a CPU's power state: `PSCI_AFF_ON` (0), `PSCI_AFF_OFF` (1), `PSCI_AFF_ON_PENDING` (2) or a negative PSCI error. ARM64 only.

```c
void psci_cpu_off(void);
```
Power off the calling CPU. Does not return on success.

```c
void psci_system_reset(void);
```
Reset the entire system. Does not return.

```c
void psci_system_off(void);
```
Power off the entire system. Does not return.

```c
void secondary_init(uint32_t cpu_id);
```
Secondary CPU entry point (called from `smp_boot.S`). Performs per-CPU init and enters idle loop.

---

## Physical Memory Manager (`pmm.h`)

Buddy allocator with O(log n) allocation. Block sizes are powers of 2, from 4 KB (order 0) to 2 GB (order 19). Memory is identity-mapped, so the returned pointer is both the physical and the kernel address. Design and memory regions: [`../memory-map.md`](../memory-map.md).

```c
void pmm_init(void);
```
Initialize the PMM. Called once at boot, after `vmm_init()`.

```c
void *pmm_alloc_page(void);
```
Allocate a single 4 KB page. Returns `NULL` on failure. The page is not cleared.

```c
void *pmm_alloc_pages(size_t count);
```
Allocate contiguous pages. The count is rounded up to the next power of 2, and the block is aligned to its own size. Returns `NULL` on failure.

```c
void *pmm_alloc_pages_low(size_t count);
```
The same, but takes the free block with the lowest address. Slower; for devices that reach only low memory.

```c
void pmm_free_page(void *page);
```
Free a single page.

```c
void pmm_free_pages(void *page, size_t count);
```
Free contiguous pages. `count` must be the count passed to the allocation. Merges buddies. A range that is already free, or partly free, is refused with a message.

```c
void pmm_get_stats(struct pmm_stats *stats);
```
Fill a `pmm_stats` struct (total, free, used, reserved pages; heap bounds).

```c
void pmm_get_buddy_stats(struct pmm_buddy_stats *stats);
```
Retrieve buddy allocator internals (free counts per order, split/merge counts).

```c
size_t pmm_get_free_pages(void);
```
Return the number of free pages.

```c
size_t pmm_get_total_pages(void);
```
Return the total number of managed pages.

```c
void pmm_dump_stats(void);
```
Print PMM statistics to UART.

```c
int pmm_user_reserve_add(uint64_t phys, uint64_t size);
```
Keep a physical range out of the PMM. Must be called before `pmm_init()`. Returns 0 on success.

```c
unsigned pmm_verify_free_lists(const char *where);
```
Walk the free lists and print any damage found ([`../testing.md`](../testing.md)). Returns the number of findings.

---

## Virtual Memory Manager (`vmm.h`)

ARM64 page tables with a 4 KB granule and 39-bit virtual addresses. The kernel is identity-mapped with 1 GB and 2 MB blocks; EL0 tasks use 4 KB pages. Design: [`../mmu.md`](../mmu.md).

On x86-64, `vmm_init()` extends the identity map and `vmm_map_region()` maps device memory above it (uncached, `virt == phys` only); `vmm_unmap_block()` returns -1 ([`../mmu.md`](../mmu.md#x86-64-paging)).

```c
void vmm_init(void);
```
Build the kernel page tables and turn on the MMU and caches. Addresses do not change, because the kernel is identity-mapped.

```c
int vmm_map_block(uint64_t virt, uint64_t phys, uint32_t flags);
```
Map a single 2 MB block. Both addresses must be 2 MB aligned. Returns 0 on success.

```c
int vmm_unmap_block(uint64_t virt);
```
Unmap a 2 MB block. Returns 0 on success, -1 if not mapped.

```c
int vmm_map_region(uint64_t virt, uint64_t phys, uint64_t size, uint32_t flags);
```
Map a contiguous region (size rounded up to 2 MB). Returns 0 on success.

```c
uint64_t vmm_virt_to_phys(uint64_t virt);
```
Translate a virtual address to physical. Returns 0 if not mapped.

```c
bool vmm_is_mapped(uint64_t virt);
```
Check whether a virtual address is mapped. This and `vmm_virt_to_phys()` look only at the kernel's own mappings, not at EL0 tasks' tables.

```c
int vmm_ensure_kernel_l2_table(uint64_t virt);
```
Make sure an L2 table exists for the address, so that `vmm_map_block()` can be used there.

```c
void vmm_invalidate_tlb(uint64_t virt);
```
Invalidate the TLB entry for a single address on all CPUs (broadcasts via inner-shareable).

```c
void vmm_invalidate_tlb_range(uint64_t start, uint64_t end);
```
Invalidate TLB entries for a range. Falls back to full flush for large ranges (> 32 pages).

```c
void vmm_invalidate_tlb_all(void);
```
Invalidate the entire TLB on all CPUs.

```c
void vmm_get_stats(struct vmm_stats *stats);
```
Retrieve VMM statistics (table counts, blocks mapped, bytes mapped).

```c
void vmm_dump(void);
```
Print page table mappings to UART.

### User Address Spaces

ARM64 only. Used by `task_create_user()` and the `mmap` syscalls.

```c
int vmm_create_user_l1(uint64_t *out_pa);
```
Allocate a task's L1 table, with the kernel's entries copied in. Returns 0 on success.

```c
void vmm_destroy_user_l1(uint64_t l1_pa);
```
Free a task's tables and the pages it owns (`VMM_FLAG_PMM_OWNED`).

```c
int vmm_user_map_page(uint64_t l1_pa, uint64_t va, uint64_t pa, uint32_t flags);
```
Map one 4 KB page in the user window. Returns 0 on success.

```c
int vmm_user_unmap_page(uint64_t l1_pa, uint64_t va);
int vmm_user_unmap_range(uint64_t l1_pa, uint64_t va, uint64_t pages);
```
Unmap pages, invalidate the TLB, then free the pages the task owns. Return 0 on success, -1 if any page was not mapped.

```c
uint16_t vmm_alloc_asid(void);
void vmm_free_asid(uint16_t asid);
```
Allocate and free an address space ID (1 to 255).

```c
void vmm_user_addrspace_switch(uint64_t l1_pa, uint16_t asid);
```
Load a table and ASID into TTBR0. Called by `schedule()`.

```c
void vmm_invalidate_tlb_asid(uint64_t virt, uint16_t asid);
void vmm_invalidate_tlb_asid_all(uint16_t asid);
```
Invalidate one address, or everything, of one ASID on all CPUs.

### Memory Flags (`VMM_FLAG_*`)

| Flag | Description |
|------|-------------|
| `VMM_FLAG_DEVICE` | Device memory (nGnRnE) |
| `VMM_FLAG_NOCACHE` | Non-cacheable normal memory |
| `VMM_FLAG_READ` | Readable |
| `VMM_FLAG_WRITE` | Writable |
| `VMM_FLAG_EXEC` | Executable |
| `VMM_FLAG_USER` | EL0 accessible (4 KB user pages only; block mappings panic) |
| `VMM_FLAG_GPU_MAPPED` | Mapped to GPU |
| `VMM_FLAG_MODEL_PAGE` | Contains model data |
| `VMM_FLAG_INFERENCE_HOT` | Hot inference page |
| `VMM_FLAG_PMM_OWNED` | Free the page when its user mapping goes |
| `VMM_FLAG_NONSHARE` | Non-shareable; for the `coherency neg` diagnostic only |

Common combinations: `VMM_FLAGS_KERNEL_CODE`, `VMM_FLAGS_KERNEL_DATA`, `VMM_FLAGS_KERNEL_RO`, `VMM_FLAGS_DEVICE`, `VMM_FLAGS_DMA`, `VMM_FLAGS_USER_CODE`, `VMM_FLAGS_USER_DATA`.

---

## Other Memory Headers

| Header | Provides |
|--------|----------|
| `kbuf.h` | `kbuf_alloc(bytes)` / `kbuf_free(va)`: large virtually contiguous buffers (ARM64) |
| `ncmem.h` | `ncmem_alloc(size, align)`: non-cacheable memory for device DMA, never freed (Pi 5, Jetson) |
| `cache.h` | `cache_clean_range()`, `cache_invalidate_range()` (clean and invalidate), `cache_discard_range()`: cache maintenance for device DMA |
| `cacheline.h` | `CACHE_LINE_SIZE` and the per-CPU cell types |

State shared between CPUs needs no cache maintenance ([ADR 0007](../adr/0007-cross-cpu-coherency.md)).

---

## UART (`uart.h`)

Platform-independent UART interface. The driver is selected at compile time: `uart_pl011.c` (QEMU), `uart_rp1.c` (Pi 5), `uart_tegra.c` (Jetson) or `uart_x86.c` (x86-64), in `kernel/drivers/`. `uart_puts` and `uart_printf` hold an IRQ-saving lock for the whole call, so output from different CPUs interleaves by call, not by character.

```c
void uart_init(void);
```
Initialize UART hardware. Must be called before other UART functions.

```c
void uart_putc(char c);
```
Send a single character. Not synchronized.

```c
char uart_getc(void);
```
Receive a single character (blocking).

```c
int uart_try_getc(void);
```
Receive a character if one is waiting. Returns -1 if not.

```c
void uart_puts(const char *s);
```
Send a null-terminated string. Synchronized. Converts `\n` to `\r\n`.

```c
int uart_printf(const char *fmt, ...);
```
Formatted output (synchronized). Supports `%c`, `%s`, `%d`/`%i`, `%u`, `%x`/`%X`, `%p`, `%%`. Length modifiers: `%l` and `%ll` (both treated as 64-bit on the kernel targets — `long` and `long long` are 64-bit on aarch64-elf and x86_64-elf), and `%z` for `size_t`. Width and zero-pad flags are supported (e.g. `%016llx`, `%-12s`).

```c
int uart_snprintf(char *buf, size_t size, const char *fmt, ...);
```
Formatted output to a buffer. Writes at most `size - 1` characters, always null-terminates.

Unlocked variants (`uart_puts_unlocked`, `uart_printf_unlocked`, `uart_vprintf`) are provided for panic handlers and early boot where locks are unsafe.

---

## FFI Bridge (`slm_ffi.h`)

C functions called from the Rust runtime. This section lists the basic ones; [`../ffi.md`](../ffi.md) has the rest and the rules.

### Memory

```c
void *slm_alloc_pages(size_t count);
```
Allocate contiguous 4 KB pages. Returns `NULL` on failure.

```c
void slm_free_pages(void *addr, size_t count);
```
Free previously allocated pages.

```c
int slm_map_region(uint64_t virt, uint64_t phys, uint64_t size, uint32_t flags);
```
Map a region into kernel virtual address space (2 MB aligned).

```c
int slm_unmap_region(uint64_t virt, uint64_t size);
```
Unmap a region from kernel virtual address space.

### Timing

```c
uint64_t slm_get_time_ns(void);
```
Return nanoseconds elapsed since boot. Uses a split-multiply
(`secs * 1e9 + (frac_ticks * 1e9) / freq`) internally so the
conversion does not overflow past a few seconds of uptime on
high-frequency timers like the x86-64 TSC (#171).

```c
uint64_t slm_time_ticks_to_ns(uint64_t ticks, uint64_t freq);
```
Pure helper: convert a raw tick count at a given timer frequency
into nanoseconds using the same overflow-safe formula as
`slm_get_time_ns`. Primarily useful for unit tests that need to
exercise the conversion against synthetic tick values.

```c
void slm_sleep_ms(uint32_t ms);
```
Sleep the current task for the given milliseconds.

### Task Management

```c
uint32_t slm_task_create(const char *name, slm_task_entry_t entry, void *arg);
```
Create a kernel task **and queue it**. Returns its ID, or 0 on failure. The task may already have run when the call returns.

```c
int slm_task_set_priority(uint32_t task_id, uint8_t priority);
```
Set task priority by task ID.

```c
int slm_task_set_deadline(uint32_t task_id, uint64_t deadline_ns);
```
Set task deadline by task ID.

```c
uint32_t slm_task_current(void);
```
Return the current task's ID.

### IPC

```c
int slm_msg_send(uint32_t queue_id, const void *msg, size_t msg_size, int timeout_ms);
```
Send a message to a queue by ID.

```c
int slm_msg_recv(uint32_t queue_id, void *msg, size_t msg_size, int timeout_ms);
```
Receive a message from a queue by ID.

Both return `SLM_OK`, `SLM_ERR_INVALID` (unknown queue, or `msg_size` differs from the queue's), `SLM_ERR_BUSY` (would have to wait) or `SLM_ERR_TIMEOUT`.

### Debug

```c
void slm_print(const char *s);
```
Print a null-terminated string to UART.

### GPU Cache Coherency

```c
void slm_gpu_sync_for_device(void *addr, size_t size);
```
Make CPU writes visible to the GPU, through the GPU driver's cache maintenance. No effect without a GPU.

```c
void slm_gpu_sync_for_cpu(void *addr, size_t size);
```
Make GPU writes visible to the CPU, through the GPU driver's cache maintenance. No effect without a GPU.

```c
int slm_gpu_available(void);
```
Return 1 if the GPU subsystem is available, 0 otherwise.

```c
int slm_gpu_get_info(RustGpuInfo *info);
```
Fill a `RustGpuInfo` struct with GPU device information.

---

## Component System (`component.h`)

### Registration and Query

```c
int component_register(const char *name, const char *version, uint8_t type, uint8_t priority);
```
Register a new component. Returns component index on success, -1 on error.

```c
int component_run(const char *name);
```
Run a built-in component by name. Creates a task and links it to the component. Starts, stops and hot swaps take turns: each waits up to 3 s for another one, then fails. Task context only: it can sleep.

```c
int component_find(const char *name);
```
Find a component by name. Returns index or -1.

### Hot-Swap

```c
int component_hot_swap(const char *old_name, const char *new_name);
```
Replace a running component: save its subscriptions, stop it and wait until its task is gone, start the new one, wait until it is `COMPONENT_RUNNING`, restore the subscriptions. Returns the new index, or -1; what each failure leaves is in [`../tutorials/component.md`](../tutorials/component.md#hot-swap).

```c
int component_hot_swap_stateful(const char *old_name, const char *new_name,
                                component_state_export_fn export_fn);
```
Stateful hot-swap: once the old component's task has ended, calls `export_fn` to serialize its state (up to 256 bytes) and then starts the new component, which takes the state with `component_get_swap_state()` during init. A failed export gives a warning and a start without state.

```c
uint32_t component_get_swap_state(uint8_t *buf, uint32_t max_size);
```
Take the state that a stateful hot-swap saved for the calling task. One-shot (clears after read). Returns bytes copied, or 0 if there is none for this task.

```c
int component_stop(const char *name);
```
Ask a component to stop and wait up to 10 s (`COMPONENT_STOP_TIMEOUT_MS`; `slm-runner` waits longer) until its task and registry entry are gone. Returns 0, -1 if it is not registered, -2 if it did not stop or can't be stopped now. Task context only: it sleeps.

```c
int component_set_own_state(uint32_t index, uint8_t state);
bool component_keep_running(uint32_t index);
```
For a component's entry function: change its own state, and ask whether to go on. The second is false once the component was asked to stop or was unregistered.

### Direct Messaging

```c
int component_direct_channel_create(int sender_idx, int receiver_idx);
```
Create a point-to-point message channel bypassing topic routing. Returns the channel ID (>= 0), or a negative value on failure. There are 4 channels.

```c
int component_direct_send(int channel, const char *data, uint32_t len);
```
Send a message on a direct channel and wait up to 100 ms for the acknowledgement. Messages longer than 63 bytes are cut. Returns 0 on success, -2 on timeout.

```c
const char *component_direct_receive(int channel);
```
Poll for a pending message. Returns pointer to data or NULL.

```c
void component_direct_ack(int channel);
```
Acknowledge receipt of a direct message.

### Large Message Publish

```c
int msg_router_publish_large(const char *topic_name, const char *data, uint32_t data_len);
```
Publish a message. It currently calls `msg_router_publish`, so it copies the data and has the same size limit. Declared in `slm_ffi.h`.

---

*Last updated: 25 December 2026*
