/*
 * syscall.c - System Call Dispatch for SLM-OS
 *
 * Handles system calls from EL0 (user-mode) tasks.
 * Each syscall handler receives the trap frame and can read arguments
 * from x0-x5 and write the return value to x0.
 */

#include "syscall.h"
#include "trap.h"
#include "task.h"
#include "sched.h"
#include "uart.h"
#include "timer.h"
#include "slm_ffi.h"
#include "component.h"
#include "vmm.h"
#include "pmm.h"
#include "string.h"
#include "uaccess.h"
#include "nospec.h"
#include "slm_runner.h"     /* MSG_ROUTER_MAX_PAYLOAD */
#if defined(CONFIG_USER_BENCH)
#include "bench_user.h"
#endif
#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * User memory
 *
 * No handler below reads or writes a user pointer directly. Each copies its
 * arguments into kernel memory with copy_from_user() or strncpy_from_user(),
 * once, and checks the copy; results go back with copy_to_user()
 * (kernel/include/uaccess.h, ADR 0019 section 3.2). A pointer that is NULL, a
 * kernel address, unmapped, read-only where the call writes, or whose range
 * runs off its mapping makes the call return -1. The kernel runs with
 * PSTATE.PAN set, so a direct access here would fault.
 * ============================================================================ */

/* Longest SYS_SEND payload, NUL included: the router's limit. */
#define SYS_SEND_MAX_LEN    (MSG_ROUTER_MAX_PAYLOAD + 1u)

/* Bytes of one SYS_LOG call that are printed; the rest is ignored. */
#define SYS_LOG_MAX_LEN     256u

/*
 * A page-aligned kernel buffer of at least `bytes`, zeroed, owned by the
 * task in slot `slot` of its sys_buf (task.h); NULL if there is no memory.
 * Freed with sys_buf_free() and the same slot.
 *
 * The task owns it, not a local of the handler: a handler can be stopped for
 * good wherever it can be descheduled (rust_infer() sleeps while another
 * task holds the engine lock, and a kill of the sleeping caller never
 * returns here), and task_destroy() then frees what the slot holds.
 * Interrupts are masked from the allocation to the store, and from the
 * removal to the free, so no point where the task can be stopped has the
 * pages outside both the slot and the free lists.
 */
static void *sys_buf_alloc(struct task *t, unsigned slot, size_t bytes)
{
    const size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;

    if (!t || slot >= TASK_SYS_BUFS || t->sys_buf[slot]) {
        return NULL;
    }
    const irq_flags_t flags = irq_save();
    void *p = pmm_alloc_pages(pages);
    if (p) {
        t->sys_buf[slot] = p;
        t->sys_buf_pages[slot] = (uint32_t)pages;
    }
    irq_restore(flags);

    if (p) {
        memset(p, 0, pages * PAGE_SIZE);
    }
    return p;
}

static void sys_buf_free(struct task *t, unsigned slot)
{
    if (!t || slot >= TASK_SYS_BUFS) {
        return;
    }
    const irq_flags_t flags = irq_save();
    void *p = t->sys_buf[slot];
    const size_t pages = t->sys_buf_pages[slot];
    t->sys_buf[slot] = NULL;
    t->sys_buf_pages[slot] = 0;
    if (p) {
        pmm_free_pages(p, pages);
    }
    irq_restore(flags);
}

/* ============================================================================
 * Syscall Handlers
 * ============================================================================ */

/* SYS_EXIT: Terminate the calling task */
static int64_t sys_exit_handler(struct trap_frame *frame)
{
    int code = (int)frame->x0;
    (void)code;

    struct task *t = task_current();
    if (t) {
        uart_printf("[SYSCALL] Task '%s' exiting with code %d\r\n", t->name, code);
    }

    /* Mark task as terminated and schedule away */
    task_exit();

    /* Never reached */
    return 0;
}

/* SYS_YIELD: Voluntarily yield the CPU */
static int64_t sys_yield_handler(struct trap_frame *frame)
{
    (void)frame;
    yield();
    return 0;
}

/* SYS_SEND: Publish a message to a topic */
static int64_t sys_send_handler(struct trap_frame *frame)
{
    const char *utopic = (const char *)frame->x0;
    const char *udata = (const char *)frame->x1;
    uint32_t len = (uint32_t)frame->x2;
    char topic[MSG_ROUTER_TOPIC_LEN];
    char data[SYS_SEND_MAX_LEN];

    /* Topic: a NUL-terminated C string within the router's topic-name
     * window. Bytes after its NUL are not read. */
    if (strncpy_from_user(topic, utopic, sizeof(topic)) < 0) {
        return -1;
    }

    /* Data: caller-sized, but the Rust router treats it as a C string.
     * Require non-empty and an explicit NUL in the final byte. A payload
     * over the router's limit was dropped by the router before; it is an
     * error now, because the copy has a fixed size. */
    if (len == 0 || len > sizeof(data)) {
        return -1;
    }
    /* len - 1 is an index the caller chose: masked after the bounds check
     * above, like every such index (nospec.h, ADR 0019 section 1). */
    if (copy_from_user(data, udata, len) != 0 ||
        data[array_index_nospec((uint64_t)len - 1u, sizeof(data))] != '\0') {
        return -1;
    }

    /* Use the Rust message router (declared in slm_ffi.h) */
    return msg_router_publish((const uint8_t *)topic, (const uint8_t *)data);
}

/*
 * SYS_RECV: Take one message addressed to the component the caller runs.
 *
 * A task that runs no component has no messages: -1. The payload is cut to
 * len - 1 bytes and always NUL-terminated, so len 0 is rejected, before any
 * message is taken. timeout_ms (x3) is ignored.
 *
 * The component can be replaced between the lookup and the receive, and the
 * caller would then take the replacement's message: #1568 must close that
 * window before an EL0 task can be a component.
 *
 * Both ranges are checked against the user window before a message is
 * looked for. If a copy to the caller then faults (unmapped or read-only
 * memory), the call returns -1 and the message is not acknowledged: it is
 * still there for the next call.
 */
static int64_t sys_recv_handler(struct trap_frame *frame)
{
    char *topic_out = (char *)frame->x0;
    char *buf = (char *)frame->x1;
    uint32_t len = (uint32_t)frame->x2;
    char topic[MSG_ROUTER_TOPIC_LEN] = { 0 };

    if (len == 0 || !buf || !user_range_ok((uint64_t)(uintptr_t)buf, len)) {
        return -1;
    }
    if (!topic_out ||
        !user_range_ok((uint64_t)(uintptr_t)topic_out, MSG_ROUTER_TOPIC_LEN)) {
        return -1;
    }

    /* Task ids and component indexes are unrelated numbers (#1554). */
    struct task *t = task_current();
    int comp_idx = t ? component_find_by_task(t->id) : -1;
    if (comp_idx < 0) {
        return -1;
    }

    /* Use the Rust message router receive */
    extern const uint8_t *msg_router_receive(int32_t component_idx, uint8_t *topic_out);
    const uint8_t *data = msg_router_receive(comp_idx, (uint8_t *)topic);
    if (!data) {
        return -1;  /* No message available */
    }

    /* `data` is the router's mailbox (SYS_SEND_MAX_LEN bytes of kernel
     * memory). No publisher writes it before the acknowledgement below: a
     * full mailbox refuses a delivery, and a publisher whose wait runs out
     * leaves it as it is. A reset of the mailbox can still change it under
     * this copy (the component unsubscribed or unregistered from another
     * CPU, the window of #1568; #1921), so nothing here relies on its NUL:
     * the scan and the copy stop at the mailbox's last payload byte, whatever
     * the caller's len. The index is masked as well. */
    const uint32_t most = len - 1 < MSG_ROUTER_MAX_PAYLOAD ? len - 1 : MSG_ROUTER_MAX_PAYLOAD;
    uint32_t n = 0;
    while (n < most && data[array_index_nospec(n, SYS_SEND_MAX_LEN)]) {
        n++;
    }
    const char nul = '\0';
    if (copy_to_user(buf, data, n) != 0 ||
        copy_to_user(buf + n, &nul, 1) != 0 ||
        copy_to_user(topic_out, topic, sizeof(topic)) != 0) {
        return -1;  /* Not acknowledged: the message is kept */
    }

    /* Acknowledge receipt */
    extern void msg_router_ack(int32_t component_idx);
    msg_router_ack(comp_idx);
    return 0;
}

/* SYS_INFER: Run inference on a loaded model */
static int64_t sys_infer_handler(struct trap_frame *frame)
{
    uint32_t model_idx = (uint32_t)frame->x0;
    const void *input = (const void *)frame->x1;
    uint32_t in_len = (uint32_t)frame->x2;
    void *output = (void *)frame->x3;
    uint32_t out_len = (uint32_t)frame->x4;

    /* The engine works on kernel copies, so both lengths are bounded: an
     * empty buffer and one over SYS_INFER_MAX_FLOATS are refused. That
     * also keeps `len * sizeof(float)` from overflowing. */
    if (in_len == 0 || out_len == 0 ||
        in_len > SYS_INFER_MAX_FLOATS || out_len > SYS_INFER_MAX_FLOATS) {
        return -1;
    }
    const size_t in_bytes = (size_t)in_len * sizeof(float);
    const size_t out_bytes = (size_t)out_len * sizeof(float);

    /* Refuse an output range outside the user window before the model
     * runs; whether it is mapped and writable shows at the copy back. */
    if (!output || !user_range_ok((uint64_t)(uintptr_t)output, out_bytes)) {
        return -1;
    }

    /* Order, which is also the order of the errors (docs/api/syscalls.md):
     * the checks above; the two kernel buffers; the copy in (a fault ends
     * the call here, before any model is looked up); the inference, which
     * looks the model up, runs it and counts it; the copy out. A fault in
     * the copy out returns -1 after the inference has run and been counted:
     * it is not undone. */
    struct task *t = task_current();
    void *in = sys_buf_alloc(t, 0, in_bytes);
    void *out = sys_buf_alloc(t, 1, out_bytes);     /* zeroed: nothing of the kernel's leaves */
    int64_t rc = -1;
    if (in && out && copy_from_user(in, input, in_bytes) == 0) {
        rc = rust_infer(model_idx, (const float *)in, in_len, (float *)out, out_len);
        /* rc is the number of floats the model produced. Only those go
         * back, as before; the rest of the caller's buffer is untouched. */
        if (rc >= 0) {
            const size_t made = (size_t)rc < out_len ? (size_t)rc : out_len;
            if (copy_to_user(output, out, made * sizeof(float)) != 0) {
                rc = -1;
            }
        }
    }
    sys_buf_free(t, 0);
    sys_buf_free(t, 1);
    return rc;
}

/* SYS_SLEEP: Sleep for N milliseconds */
static int64_t sys_sleep_handler(struct trap_frame *frame)
{
    uint32_t ms = (uint32_t)frame->x0;
    slm_sleep_ms(ms);
    return 0;
}

/* SYS_LOG: Write a string to the kernel UART */
static int64_t sys_log_handler(struct trap_frame *frame)
{
    const char *ustr = (const char *)frame->x0;
    uint32_t len = (uint32_t)frame->x1;
    char str[SYS_LOG_MAX_LEN];

    if (len == 0) {
        return -1;
    }
    /* Only the bytes that are printed are copied, and only those must be
     * readable. */
    const uint32_t n = len < SYS_LOG_MAX_LEN ? len : SYS_LOG_MAX_LEN;
    if (copy_from_user(str, ustr, n) != 0) {
        return -1;
    }

    /* Print character by character (safe, bounded) */
    for (uint32_t i = 0; i < n; i++) {
        uart_putc(str[array_index_nospec(i, SYS_LOG_MAX_LEN)]);
    }
    return 0;
}

/* SYS_MMAP: Allocate and map zero-filled anonymous user pages.
 *
 *   x0 = hint (advisory; ignored today)
 *   x1 = len in bytes (rounded up to PAGE_SIZE)
 *   x2 = prot bits (PROT_READ | PROT_WRITE | PROT_EXEC)
 *   x3 = flags (reserved; today implicitly MAP_ANONYMOUS)
 *
 * Returns the user VA of the new mapping in x0, or -1 on failure
 * (overlong len, PMM exhausted, user-VA window exhausted, called
 * from a kernel-mode task). Pages are zero-filled before mapping.
 *
 * Allocation is via the per-task `user_va_next` bump cursor. Fresh
 * VA never aliases prior TLB entries from a prior munmap, so no
 * TLB invalidation is needed at install time.
 */
static int64_t sys_mmap_handler(struct trap_frame *frame)
{
    (void)frame->x0;   /* hint — ignored */
    uint64_t len    = frame->x1;
    uint32_t prot   = (uint32_t)frame->x2;
    uint32_t flags  = (uint32_t)frame->x3;
    (void)flags;       /* MAP_ANONYMOUS implicit */

    /* Reject zero / absurdly-large requests; cap guards the page-
     * count arithmetic below from integer-overflow shenanigans. */
    if (len == 0 || len > SYS_MMAP_MAX_LEN_BYTES) {
        return -1;
    }

    struct task *t = task_current();
    if (!t || !t->is_user || !t->user_l1_pa) {
        return -1;
    }

    uint64_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t total = pages * PAGE_SIZE;

    /* user_va_next is monotonic; cursor exhaustion = -1. */
    if (t->user_va_next < USER_MMAP_VA_START ||
        t->user_va_next + total > USER_VA_LIMIT) {
        return -1;
    }
    uint64_t base_va = t->user_va_next;

    /* Build the per-page VMM flags from the user's prot bits. PMM_OWNED
     * tells vmm_destroy_user_l1 (and vmm_user_unmap_page) to reclaim
     * the leaf when the mapping is torn down. */
    uint32_t vmm_flags = VMM_FLAG_USER | VMM_FLAG_PMM_OWNED;
    if (prot & PROT_READ)  vmm_flags |= VMM_FLAG_READ;
    if (prot & PROT_WRITE) vmm_flags |= VMM_FLAG_WRITE;
    if (prot & PROT_EXEC)  vmm_flags |= VMM_FLAG_EXEC;

    /* Allocate + map each page. On any failure mid-loop, roll back
     * by unmapping the partial range. vmm_user_unmap_range flushes the
     * TLB before freeing the PMM_OWNED leaves: TTBR0 is live here and
     * the next mmap reuses these VAs, so a stale entry would otherwise
     * reach a freed page (#1070). */
    for (uint64_t i = 0; i < pages; i++) {
        void *page = pmm_alloc_pages(1);
        if (!page) {
            (void)vmm_user_unmap_range(t->user_l1_pa, base_va, i);
            return -1;
        }
        memset(page, 0, PAGE_SIZE);

        if (vmm_user_map_page(t->user_l1_pa, base_va + i * PAGE_SIZE,
                              (uint64_t)(uintptr_t)page, vmm_flags) != 0) {
            pmm_free_pages(page, 1);
            (void)vmm_user_unmap_range(t->user_l1_pa, base_va, i);
            return -1;
        }
    }

    t->user_va_next = base_va + total;
    return (int64_t)base_va;
}

/* SYS_MUNMAP: Tear down pages previously returned by sys_mmap.
 *
 *   x0 = addr (must be page-aligned, in the mmap window)
 *   x1 = len in bytes (rounded up to PAGE_SIZE)
 *
 * Returns 0 on success, -1 on validation failure. The range is
 * unmapped with vmm_user_unmap_range: leaves invalidated, one TLB
 * range invalidate, then the PMM-owned pages freed (#1070).
 */
static int64_t sys_munmap_handler(struct trap_frame *frame)
{
    uint64_t addr = frame->x0;
    uint64_t len  = frame->x1;

    if (len == 0 || len > SYS_MMAP_MAX_LEN_BYTES) {
        return -1;
    }
    if ((addr & (PAGE_SIZE - 1)) != 0) {
        return -1;
    }

    struct task *t = task_current();
    if (!t || !t->is_user || !t->user_l1_pa) {
        return -1;
    }

    /* Only the mmap window is munmap-able; .text.user / stack are
     * managed by task_create_user / task_destroy. */
    if (addr < USER_MMAP_VA_START || addr >= USER_VA_LIMIT) {
        return -1;
    }
    uint64_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    if (addr + pages * PAGE_SIZE > USER_VA_LIMIT) {
        return -1;
    }

    /* Best-effort tear-down: continue past per-page failures so a
     * partially-mapped range still has its installed pages freed,
     * and report a single -1 on any failure. The caller cannot
     * recover per-page rc anyway. */
    /* The task's L1 is the active TTBR0_EL1 (we got here via SVC from
     * EL0). vmm_user_unmap_range invalidates the leaves, flushes the
     * range's TLB entries once, and only then frees the pages (#1070). */
    return vmm_user_unmap_range(t->user_l1_pa, addr, pages);
}

/* SYS_TOUCH_BLOCK: Touch a model memory block (update LRU timestamp).
 * x0 = block_index (uint16), x1 = pool_id (uint8), x2 = generation (uint32).
 * Packed into a ModelHandle and forwarded to rust_model_touch.
 * Returns 0 on success, -1 on invalid handle. #123. */
static int64_t sys_touch_block_handler(struct trap_frame *frame)
{
    /* Reconstruct ModelHandle from individual fields passed in
     * registers. User code cannot fabricate a valid handle without
     * the generation — stale or forged handles are caught by the
     * Rust side's generation check. Same layout as ModelHandle in
     * runtime/src/mm/model_mem.rs. */
    typedef struct { uint16_t block_index; uint8_t pool_id;
                     uint8_t _reserved; uint32_t generation; } Handle;
    Handle h;
    h.block_index = (uint16_t)frame->x0;
    h.pool_id     = (uint8_t)frame->x1;
    h._reserved   = 0;
    h.generation  = (uint32_t)frame->x2;

    extern int rust_model_touch(Handle handle);
    return rust_model_touch(h);
}

/* ============================================================================
 * Dispatch Table
 * ============================================================================ */

typedef int64_t (*syscall_handler_t)(struct trap_frame *frame);

static syscall_handler_t syscall_table[SYS_MAX] = {
    [SYS_EXIT]  = sys_exit_handler,
    [SYS_YIELD] = sys_yield_handler,
    [SYS_SEND]  = sys_send_handler,
    [SYS_RECV]  = sys_recv_handler,
    [SYS_INFER] = sys_infer_handler,
    [SYS_SLEEP] = sys_sleep_handler,
    [SYS_LOG]         = sys_log_handler,
    [SYS_TOUCH_BLOCK] = sys_touch_block_handler,
    [SYS_MMAP]   = sys_mmap_handler,
    [SYS_MUNMAP] = sys_munmap_handler,
};

void syscall_dispatch(struct trap_frame *frame)
{
    uint64_t sysno = frame->x8;

#if defined(CONFIG_USER_BENCH) && defined(ENABLE_BOOT_TESTS)
    bench_user_saw(sysno);
#endif
    if (sysno >= SYS_MAX) {
#if defined(ENABLE_BOOT_TESTS)
        /* A handler written the wrong way: it dereferences its user pointer
         * instead of copying through uaccess.h. Boot-test kernels only; the
         * PAN tests call it (test_uaccess.c). With PAN set the load faults
         * and the call returns -1; the byte itself only if PAN is off. */
        if (sysno == SYS_TEST_DIRECT_READ) {
            /* The window check stays, so the call can read no kernel byte. */
            frame->x0 = (uint64_t)(int64_t)(user_range_ok(frame->x0, 1)
                ? user_direct_read_for_test((const void *)(uintptr_t)frame->x0)
                : -1);
            return;
        }
#endif
#if defined(CONFIG_USER_BENCH)
        if (bench_user_syscall(sysno, frame)) {     /* `ubench` (#1673) */
            return;
        }
#endif
        uart_printf("[SYSCALL] Invalid syscall %lu from task '%s'\r\n",
                    (unsigned long)sysno,
                    task_current() ? task_current()->name : "?");
        frame->x0 = (uint64_t)(int64_t)-1;
        return;
    }

    /* The call number is a process's value and indexes a table of function
     * pointers: mask it after the bounds check above (nospec.h). */
    syscall_handler_t handler = syscall_table[array_index_nospec(sysno, SYS_MAX)];
    if (!handler) {
        frame->x0 = (uint64_t)(int64_t)-1;
        return;
    }

    int64_t result = handler(frame);
    frame->x0 = (uint64_t)result;
}
