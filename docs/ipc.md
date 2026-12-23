# Inter-Process Communication (IPC)

SLM-OS has four ways for tasks to exchange data or wait for each other:

| Mechanism | Code | Use |
|---|---|---|
| Message queue | `kernel/ipc/ipc.c` | Small fixed-size messages between kernel tasks, copied, with priorities |
| Shared buffer | `kernel/ipc/ipc.c` | Large data without copying, in 2 MB units |
| Priority-inheriting mutex | `kernel/ipc/pi_mutex.c` | A lock held for longer than a spinlock should be |
| Message router | `runtime/src/msg_router.rs` | Topic publish/subscribe between components |

The C API is in `kernel/include/ipc.h` and `kernel/include/pi_mutex.h`. The
mutex is described in [`scheduler.md`](scheduler.md), "Priority Inversion
Prevention". References name a file and a function, not a line.

---

## Message Queues

A queue is a fixed-size ring buffer per priority level, protected by one
spinlock, with a list of blocked senders and a list of blocked receivers.

```c
struct msg_queue *q = msg_queue_create(16, 0);   /* 16 slots per priority, 64-byte messages */

int ret = msg_send(q, &msg, MSG_WAIT_FOREVER);               /* MSG_PRIO_NORMAL */
ret = msg_send_priority(q, &msg, MSG_PRIO_HIGH, MSG_NO_WAIT);
ret = msg_recv(q, &msg, 100);                                /* at most 100 ms */

struct msg_queue *same = msg_queue_lookup(q->id);            /* from another task */
msg_queue_destroy(q);                                        /* IPC_ERR_BUSY while a task waits */
```

`msg_queue_create(capacity, msg_size)` takes the capacity **per priority
level**, so the queue holds `capacity * MSG_PRIO_COUNT` messages in all.
`msg_size` 0 means `MSG_SIZE_DEFAULT` (64 bytes). It returns NULL when memory or
the queue table (`MSG_QUEUE_MAX`) is full, and for a capacity of 0 or above
`MSG_QUEUE_MAX_CAPACITY`.

`msg_queue_count()` gives the messages waiting, `msg_queue_stats()` one queue's
sent, received and peak counts, `ipc_get_stats()` the totals that the `ipc` shell
command prints.

### Priorities

| Value | Constant |
|---|---|
| 0 | `MSG_PRIO_LOW` |
| 1 | `MSG_PRIO_NORMAL` (what `msg_send()` uses) |
| 2 | `MSG_PRIO_HIGH` |
| 3 | `MSG_PRIO_URGENT` |

`msg_send_priority()` clamps a value outside this range. `msg_recv()` returns the
oldest message of the highest level that has one. After `MSG_STARVATION_THRESHOLD`
(8) receives from levels above LOW, the next receive takes the lowest level that
has a message instead, and the count starts again (`select_recv_priority()`).

### Waiting

| `timeout_ms` | When the queue is full (send) or empty (receive) |
|---|---|
| `MSG_NO_WAIT` (0) | Returns `IPC_ERR_FULL` or `IPC_ERR_EMPTY` |
| greater than 0 | Polls with `yield()` until the time is up, then `IPC_ERR_TIMEOUT`. The task never blocks, so it keeps its CPU busy |
| `MSG_WAIT_FOREVER` (-1) | Blocks until another task sends or receives |

A blocking wait goes through the task lifecycle protocol of #1147:

1. `block_on_queue()` holds the queue lock and calls `task_block_begin()`, which
   records the queue as the task's wait and moves it to BLOCKED. It then adds the
   task to the list, drops the lock and calls `yield()`, which is `schedule()`. If
   the task was killed meanwhile, `task_block_begin()` returns false:
   `block_on_queue()` drops the lock and calls `task_die_killed()` instead.
2. The other side's `msg_send_priority()` or `msg_recv()` copies its message and
   calls `wake_one()`, still under the queue lock. That unlinks one waiter, makes it
   READY through `task_wake_locked()`, and queues it with `scheduler_wake_task()`. If
   the waiter's CPU is another one, that CPU gets a wake interrupt.
3. The woken task takes the queue lock again and re-checks the condition in a loop.

A kill of a blocked task unlinks it from the list under the queue lock
(`msg_queue_kill_detach()`). Why the protocol is safe against a concurrent kill or
migration is in `scheduler.md`, "Blocking, waking and kill"; the wake across CPUs is
in [`smp.md`](smp.md), "A wake, step by step".

### Default Message Structure

The `struct slm_message` is the recommended format for SLM-OS messages:

```c
struct slm_message {
    uint32_t type;              /*  4 bytes: Message type identifier */
    uint32_t flags;             /*  4 bytes: Message-specific flags */
    uint32_t sender_id;         /*  4 bytes: Sending task ID */
    uint32_t reserved;          /*  4 bytes: Reserved */
    union {                     /* 48 bytes: Payload */
        uint8_t raw[48];
        struct {
            uint32_t buffer_handle;
            uint32_t offset;
            uint32_t length;
            uint8_t  extra[36];
        } buffer_ref;           /* For shared buffer references */
        struct {
            int32_t  status;
            uint32_t value;
            uint8_t  data[40];
        } response;
    } payload;
};
```

Total size: 64 bytes. A queue accepts any message size; this layout is a convention.

### Error Codes

| Code | Meaning |
|------|---------|
| `IPC_OK` (0) | Success |
| `IPC_ERR_NOMEM` (-1) | Out of memory |
| `IPC_ERR_FULL` (-2) | Queue full (non-blocking send) |
| `IPC_ERR_EMPTY` (-3) | Queue empty (non-blocking receive) |
| `IPC_ERR_TIMEOUT` (-4) | Operation timed out |
| `IPC_ERR_INVALID` (-5) | Invalid parameter |
| `IPC_ERR_BUSY` (-6) | Resource in use |

### Limits

- **Waiters are woken last-in, first-out.** `block_on_queue()` adds at the head of the
  list and `wake_one()` takes from the head. Neither looks at task priority.
- **All blocked senders share one list, whatever level they send at.** A receive wakes
  one sender. If that sender's own level is still full it blocks again, and a sender
  waiting for the level that did get a free slot stays blocked until the next receive.
- **No priority inheritance.** Use a `pi_mutex_t` where that matters.

### Cost

`bench ipc` times a blocking round trip of two 8-byte messages between two kernel
tasks. Means for the same-CPU case, medians per boot for the cross-CPU case, before
(`c4890b0e`) and after (`2a2ba085`, the production code merged by PR #1545):

| Case | Board | Before | After |
|---|---|---|---|
| Same CPU | jetson-nano-2 | 619.7 ns (n=12) | 682.7 ns (n=15), +10.2 % |
| Same CPU | pi-5-1 | 859.8 ns (n=5) | 919.0 ns (n=6), +6.9 % |
| Two CPUs | jetson-nano-2 | 10.0 ms on 3 of 4 boots, 2.0 us on 1 | 2.0-2.2 us (n=5) |
| Two CPUs | pi-5-1 | 10.0 ms (n=3) | 2.9 us (n=3) **[below method]**: 3 boots |

n counts runs of 1000 round trips. The two-CPU "before" figures (4 and 3 boots) are
below the method as well. Most of the same-CPU cost is the price of the protocol above (the split was
not measured again on the merged code). The project owner accepted it; [#1546](https://github.com/SLM-OS/SLM-Operating-System/issues/1546)
tracks reducing it. Method and evidence:
[`results.md`](results.md#cross-cpu-ipc-after-the-wake-interrupt).

---

## Shared Buffers

```c
struct shared_buffer *buf = shared_buffer_create(1024 * 1024, SHM_RDWR);  /* rounded up to 2 MB */
void *addr = shared_buffer_map(buf, NULL, SHM_RDWR);                      /* NULL = current task */
/* ... write, send buf->id in a message ... */

struct shared_buffer *b = shared_buffer_lookup(id);                       /* receiving task */
const void *data = shared_buffer_map(b, NULL, SHM_READ);
shared_buffer_unmap(b, NULL);

shared_buffer_unmap(buf, NULL);
shared_buffer_destroy(buf);                                               /* owner only */
```

- **The address is the same in every kernel task.** `shared_buffer_map()` returns the
  buffer's identity-mapped address and records who holds it. `perms` is stored, not
  enforced by the MMU. User (EL0) tasks have their own page tables and do not get
  a mapping from this call.
- **Reference count.** It starts at 1 for the owner; each map adds one and each unmap
  removes one. `shared_buffer_destroy()` works only for the task that created the buffer,
  and returns `IPC_ERR_BUSY` while anything, the owner's own mapping included, is mapped.
- **A lookup takes no reference.** Between `shared_buffer_lookup()` and
  `shared_buffer_map()` nothing stops the owner from destroying the buffer, so the owner
  must keep it until the receiver has answered.
- A second map by the same task returns NULL.

| Flag | Effect |
|------|-------------|
| `SHM_READ`, `SHM_WRITE`, `SHM_RDWR` | Upper limit for the permissions a mapping records |
| `SHM_GPU_ACCESSIBLE` | At creation: allocate through `gpu_alloc()` when a GPU is available, else fall back to ordinary pages. In `perms` at map time: clean the caches for the GPU |
| `SHM_MODEL_PAGE`, `SHM_INFERENCE_HOT` | Stored in the buffer; the IPC code does nothing with them |

`shared_buffer_phys_addr()` returns the physical address for device use. Sharing between
CPUs needs no cache maintenance (#1193).

---

## Usage Pattern: Large Data Transfer

The typical pattern for transferring large data between tasks:

```
┌───────────────────────────────────────────────────────────────────┐
│  Producer Task                          Consumer Task             │
├───────────────────────────────────────────────────────────────────┤
│                                                                   │
│  1. Create shared buffer                                          │
│     buf = shared_buffer_create(...)                               │
│                                                                   │
│  2. Map and write data                                            │
│     addr = shared_buffer_map(buf, ...)                            │
│     write_tensor_to(addr);                                        │
│                                                                   │
│  3. Send handle via message                                       │
│     msg.payload.buffer_ref.buffer_handle = buf->id                │
│     msg_send(queue, &msg, ...)                                    │
│                                         ◄──────────────────────── │
│                                         4. Receive message        │
│                                            msg_recv(queue, ...)   │
│                                                                   │
│                                         5. Map buffer             │
│                                            handle = msg.payload...│
│                                            buf = shared_buffer_   │
│                                                    lookup(handle) │
│                                            addr = shared_buffer_  │
│                                                    map(buf, ...)  │
│                                                                   │
│                                         6. Read data (zero-copy)  │
│                                            process_tensor(addr)   │
│                                                                   │
│                                         7. Unmap when done        │
│                                            shared_buffer_unmap()  │
│                                                                   │
│  8. Unmap, then destroy when the consumer is done                 │
│     shared_buffer_unmap(buf, NULL)                                │
│     shared_buffer_destroy(buf)                                    │
│                                                                   │
└───────────────────────────────────────────────────────────────────┘
```

---

## Configuration

In `kernel/include/config.h`:

| Constant | Value | Description |
|----------|---------|-------------|
| `MSG_SIZE_DEFAULT` | 64 | Default message size in bytes |
| `MSG_QUEUE_MAX` | 32 | Maximum number of queues |
| `SHM_BUFFER_MAX` | 64 | Maximum number of shared buffers |
| `SHM_MAPPING_MAX` | 16 | Defined but not checked by any code |

A queue uses one page for its descriptor plus the pages of its ring buffers. A shared buffer
uses one page for its descriptor, one per mapping, and its backing memory.

---

## Topic-Based Pub/Sub (Message Router)

The message router (`runtime/src/msg_router.rs`) layers a topic-based
publish/subscribe surface on top of per-subscription mailboxes. Components
call `msg_router_subscribe(topic, idx)` to register interest in either an
exact topic name (`/sensors/data`) or a wildcard pattern ending in `*`
(`/sensors/*`); publishers call `msg_router_publish(topic, data)` and the
router fans the message out to every matching subscription.

### Per-subscription delivery contract

Each subscription gets its own independent mailbox. A component subscribed
to a topic via both an exact name and a matching wildcard pattern receives
the message **twice** — once per subscription. This matches the
per-subscriber delivery semantics of DDS, ROS 2, ZeroMQ, nanomsg, and Linux
notifier chains. The publish return value (`delivered`) is the count of
mailboxes the message fanned out to, so overlapping patterns increase the
count. Applications that want exactly-once delivery across overlapping
subscription patterns are responsible for deduplicating at the application
layer (typically by tagging messages with a sender-side sequence number).

Regression coverage:
`kernel/tests/test_msg_router.c::test_wildcard_exact_overlap_delivers_twice`
and `test_wildcard_only_delivers_once` pin the contract on every
`make test` run.

### Other guarantees pinned by automated tests

- **Cross-CPU publish/receive/ack** — a publisher and subscriber on
  different CPUs round-trip N messages without router-internal deadlock
  (`test_integration.c::test_msg_router_cross_cpu`, regression for #66).
- **Multi-subscriber fan-out under load** — two subscribers on two
  separate CPUs both receive every message from a third-CPU publisher;
  every publish returns `delivered == 2`
  (`test_msg_router_multi_subscriber`, regression for #864 / #67a).
- **Priority ordering across mailboxes** — when both a high-priority and
  a low-priority mailbox are ready at the moment `msg_router_receive`
  runs its lock-held scan, the high-priority message is returned first;
  no starvation deadlock under sustained two-publisher load
  (`test_msg_router_priority_concurrent`, regression for #864 / #67a).
- **LAST_RECEIVED ack-targeting** — `msg_router_ack` clears exactly the
  mailbox returned by the most recent `msg_router_receive` call for the
  component, even when a newer message lands in a different mailbox
  between the two. Verified single-CPU
  (`test_msg_router.c::test_msg_router_ack_targets_last_received`) and
  cross-CPU
  (`test_integration.c::test_msg_router_ack_targets_last_received_cross_cpu`,
  cpu_count ≥ 2). Regression for #867 / #67c.

### Single-slot mailboxes and flow control

The `Mailbox` struct is single-slot (one set of `ready`/`ack`/`data`
atomics per subscription). Until #869 was fixed, a second delivery to a
mailbox whose first message had not been acked overwrote it in place, and
both publishers reported success. Since #948, `try_deliver` refuses to
write into an unacked mailbox:

- **Blocking publish** (`publish_internal`) yields and retries for up to
  `ACK_TIMEOUT_SECS` (5 s), counting `FLOW_CONTROL_BUSY_RETRIES`, then
  waits up to another 5 s for the ack. The two budgets are independent,
  so a slow prior subscriber can't make a message that did land report
  `delivered=0`; the worst case is about 10 s per target. A target whose
  mailbox stays busy, or whose subscriber never acks, is not counted in
  `delivered`.
- **Non-blocking publish** (`publish_internal_nowait`) drops the message
  for that target, counts `FLOW_CONTROL_NOWAIT_DROPS`, and leaves it out
  of `delivered`, so the caller sees the drop.

Read the counters with `msg_router_flow_control_stats` (reset with
`msg_router_flow_control_reset`). The contract is pinned by
`test_msg_router.c::test_publish_nowait_basic_contract` (nowait drop) and
`test_integration.c::test_msg_router_same_mailbox_zero_loss` (concurrent
blocking publishers to one mailbox lose nothing). A mailbox still holds
one message at a time, so a slow subscriber throttles its publishers
rather than queueing.

*Last updated: 15 December 2026*
