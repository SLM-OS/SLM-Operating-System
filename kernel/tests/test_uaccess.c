/*
 * test_uaccess.c - Tests of ADR 0019 stage 1 part (a) (#1673): the checked
 * user copies and their fault fixup, PAN, the closed kernel level-1 table
 * and the per-CPU speculation set-up. ARM64, boot-test kernels.
 *
 * Most tests call a handler or a copy routine from the test's own task while
 * a user task is made current and its page table is loaded (ua_enter()). The
 * user task is never queued: it only lends its address space, in which the
 * stack page is mapped read-write for EL0 and the .text.user page read-only.
 * The kernel reaches the same two pages through its own identity mapping,
 * which is how the tests set up and inspect user memory. test_el0_* runs a
 * real EL0 program, so those calls come through the vectors.
 */

#include "test_harness.h"
#include "unity.h"

#if defined(ENABLE_BOOT_TESTS)

#include "arch.h"
#include "component.h"
#include "cpu_security.h"
#include "kbuf.h"
#include "nospec.h"
#include "pmm.h"
#include "sched.h"
#include "slm_ffi.h"
#include "slm_runner.h"     /* MSG_ROUTER_MAX_PAYLOAD */
#include "smp.h"
#include "spinlock.h"
#include "string.h"
#include "syscall.h"
#include "task.h"
#include "test_filter.h"
#include "test_wait.h"
#include "timer.h"
#include "trap.h"
#include "uaccess.h"
#include "uart.h"
#include "user_abi_test.h"
#include "vmm.h"
#include <stddef.h>
#include <stdint.h>

_Static_assert(USER_ABI_STACK_END == USER_STACK_TOP, "the EL0 program's stack end");
_Static_assert(USER_ABI_UNMAPPED_VA > USER_MMAP_VA_START + (1ull << 30) &&
               USER_ABI_UNMAPPED_VA < USER_VA_LIMIT, "the EL0 program's unmapped address");

extern void task_set_current(struct task *task);
extern void user_smoke_main(void *arg);
extern char __text_user_start[];

extern int msg_router_subscribe(const char *topic_name, int component_idx);
extern void msg_router_unsubscribe_all(int component_idx);
extern const uint8_t *msg_router_receive(int32_t component_idx, uint8_t *topic_out);
extern void msg_router_ack(int32_t component_idx);
extern int msg_router_publish_nowait(const uint8_t *topic_name, const uint8_t *data);

/* Equal as 64-bit integers, with a message that says what it means. */
#define UA_EQUAL_MSG(want, got, msg) \
    TEST_ASSERT_TRUE_MESSAGE((int64_t)(want) == (int64_t)(got), msg)

/* ---- A user address space to call from ---- */

#define UA_STACK    USER_STACK_PAGE_VA      /* read-write for EL0 */
#define UA_TEXT     USER_TEXT_VA            /* read-only for EL0 */
#define UA_UNMAPPED USER_ABI_UNMAPPED_VA    /* in the window, no mapping */

/* ESR_ELx of a data abort from the kernel's own level. */
#define ESR_EC(esr)         (((esr) >> 26) & 0x3Fu)
#define ESR_EC_DABT_SAME    0x25u
#define ESR_FSC_CLASS(esr)  ((esr) & 0x3Cu)
#define FSC_TRANSLATION     0x04u
#define FSC_PERMISSION      0x0Cu
#define ESR_WNR             (1u << 6)

struct ua {
    struct task *t;
    uint8_t *stack;         /* the kernel's view of the page at UA_STACK */
    const uint8_t *text;    /* the kernel's view of the page at UA_TEXT */
    struct task *prev;
    irq_flags_t flags;
};

static bool ua_begin(struct ua *u)
{
    memset(u, 0, sizeof(*u));
    u->t = task_create_user("uaccess", (task_entry_t)user_smoke_main, NULL,
                            TASK_PRIORITY_NORMAL);
    if (!u->t) {
        return false;
    }
    u->stack = (uint8_t *)(uintptr_t)u->t->user_stack_phys;
    u->text = (const uint8_t *)__text_user_start;
    memset(u->stack, 0, PAGE_SIZE);
    return true;
}

static void ua_end(struct ua *u)
{
    if (u->t) {
        u->t->state = TASK_TERMINATED;
        task_destroy(u->t);
        u->t = NULL;
    }
}

/*
 * Between ua_enter() and ua_leave() the user task is current and its table
 * is loaded, with interrupts masked: the test still runs on its own task's
 * stack, so a tick must not switch tasks here (as dispatch_as() in
 * test_syscall.c). No assertion in between: a failing one would not return.
 */
static void ua_enter(struct ua *u)
{
    u->flags = irq_save();
    u->prev = task_current();
    task_set_current(u->t);
    vmm_user_addrspace_switch(u->t->user_l1_pa, u->t->user_asid);
}

static void ua_leave(struct ua *u)
{
    vmm_user_addrspace_switch(vmm_boot_l1_pa(), VMM_KERNEL_ASID);
    task_set_current(u->prev);
    irq_restore(u->flags);
}

static int64_t ua_call(struct ua *u, uint64_t nr, uint64_t a0, uint64_t a1,
                       uint64_t a2, uint64_t a3, uint64_t a4)
{
    struct trap_frame f;
    memset(&f, 0, sizeof(f));
    f.x8 = nr;
    f.x0 = a0;
    f.x1 = a1;
    f.x2 = a2;
    f.x3 = a3;
    f.x4 = a4;
    ua_enter(u);
    syscall_dispatch(&f);
    ua_leave(u);
    return (int64_t)f.x0;
}

/* What the copy layer refused since `before`. */
struct ua_delta {
    uint64_t refused, fixed, esr, far;
};

static struct ua_delta ua_since(struct uaccess_stats before)
{
    const struct uaccess_stats now = uaccess_stats_get();
    return (struct ua_delta){ now.range_refused - before.range_refused,
                              now.faults_fixed - before.faults_fixed,
                              now.last_esr, now.last_far };
}

/* ---- The index mask ---- */

/* Test: array_index_nospec() leaves an index below the size alone and makes
 * any other 0. part (c) will use it for handle indexes. */
static void test_nospec_index_mask(void)
{
    volatile uint64_t size = 10;
    for (volatile uint64_t i = 0; i < 10; i++) {
        TEST_ASSERT_EQUAL_UINT64(i, array_index_nospec(i, size));
    }
    static const uint64_t out[] = { 10, 11, 0x100, 1ull << 32, 1ull << 63, UINT64_MAX };
    for (uint32_t k = 0; k < sizeof(out) / sizeof(out[0]); k++) {
        volatile uint64_t i = out[k];
        TEST_ASSERT_EQUAL_UINT64(0, array_index_nospec(i, size));
    }
    volatile uint64_t none = 0;
    volatile uint64_t zero = 0;
    TEST_ASSERT_EQUAL_UINT64(0, array_index_nospec(zero, none));
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, array_index_mask_nospec(zero, size));
    TEST_ASSERT_EQUAL_UINT64(0, array_index_mask_nospec(size, size));
}

/* ---- The range check ---- */

static void test_user_range_ok_bounds(void)
{
    TEST_ASSERT_TRUE(user_range_ok(USER_VA_BASE, 1));
    TEST_ASSERT_TRUE(user_range_ok(USER_VA_BASE, 0));
    TEST_ASSERT_TRUE(user_range_ok(USER_VA_LIMIT - 1, 1));
    TEST_ASSERT_TRUE(user_range_ok(USER_VA_BASE, USER_VA_LIMIT - USER_VA_BASE));
    TEST_ASSERT_TRUE(user_range_ok(USER_VA_LIMIT, 0));

    TEST_ASSERT_FALSE(user_range_ok(0, 1));
    TEST_ASSERT_FALSE(user_range_ok(0, 0));
    TEST_ASSERT_FALSE(user_range_ok(USER_VA_BASE - 1, 1));
    TEST_ASSERT_FALSE(user_range_ok(USER_VA_BASE - 1, 2));
    TEST_ASSERT_FALSE(user_range_ok(USER_VA_LIMIT, 1));
    TEST_ASSERT_FALSE(user_range_ok(USER_VA_LIMIT - 1, 2));
    TEST_ASSERT_FALSE(user_range_ok(USER_VA_BASE, USER_VA_LIMIT - USER_VA_BASE + 1));
    TEST_ASSERT_FALSE(user_range_ok(USER_VA_BASE + 8, UINT64_MAX));       /* wraps */
    TEST_ASSERT_FALSE(user_range_ok(UINT64_MAX, 1));
    TEST_ASSERT_FALSE(user_range_ok(UINT64_MAX - 7, 16));                 /* wraps */
    TEST_ASSERT_FALSE(user_range_ok(KERNEL_VA_BASE + USER_VA_BASE, 8));   /* high half */
}

/* ---- The copies ---- */

/* Test: bytes arrive unchanged in both directions at every length and
 * alignment the three loops of user_copy.S take (32-byte, 8-byte, byte), and
 * nothing next to the range is written. */
static void test_copy_user_copies_every_length(void)
{
    static uint8_t kbuf[400];
    static uint8_t want[400];
    struct ua u;
    uint32_t bad_in = 0, bad_out = 0, bad_rc = 0, bad_guard = 0;
    TEST_ASSERT_TRUE(ua_begin(&u));
    for (uint32_t off = 0; off < 9; off++) {
        for (uint32_t len = 0; len <= 300; len += (len < 70 ? 1 : 37)) {
            for (uint32_t i = 0; i < sizeof(want); i++) {
                want[i] = (uint8_t)(i * 7u + len + off);
            }
            /* In: the kernel's view writes the page, the copy reads it. */
            memset(u.stack, 0xEE, 512);
            memcpy(u.stack + 64 + off, want, len);
            memset(kbuf, 0xAA, sizeof(kbuf));
            ua_enter(&u);
            int rc_in = copy_from_user(kbuf + 8, (const void *)(UA_STACK + 64 + off), len);
            ua_leave(&u);
            bad_rc += rc_in != 0;
            bad_in += memcmp(kbuf + 8, want, len) != 0;
            bad_guard += kbuf[7] != 0xAA || kbuf[8 + len] != 0xAA;

            /* Out: the copy writes the page, the kernel's view reads it. */
            memset(u.stack, 0xEE, 512);
            ua_enter(&u);
            int rc_out = copy_to_user((void *)(UA_STACK + 64 + off), want, len);
            ua_leave(&u);
            bad_rc += rc_out != 0;
            bad_out += memcmp(u.stack + 64 + off, want, len) != 0;
            bad_guard += u.stack[64 + off - 1] != 0xEE || u.stack[64 + off + len] != 0xEE;
        }
    }
    ua_end(&u);
    TEST_ASSERT_EQUAL_UINT32(0, bad_rc);
    TEST_ASSERT_EQUAL_UINT32(0, bad_in);
    TEST_ASSERT_EQUAL_UINT32(0, bad_out);
    TEST_ASSERT_EQUAL_UINT32(0, bad_guard);
}

/* Test: a range that is not inside the user window is refused by the check,
 * before any access. One of the addresses is the kernel's own address of the
 * very page that the caller may use through its user address. */
static void test_copy_user_refuses_ranges_outside_the_window(void)
{
    struct ua u;
    uint8_t kbuf[16] = { 0 };
    TEST_ASSERT_TRUE(ua_begin(&u));
    const struct {
        uint64_t va, len;
    } c[] = {
        { 0, 8 },                                       /* NULL */
        { (uint64_t)(uintptr_t)u.stack, 8 },            /* the page's kernel address */
        { KERNEL_VA_BASE + (uint64_t)(uintptr_t)u.stack, 8 },   /* and its high alias */
        { USER_VA_BASE - 4, 8 },                        /* straddles the start */
        { USER_VA_LIMIT - 4, 8 },                       /* straddles the end */
        { USER_VA_LIMIT, 1 },
        { UINT64_MAX - 3, 8 },                          /* wraps */
        { UA_STACK, UINT64_MAX },
    };
    enum { N = sizeof(c) / sizeof(c[0]) };
    int rc_in[N], rc_out[N];
    const struct uaccess_stats before = uaccess_stats_get();
    ua_enter(&u);
    for (uint32_t i = 0; i < N; i++) {
        rc_in[i] = copy_from_user(kbuf, (const void *)(uintptr_t)c[i].va, c[i].len);
        rc_out[i] = copy_to_user((void *)(uintptr_t)c[i].va, kbuf, c[i].len);
    }
    ua_leave(&u);
    const struct ua_delta d = ua_since(before);
    ua_end(&u);
    for (uint32_t i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_INT(-1, rc_in[i]);
        TEST_ASSERT_EQUAL_INT(-1, rc_out[i]);
    }
    TEST_ASSERT_EQUAL_UINT64(2u * N, d.refused);
    TEST_ASSERT_EQUAL_UINT64(0, d.fixed);       /* none of them reached an access */
}

/* Test: an address inside the window that the caller's page table does not
 * allow faults in the copy, and the fixup turns the fault into -1: a page
 * that is not mapped, a range that runs off its page into one that is not,
 * and a store to a read-only page. A load from the read-only page works. */
static void test_copy_user_fault_returns_an_error(void)
{
    struct ua u;
    static uint8_t kbuf[64];
    TEST_ASSERT_TRUE(ua_begin(&u));
    memset(u.stack + PAGE_SIZE - 8, 0x5A, 8);
    memset(kbuf, 0x11, sizeof(kbuf));

    struct uaccess_stats s0 = uaccess_stats_get();
    ua_enter(&u);
    int unmapped_in = copy_from_user(kbuf, (const void *)UA_UNMAPPED, 16);
    ua_leave(&u);
    const struct ua_delta d_unmapped_in = ua_since(s0);

    s0 = uaccess_stats_get();
    ua_enter(&u);
    int unmapped_out = copy_to_user((void *)UA_UNMAPPED, kbuf, 16);
    ua_leave(&u);
    const struct ua_delta d_unmapped_out = ua_since(s0);

    /* 5 bytes on the stack page, then the page after it. */
    s0 = uaccess_stats_get();
    ua_enter(&u);
    int straddle_in = copy_from_user(kbuf, (const void *)(USER_STACK_TOP - 5), 40);
    ua_leave(&u);
    const struct ua_delta d_straddle_in = ua_since(s0);

    s0 = uaccess_stats_get();
    ua_enter(&u);
    int straddle_out = copy_to_user((void *)(USER_STACK_TOP - 5), kbuf, 40);
    ua_leave(&u);
    const struct ua_delta d_straddle_out = ua_since(s0);

    s0 = uaccess_stats_get();
    const uint8_t text0 = u.text[0];
    ua_enter(&u);
    int readonly_out = copy_to_user((void *)UA_TEXT, kbuf, 8);
    ua_leave(&u);
    const struct ua_delta d_readonly_out = ua_since(s0);
    const bool text_kept = u.text[0] == text0;

    s0 = uaccess_stats_get();
    ua_enter(&u);
    int readonly_in = copy_from_user(kbuf, (const void *)UA_TEXT, 32);
    ua_leave(&u);
    const struct ua_delta d_readonly_in = ua_since(s0);
    const bool text_read = memcmp(kbuf, u.text, 32) == 0;
    ua_end(&u);

    TEST_ASSERT_EQUAL_INT(-1, unmapped_in);
    TEST_ASSERT_EQUAL_UINT64(1, d_unmapped_in.fixed);
    TEST_ASSERT_EQUAL_UINT64(0, d_unmapped_in.refused);
    TEST_ASSERT_EQUAL_HEX32(ESR_EC_DABT_SAME, ESR_EC(d_unmapped_in.esr));
    TEST_ASSERT_EQUAL_HEX32(FSC_TRANSLATION, ESR_FSC_CLASS(d_unmapped_in.esr));
    TEST_ASSERT_EQUAL_HEX64(UA_UNMAPPED, d_unmapped_in.far);

    TEST_ASSERT_EQUAL_INT(-1, unmapped_out);
    TEST_ASSERT_EQUAL_UINT64(1, d_unmapped_out.fixed);
    TEST_ASSERT_EQUAL_HEX32(FSC_TRANSLATION, ESR_FSC_CLASS(d_unmapped_out.esr));
    TEST_ASSERT_TRUE(d_unmapped_out.esr & ESR_WNR);

    /* The fault is reported at the first byte that is not mapped. */
    TEST_ASSERT_EQUAL_INT(-1, straddle_in);
    TEST_ASSERT_EQUAL_UINT64(1, d_straddle_in.fixed);
    TEST_ASSERT_EQUAL_HEX32(FSC_TRANSLATION, ESR_FSC_CLASS(d_straddle_in.esr));
    TEST_ASSERT_EQUAL_HEX64(USER_STACK_TOP, d_straddle_in.far);
    TEST_ASSERT_EQUAL_INT(-1, straddle_out);
    TEST_ASSERT_EQUAL_UINT64(1, d_straddle_out.fixed);
    TEST_ASSERT_EQUAL_HEX64(USER_STACK_TOP, d_straddle_out.far);

    TEST_ASSERT_EQUAL_INT(-1, readonly_out);
    TEST_ASSERT_EQUAL_UINT64(1, d_readonly_out.fixed);
    TEST_ASSERT_EQUAL_HEX32(FSC_PERMISSION, ESR_FSC_CLASS(d_readonly_out.esr));
    TEST_ASSERT_TRUE(d_readonly_out.esr & ESR_WNR);
    TEST_ASSERT_EQUAL_HEX64(UA_TEXT, d_readonly_out.far);
    TEST_ASSERT_TRUE_MESSAGE(text_kept, "a refused store changed the read-only page");

    TEST_ASSERT_EQUAL_INT(0, readonly_in);
    TEST_ASSERT_EQUAL_UINT64(0, d_readonly_in.fixed);
    TEST_ASSERT_TRUE(text_read);
}

/* Test: strncpy_from_user() stops at the NUL, reads nothing after it (a
 * string that ends with its page is fine), and tells a missing NUL from a
 * fault. */
static void test_strncpy_from_user(void)
{
    struct ua u;
    char k[16];
    TEST_ASSERT_TRUE(ua_begin(&u));
    memcpy(u.stack + 16, "topic", 6);
    memset(u.stack + 64, 'x', 16);                      /* no NUL in 16 */
    memcpy(u.stack + 96, "0123456789abcde", 16);        /* NUL is the 16th byte */
    memcpy(u.stack + PAGE_SIZE - 3, "ab", 3);           /* ends with the page */
    memset(u.stack + PAGE_SIZE - 40, 'y', 37);

    memset(k, '#', sizeof(k));
    ua_enter(&u);
    long plain = strncpy_from_user(k, (const char *)(UA_STACK + 16), 16);
    ua_leave(&u);
    const bool plain_ok = strcmp(k, "topic") == 0 && k[6] == '#';

    ua_enter(&u);
    long no_nul = strncpy_from_user(k, (const char *)(UA_STACK + 64), 16);
    long last = strncpy_from_user(k, (const char *)(UA_STACK + 96), 16);
    ua_leave(&u);
    const bool last_ok = strcmp(k, "0123456789abcde") == 0;

    const struct uaccess_stats s0 = uaccess_stats_get();
    ua_enter(&u);
    long at_end = strncpy_from_user(k, (const char *)(USER_STACK_TOP - 3), 16);
    ua_leave(&u);
    const struct ua_delta d_end = ua_since(s0);
    const bool end_ok = strcmp(k, "ab") == 0;

    const struct uaccess_stats s1 = uaccess_stats_get();
    ua_enter(&u);
    /* 'a', 'b' and no NUL before the page ends: the next byte faults. */
    u.stack[PAGE_SIZE - 1] = 'c';
    long off_page = strncpy_from_user(k, (const char *)(USER_STACK_TOP - 3), 16);
    long null = strncpy_from_user(k, NULL, 16);
    long kernel = strncpy_from_user(k, (const char *)u.stack, 16);
    long unmapped = strncpy_from_user(k, (const char *)UA_UNMAPPED, 16);
    long window_end = strncpy_from_user(k, (const char *)USER_VA_LIMIT, 16);
    ua_leave(&u);
    const struct ua_delta d_bad = ua_since(s1);
    ua_end(&u);

    TEST_ASSERT_EQUAL_INT64(5, plain);
    TEST_ASSERT_TRUE(plain_ok);
    TEST_ASSERT_EQUAL_INT64(-2, no_nul);
    TEST_ASSERT_EQUAL_INT64(15, last);
    TEST_ASSERT_TRUE(last_ok);
    TEST_ASSERT_EQUAL_INT64(2, at_end);
    TEST_ASSERT_TRUE(end_ok);
    UA_EQUAL_MSG(0, d_end.fixed, "it read past the string's NUL");
    TEST_ASSERT_EQUAL_INT64(-1, off_page);
    TEST_ASSERT_EQUAL_INT64(-1, null);
    TEST_ASSERT_EQUAL_INT64(-1, kernel);
    TEST_ASSERT_EQUAL_INT64(-1, unmapped);
    TEST_ASSERT_EQUAL_INT64(-1, window_end);
    TEST_ASSERT_EQUAL_UINT64(2, d_bad.fixed);       /* off_page, unmapped */
    TEST_ASSERT_EQUAL_UINT64(3, d_bad.refused);     /* null, kernel, window_end */
}

/* ---- Every system call that takes a pointer ---- */

/*
 * Test: SYS_LOG, SYS_SEND, SYS_RECV and SYS_INFER with a NULL, a kernel, an
 * unmapped and a page-straddling pointer in each pointer argument, and a
 * read-only one in each argument the call writes through, return an error;
 * the same calls with good pointers work, before and after. (The other calls
 * take no pointer: SYS_MMAP's hint is not used as one.) `how` says which part
 * of the copy layer must have refused: 'r' the range check, 'f' the fault
 * fixup, 'h' the handler's own check of the window before anything is
 * copied, '-' nothing (a good call).
 *
 * SYS_RECV's cases here are those refused before a message is looked for;
 * test_sys_recv_keeps_the_message_when_the_copy_faults has the others. The
 * caller runs a registered component with a message waiting, so nothing but
 * the handler's check stands between these calls and a copy: without it the
 * copy routine's range check refuses them ('r', not 'h').
 * SYS_INFER runs without a model, so a good call returns an error too; its
 * input is copied before the model is looked up, which the counters show.
 */
static int ua_register_last(const char *name);

static void test_syscalls_refuse_bad_pointers(void)
{
    struct ua u;
    TEST_ASSERT_TRUE(ua_begin(&u));
    int idx = ua_register_last("ua-args");
    if (idx < 0 || component_set_task((uint32_t)idx, u.t->id) != 0) {
        (void)component_unregister((uint32_t)idx);
        ua_end(&u);
        TEST_FAIL_MESSAGE("could not make the user task a component");
    }
    (void)msg_router_subscribe("/ua/args", idx);
    (void)msg_router_publish_nowait((const uint8_t *)"/ua/args", (const uint8_t *)"waiting");
    const uint64_t kva = (uint64_t)(uintptr_t)u.stack;      /* same page, kernel address */
    const uint64_t ok = UA_STACK + 256;
    const uint64_t topic = UA_STACK + 512;
    const uint64_t off_page = USER_STACK_TOP - 2;
    memcpy(u.stack + 256, "hello\n", 7);                    /* a C string of 7 bytes */
    memcpy(u.stack + 512, "/ua/none", 9);
    memset(u.stack + PAGE_SIZE - 2, 'z', 2);

    const struct {
        uint64_t nr, a0, a1, a2, a3, a4;
        bool fails;
        char how;
        const char *what;
    } c[] = {
        { SYS_LOG, ok, 6, 0, 0, 0, false, '-', "log: good" },
        { SYS_LOG, 0, 6, 0, 0, 0, true, 'r', "log: NULL" },
        { SYS_LOG, kva, 6, 0, 0, 0, true, 'r', "log: kernel" },
        { SYS_LOG, UA_UNMAPPED, 6, 0, 0, 0, true, 'f', "log: unmapped" },
        { SYS_LOG, off_page, 6, 0, 0, 0, true, 'f', "log: runs off its page" },
        { SYS_LOG, USER_VA_LIMIT - 2, 6, 0, 0, 0, true, 'r', "log: runs off the window" },

        { SYS_SEND, topic, ok, 7, 0, 0, false, '-', "send: good" },
        { SYS_SEND, 0, ok, 7, 0, 0, true, 'r', "send: topic NULL" },
        { SYS_SEND, kva + 512, ok, 7, 0, 0, true, 'r', "send: topic kernel" },
        { SYS_SEND, UA_UNMAPPED, ok, 7, 0, 0, true, 'f', "send: topic unmapped" },
        { SYS_SEND, off_page, ok, 7, 0, 0, true, 'f', "send: topic runs off its page" },
        { SYS_SEND, topic, 0, 7, 0, 0, true, 'r', "send: data NULL" },
        { SYS_SEND, topic, kva + 256, 7, 0, 0, true, 'r', "send: data kernel" },
        { SYS_SEND, topic, UA_UNMAPPED, 7, 0, 0, true, 'f', "send: data unmapped" },
        { SYS_SEND, topic, off_page, 7, 0, 0, true, 'f', "send: data runs off its page" },
        /* The handler's own rules, on good pointers (IPC-H2). */
        { SYS_SEND, topic, ok, 6, 0, 0, true, '-', "send: last byte not NUL" },
        { SYS_SEND, topic, ok, 0, 0, 0, true, '-', "send: length 0" },
        { SYS_SEND, topic, ok, MSG_ROUTER_MAX_PAYLOAD + 2u, 0, 0, true, '-',
          "send: longer than a message" },
        { SYS_SEND, UA_STACK + 1024, ok, 7, 0, 0, true, '-', "send: topic without NUL" },

        { SYS_RECV, 0, ok, 8, 0, 0, true, 'h', "recv: topic_out NULL" },
        { SYS_RECV, kva, ok, 8, 0, 0, true, 'h', "recv: topic_out kernel" },
        { SYS_RECV, USER_VA_LIMIT - 8, ok, 8, 0, 0, true, 'h', "recv: topic_out off the window" },
        { SYS_RECV, topic, 0, 8, 0, 0, true, 'h', "recv: buffer NULL" },
        { SYS_RECV, topic, kva, 8, 0, 0, true, 'h', "recv: buffer kernel" },
        { SYS_RECV, topic, USER_VA_LIMIT - 4, 8, 0, 0, true, 'h', "recv: buffer off the window" },

        { SYS_INFER, 0, 0, 2, ok, 2, true, 'r', "infer: input NULL" },
        { SYS_INFER, 0, kva, 2, ok, 2, true, 'r', "infer: input kernel" },
        { SYS_INFER, 0, UA_UNMAPPED, 2, ok, 2, true, 'f', "infer: input unmapped" },
        { SYS_INFER, 0, off_page, 2, ok, 2, true, 'f', "infer: input runs off its page" },
        { SYS_INFER, 0, ok, 2, 0, 2, true, 'h', "infer: output NULL" },
        { SYS_INFER, 0, ok, 2, kva, 2, true, 'h', "infer: output kernel" },
        { SYS_INFER, 0, ok, 2, USER_VA_LIMIT - 4, 2, true, 'h', "infer: output off the window" },
        { SYS_INFER, 0, ok, 0x40000001u, ok, 1, true, 'h', "infer: input length overflows" },
        { SYS_INFER, 0, ok, 1, ok, 0x40000001u, true, 'h', "infer: output length overflows" },

        { SYS_LOG, ok, 6, 0, 0, 0, false, '-', "log: good, after all of them" },
        { SYS_SEND, topic, ok, 7, 0, 0, false, '-', "send: good, after all of them" },
    };
    memset(u.stack + 1024, 'q', MSG_ROUTER_TOPIC_LEN);      /* a topic without NUL */

    uint32_t wrong = 0;
    for (uint32_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        const struct uaccess_stats s0 = uaccess_stats_get();
        const int64_t r = ua_call(&u, c[i].nr, c[i].a0, c[i].a1, c[i].a2, c[i].a3, c[i].a4);
        const struct ua_delta d = ua_since(s0);
        bool good = c[i].fails ? r == -1 : r >= 0;
        switch (c[i].how) {
        case 'r': good = good && d.refused == 1 && d.fixed == 0; break;
        case 'f': good = good && d.refused == 0 && d.fixed == 1; break;
        default:  good = good && d.refused == 0 && d.fixed == 0; break;
        }
        if (!good) {
            wrong++;
            uart_printf("[uaccess] %s: returned %ld, range refused %lu, faults fixed %lu\n",
                        c[i].what, (long)r, (unsigned long)d.refused,
                        (unsigned long)d.fixed);
        }
    }
    /* The component's message was there for every SYS_RECV above and none
     * took it; a good SYS_RECV does. */
    const bool waiting = msg_router_receive(idx, NULL) != NULL;
    const int64_t got = ua_call(&u, SYS_RECV, topic, ok, 8, 0, 0);
    const bool payload = memcmp(u.stack + 256, "waiting", 8) == 0;
    msg_router_unsubscribe_all(idx);
    (void)component_unregister((uint32_t)idx);
    ua_end(&u);
    UA_EQUAL_MSG(0, wrong, "a system call took a bad pointer");
    TEST_ASSERT_TRUE_MESSAGE(waiting, "a refused SYS_RECV took the component's message");
    TEST_ASSERT_EQUAL_INT64(0, got);
    TEST_ASSERT_TRUE(payload);
}

/* Register a component in the registry's last slot (as el0_register_last()
 * in test_syscall.c: stale component tasks poll the low indexes). */
static int ua_register_last(const char *name)
{
    uint32_t fillers = 0;
    int idx;
    char filler[] = "ua-filler-A";      /* a name can be registered once (#1876) */
    do {
        idx = component_register(filler, "1.0", COMPONENT_TYPE_SERVICE, TASK_PRIORITY_NORMAL);
        filler[sizeof(filler) - 2]++;
        if (idx >= 0 && idx != COMPONENT_MAX_COUNT - 1) {
            fillers |= 1u << idx;
        }
    } while (idx >= 0 && idx != COMPONENT_MAX_COUNT - 1);
    if (idx >= 0) {
        (void)component_unregister((uint32_t)idx);
        idx = component_register(name, "1.0", COMPONENT_TYPE_SERVICE, TASK_PRIORITY_NORMAL);
    }
    for (uint32_t i = 0; i < COMPONENT_MAX_COUNT; i++) {
        if (fillers & (1u << i)) {
            (void)component_unregister(i);
        }
    }
    return idx;
}

/* Test: SYS_RECV whose copy to the caller faults returns an error and leaves
 * the message for the next call; with good pointers that call then gets it.
 * Each pointer argument: unmapped, read-only, running off its page. */
static void test_sys_recv_keeps_the_message_when_the_copy_faults(void)
{
    struct ua u;
    TEST_ASSERT_TRUE(ua_begin(&u));
    int idx = ua_register_last("ua-recv");
    if (idx < 0 || component_set_task((uint32_t)idx, u.t->id) != 0) {
        (void)component_unregister((uint32_t)idx);
        ua_end(&u);
        TEST_FAIL_MESSAGE("could not make the user task a component");
    }
    (void)msg_router_subscribe("/ua/recv", idx);
    (void)msg_router_publish_nowait((const uint8_t *)"/ua/recv", (const uint8_t *)"payload");

    const uint64_t buf = UA_STACK + 128, topic = UA_STACK + 512;
    const struct {
        uint64_t topic_out, buf, len;
        const char *what;
    } c[] = {
        { topic, UA_UNMAPPED, 16, "buffer unmapped" },
        { topic, UA_TEXT, 16, "buffer read-only" },
        { topic, USER_STACK_TOP - 3, 16, "buffer runs off its page" },
        { UA_UNMAPPED, buf, 16, "topic_out unmapped" },
        { UA_TEXT, buf, 16, "topic_out read-only" },
        { USER_STACK_TOP - 4, buf, 16, "topic_out runs off its page" },
    };
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        const struct uaccess_stats s0 = uaccess_stats_get();
        const int64_t r = ua_call(&u, SYS_RECV, c[i].topic_out, c[i].buf, c[i].len, 0, 0);
        const struct ua_delta d = ua_since(s0);
        const bool waiting = msg_router_receive(idx, NULL) != NULL;
        if (r != -1 || d.fixed != 1 || !waiting) {
            wrong++;
            uart_printf("[uaccess] recv, %s: returned %ld, faults fixed %lu, message %s\n",
                        c[i].what, (long)r, (unsigned long)d.fixed,
                        waiting ? "kept" : "LOST");
        }
    }
    memset(u.stack + 128, 'X', 16);
    const int64_t got = ua_call(&u, SYS_RECV, topic, buf, 16, 0, 0);
    const bool payload = memcmp(u.stack + 128, "payload", 8) == 0 && u.stack[136] == 'X';
    const bool named = strcmp((const char *)u.stack + 512, "/ua/recv") == 0;
    const bool taken = msg_router_receive(idx, NULL) == NULL;

    msg_router_unsubscribe_all(idx);
    (void)component_unregister((uint32_t)idx);
    ua_end(&u);
    UA_EQUAL_MSG(0, wrong, "SYS_RECV with a bad pointer");
    TEST_ASSERT_EQUAL_INT64(0, got);
    TEST_ASSERT_TRUE_MESSAGE(payload, "the kept message did not arrive whole");
    TEST_ASSERT_TRUE(named);
    TEST_ASSERT_TRUE(taken);
}

/* ---- PAN ---- */

/* Test: a handler that reads its user pointer with a plain load, not through
 * copy_from_user(), faults. The byte is there and readable for EL0, as the
 * checked copy of the same address shows, so what stops the load is PAN: a
 * permission fault on a read, at that address. */
static void test_direct_user_read_faults_under_pan(void)
{
    struct ua u;
    uint8_t byte = 0;
    TEST_ASSERT_TRUE(ua_begin(&u));
    u.stack[300] = 0x5C;
    const struct uaccess_stats s0 = uaccess_stats_get();
    const int64_t direct = ua_call(&u, SYS_TEST_DIRECT_READ, UA_STACK + 300, 0, 0, 0, 0);
    const struct ua_delta d = ua_since(s0);
    ua_enter(&u);
    const int checked = copy_from_user(&byte, (const void *)(UA_STACK + 300), 1);
    ua_leave(&u);
    ua_end(&u);

    UA_EQUAL_MSG(0, checked, "the checked copy of the same byte failed");
    TEST_ASSERT_EQUAL_HEX8(0x5C, byte);
    UA_EQUAL_MSG(-1, direct,
        "a handler read user memory without the copy routines: PAN is not on");
    TEST_ASSERT_EQUAL_UINT64(1, d.fixed);
    TEST_ASSERT_EQUAL_HEX32(ESR_EC_DABT_SAME, ESR_EC(d.esr));
    TEST_ASSERT_EQUAL_HEX32(FSC_PERMISSION, ESR_FSC_CLASS(d.esr));
    TEST_ASSERT_FALSE(d.esr & ESR_WNR);
    TEST_ASSERT_EQUAL_HEX64(UA_STACK + 300, d.far);
}

/* ---- The same from EL0 ---- */

#define UA_REPORT_IDX       61      /* a router index no component or test uses */
#define UA_REPORT_WAIT_MS   5000u

static uint32_t ua_ms_since(uint64_t start)
{
    return (uint32_t)((timer_get_count() - start) * 1000u / timer_get_frequency());
}

/* Test: an EL0 program makes every pointer-taking call with a pointer the
 * kernel must refuse, through the real vectors, and the careless test
 * handler; each returns an error, the valid call after them works, and the
 * program gets to its report: neither it nor the kernel was stopped. */
/* Runs an EL0 program to its report (r, USER_ABI_REPORT_LEN bytes) and its
 * end. False if it never reported. */
static bool ua_run_el0(const char *name, void (*entry)(void *), void *arg, char *r)
{
    memset(r, 0, USER_ABI_REPORT_LEN);
    struct task *t = task_create_user(name, entry, arg, TASK_PRIORITY_NORMAL);
    if (!t) {
        uart_printf("[uaccess] %s: the EL0 task could not be made\n", name);
        return false;
    }
    if (msg_router_subscribe(USER_ABI_TOPIC, UA_REPORT_IDX) != 0) {
        uart_printf("[uaccess] %s: could not subscribe to the report topic\n", name);
        t->state = TASK_TERMINATED;
        task_destroy(t);
        return false;
    }
    const uint32_t id = t->id;
    bool reported = false;
    scheduler_add_task(t);
    for (uint64_t start = timer_get_count();
         !reported && ua_ms_since(start) < UA_REPORT_WAIT_MS;) {
        const uint8_t *msg = msg_router_receive(UA_REPORT_IDX, NULL);
        if (msg) {
            for (int i = 0; i < USER_ABI_REPORT_LEN - 1 && msg[i]; i++) {
                r[i] = (char)msg[i];
            }
            msg_router_ack(UA_REPORT_IDX);
            reported = true;
        } else {
            task_sleep_ms(1);
        }
    }
    msg_router_unsubscribe_all(UA_REPORT_IDX);
    for (uint64_t w = timer_get_count(); ua_ms_since(w) < UA_REPORT_WAIT_MS;) {
        const struct task *cur = task_get(id);
        if (!cur || cur->state == TASK_TERMINATED) {
            break;
        }
        task_sleep_ms(1);
    }
    return reported;
}

static void test_el0_bad_pointers_return_errors(void)
{
    static uint8_t kernel_bytes[16] = "kernel secret!!";
    char r[USER_ABI_REPORT_LEN];
    const bool reported = ua_run_el0("el0-badptr", user_abi_badptr_main, kernel_bytes, r);
    uart_printf("[uaccess] EL0 bad pointers: report '%s', expected '%s'\n", r,
                USER_ABI_BADPTR_WANT);
    TEST_ASSERT_TRUE_MESSAGE(reported, "the EL0 program never reported");
    TEST_ASSERT_EQUAL_STRING(USER_ABI_BADPTR_WANT, r);
}

/* Test: a system call that takes a fault in the kernel and returns an error
 * leaves the caller's thread pointer (TPIDR_EL0) as it was. An EL0 program
 * sets the register, makes three such calls and reads it after each; the
 * fault counter shows that the three faults were taken. With SLOT_TRACE=ON
 * the synchronous vector saved the kernel's stack pointer in TPIDR_EL0 on
 * every exception from the kernel, which was harmless while all of them were
 * fatal; `make test-user-copies` runs this test in such a kernel (the
 * default test kernel does not have the option, so there the test only
 * shows the plain path). */
static void test_el0_copy_fault_keeps_the_thread_pointer(void)
{
    char r[USER_ABI_REPORT_LEN];
    const struct uaccess_stats s0 = uaccess_stats_get();
    const bool reported = ua_run_el0("el0-tls", user_abi_tls_fault_main, NULL, r);
    const struct ua_delta d = ua_since(s0);
    uart_printf("[uaccess] EL0 thread pointer: report '%s', expected '%s', "
                "%lu faults fixed, SLOT_TRACE %s\n", r, USER_ABI_TLS_WANT,
                (unsigned long)d.fixed,
#if defined(CONFIG_SLOT_TRACE)
                "on"
#else
                "off"
#endif
                );
    TEST_ASSERT_TRUE_MESSAGE(reported, "the EL0 program never reported");
    TEST_ASSERT_EQUAL_STRING_MESSAGE(USER_ABI_TLS_WANT, r,
        "a recovered fault in the kernel changed the caller's TPIDR_EL0");
    TEST_ASSERT_TRUE_MESSAGE(d.fixed >= USER_ABI_TLS_FAULTS,
                             "the calls did not take their faults: it proves nothing");
}

/* ---- SYS_INFER with a model that works ---- */

/* y = MatMul(x, w), x and w one FP32 value each, w = 1.0: the output is the
 * input (the fixture of test_model_loader.c). */
static int ua_load_identity_model(void)
{
    static const uint8_t onnx[] = {
        0x3A, 0x4E,                                     /* graph */
        0x0A, 0x11, 0x0A, 0x01, 'x', 0x0A, 0x01, 'w',   /* node */
        0x12, 0x01, 'y', 0x22, 0x06, 'M', 'a', 't', 'M', 'u', 'l',
        0x2A, 0x0F, 0x08, 0x01, 0x08, 0x01, 0x10, 0x01, /* initializer w */
        0x22, 0x04, 0x00, 0x00, 0x80, 0x3F, 0x42, 0x01, 'w',
        0x5A, 0x13, 0x0A, 0x01, 'x', 0x12, 0x0E, 0x0A, 0x0C, 0x08, 0x01,
        0x12, 0x08, 0x0A, 0x02, 0x08, 0x01, 0x0A, 0x02, 0x08, 0x01,
        0x62, 0x13, 0x0A, 0x01, 'y', 0x12, 0x0E, 0x0A, 0x0C, 0x08, 0x01,
        0x12, 0x08, 0x0A, 0x02, 0x08, 0x01, 0x0A, 0x02, 0x08, 0x01,
    };
    return rust_model_load("ua_identity", onnx, sizeof(onnx));
}

/* Test: SYS_INFER's copy out. An EL0 program calls it with a model that
 * returns its input: the result arrives exact, the call returns the number
 * of floats made (1) and the rest of the caller's buffer is untouched. An
 * output that is in the window but not mapped, read-only, or that runs off
 * its page returns an error, by the fault fixup (three faults counted; the
 * last one reported at the first byte of the missing page, as a write). All
 * five calls ran the model and were counted, the three failed ones
 * included: the error comes from the copy out, after the inference, which
 * is what docs/api/syscalls.md says. The call after them works. A last call,
 * with good buffers and a model index the registry does not have, returns
 * -2, the engine's error (counted as the one error, and as no inference);
 * it is made from EL0 because the engine's lock sleeps (#1104). */
static void test_sys_infer_copies_its_output(void)
{
    char r[USER_ABI_REPORT_LEN];
    RustInferStats before = { 0 }, after = { 0 };
    const int idx = ua_load_identity_model();
    TEST_ASSERT_TRUE_MESSAGE(idx >= 0, "the identity model did not load");
    (void)rust_infer_stats(&before);
    const struct uaccess_stats s0 = uaccess_stats_get();
    const bool reported = ua_run_el0("el0-infer", user_abi_infer_main,
                                     (void *)(uintptr_t)(uint32_t)idx, r);
    const struct ua_delta d = ua_since(s0);
    (void)rust_infer_stats(&after);
    const int unloaded = rust_model_unload((uint32_t)idx);
    uart_printf("[uaccess] EL0 SYS_INFER: report '%s', expected '%s'; %lu faults fixed, "
                "last ESR 0x%lx FAR 0x%lx; %lu inferences, %lu errors\n", r,
                USER_ABI_INFER_WANT, (unsigned long)d.fixed, (unsigned long)d.esr,
                (unsigned long)d.far,
                (unsigned long)(after.total_inferences - before.total_inferences),
                (unsigned long)(after.errors - before.errors));
    TEST_ASSERT_TRUE_MESSAGE(reported, "the EL0 program never reported");
    TEST_ASSERT_EQUAL_STRING(USER_ABI_INFER_WANT, r);
    TEST_ASSERT_EQUAL_UINT64(USER_ABI_INFER_FAULTS, d.fixed);
    TEST_ASSERT_EQUAL_UINT64(0, d.refused);
    TEST_ASSERT_EQUAL_HEX32(ESR_EC_DABT_SAME, ESR_EC(d.esr));
    TEST_ASSERT_EQUAL_HEX32(FSC_TRANSLATION, ESR_FSC_CLASS(d.esr));
    TEST_ASSERT_TRUE(d.esr & ESR_WNR);
    UA_EQUAL_MSG(0, d.far & (PAGE_SIZE - 1), "the last fault was not at a page's first byte");
    UA_EQUAL_MSG(USER_ABI_INFER_CALLS, after.total_inferences - before.total_inferences,
                 "a call whose copy out faulted did not run the model first");
    /* The one error is the last call's: the index no model has. */
    TEST_ASSERT_EQUAL_UINT64(1, after.errors - before.errors);
    TEST_ASSERT_EQUAL_INT(0, unloaded);
}

/* Test: a caller killed inside SYS_INFER leaks nothing. The call holds two
 * kernel buffers while rust_infer() runs, and rust_infer() sleeps while
 * another task holds the engine lock; a task killed in that sleep never
 * returns to the handler. A kernel task holds the lock, an EL0 program
 * makes the call and blocks, the test sees the two buffers recorded in the
 * task and kills it (task_kill: stopped where it is, no deferral), and the
 * free page count returns to what it was before the program was made. */
extern void rust_test_engine_lock_hold(void);
extern void rust_test_engine_lock_release(void);
extern void user_infer_smoke_main(void *arg);

static volatile uint32_t ua_engine_locked, ua_engine_let_go, ua_engine_done;

static void ua_engine_holder(void *arg)
{
    (void)arg;
    rust_test_engine_lock_hold();
    __atomic_store_n(&ua_engine_locked, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&ua_engine_let_go, __ATOMIC_ACQUIRE)) {
        task_sleep_ms(1);
    }
    rust_test_engine_lock_release();
    __atomic_store_n(&ua_engine_done, 1, __ATOMIC_RELEASE);
}

/* The free page count once it has stayed the same for 100 ms (2 s at most).
 * The count is the whole allocator's: the stack of a task an earlier test
 * ended is freed when its CPU next reaps it, and a count read before that
 * is 64 pages low (seen once: 143464 before, 143533 after the kill). */
static size_t ua_settled_free_pages(void)
{
    size_t pages = pmm_get_free_pages();
    uint64_t since = timer_get_count();
    for (uint64_t start = since; ua_ms_since(since) < 100u && ua_ms_since(start) < 2000u;) {
        task_sleep_ms(1);
        const size_t now = pmm_get_free_pages();
        if (now != pages) {
            pages = now;
            since = timer_get_count();
        }
    }
    return pages;
}

static void test_sys_infer_killed_caller_leaks_nothing(void)
{
    ua_engine_locked = ua_engine_let_go = ua_engine_done = 0;
    struct task *holder = task_create("ua_engine", ua_engine_holder, NULL);
    TEST_ASSERT_NOT_NULL(holder);
    scheduler_add_task(holder);
    const bool locked = test_wait_u32_nonzero("ua_engine", &ua_engine_locked, TEST_WAIT_S(2));

    const size_t free_before = ua_settled_free_pages();
    struct task *u = locked ? task_create_user("ua-infer-kill", user_infer_smoke_main, NULL,
                                               TASK_PRIORITY_NORMAL) : NULL;
    bool held = false;
    uint32_t held_pages = 0;
    size_t free_blocked = 0;
    int kill = -100;
    if (u) {
        scheduler_add_task(u);
        /* Blocked in the lock's sleep with both buffers recorded. The state
         * is read for 3 ms at a time, not once per sleep: the caller's sleeps
         * and this task's end on the same timer tick, and on another CPU the
         * caller is then spinning for the lock at every read made right after
         * a sleep (jetson-nano-1: never seen blocked in 2 s). */
        for (uint64_t w = timer_get_count(); !held && ua_ms_since(w) < 2000u;) {
            for (uint64_t p = timer_get_count(); !held && ua_ms_since(p) < 3u;) {
                held = u->sys_buf[0] && u->sys_buf[1] && u->state == TASK_BLOCKED;
            }
            if (!held) {
                task_sleep_ms(1);
            }
        }
        held_pages = u->sys_buf_pages[0] + u->sys_buf_pages[1];
        free_blocked = pmm_get_free_pages();
        kill = task_kill(u, u->generation);
    }
    size_t free_after = 0;
    for (uint64_t w = timer_get_count(); ua_ms_since(w) < 2000u;) {
        free_after = pmm_get_free_pages();
        if (free_after == free_before) {
            break;
        }
        task_sleep_ms(1);
    }
    __atomic_store_n(&ua_engine_let_go, 1, __ATOMIC_RELEASE);
    const bool done = test_wait_u32_nonzero("ua_engine", &ua_engine_done, TEST_WAIT_S(2));

    uart_printf("[uaccess] SYS_INFER caller killed in the engine lock's wait: %u buffer "
                "pages held, free pages %lu before, %lu while blocked, %lu after the kill "
                "(task_kill %d)\n", held_pages, (unsigned long)free_before,
                (unsigned long)free_blocked, (unsigned long)free_after, kill);
    TEST_ASSERT_TRUE_MESSAGE(locked, "the holder never took the engine lock");
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_NOT_NULL(u);
    TEST_ASSERT_TRUE_MESSAGE(held, "the caller never blocked inside SYS_INFER with its buffers");
    TEST_ASSERT_EQUAL_UINT32(2, held_pages);
    TEST_ASSERT_TRUE(free_blocked + held_pages <= free_before);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill);
    UA_EQUAL_MSG(free_before, free_after,
                 "pages were not freed when a caller was killed inside SYS_INFER");
}

/* ---- The kernel's level-1 table ---- */

static volatile uint32_t ua_late_fills;
static volatile uint64_t ua_late_slot;

static void ua_on_late_fill(uint64_t l1_idx)
{
    ua_late_slot = l1_idx;
    ua_late_fills++;
}

/* Test: once a user table exists, the kernel's level-1 table is closed. A
 * fill of an empty slot reaches the panic (the hook stands in for it here)
 * and changes nothing; the slots the kernel fills on demand, the kbuf
 * window's, were all filled before, so asking for one of them is no fill;
 * a user table has exactly the kernel's slots; the kernel has nothing in the
 * user window. */
static void test_kernel_l1_is_closed_after_the_first_process(void)
{
    struct ua u;
    TEST_ASSERT_TRUE(ua_begin(&u));             /* at the latest, this is the first */
    TEST_ASSERT_TRUE(vmm_kernel_l1_closed());

    const uint64_t *kernel_l1 = (const uint64_t *)(uintptr_t)vmm_boot_l1_pa();
    const uint64_t *user_l1 = (const uint64_t *)(uintptr_t)u.t->user_l1_pa;
    uint32_t differ = 0, in_user_window = 0, kbuf_empty = 0;
    int64_t empty = -1;
    for (uint32_t i = 0; i < USER_L1_FIRST; i++) {
        differ += kernel_l1[i] != user_l1[i];
        if (kernel_l1[i] == 0) {
            empty = i;                          /* the highest empty kernel slot */
        }
    }
    for (uint32_t i = USER_L1_FIRST; i < USER_L1_LIMIT; i++) {
        in_user_window += kernel_l1[i] != 0;
    }
    for (uint64_t va = KBUF_VA_BASE; va < KBUF_VA_LIMIT; va += L1_BLOCK_SIZE) {
        kbuf_empty += kernel_l1[L1_INDEX(va)] == 0;
    }
    const uint32_t used = vmm_kernel_l1_slots_used();

    ua_late_fills = 0;
    ua_late_slot = UINT64_MAX;
    vmm_test_on_late_l1_fill = ua_on_late_fill;
    const int late = empty >= 0 ? vmm_ensure_kernel_l2_table((uint64_t)empty << 30) : -2;
    const uint32_t fills_after_late = ua_late_fills;
    const int kbuf_first = vmm_ensure_kernel_l2_table(KBUF_VA_BASE);
    const int kbuf_last = vmm_ensure_kernel_l2_table(KBUF_VA_LIMIT - L1_BLOCK_SIZE);
    const uint32_t fills_after_kbuf = ua_late_fills;
    vmm_test_on_late_l1_fill = NULL;
    const bool still_empty = empty >= 0 && kernel_l1[empty] == 0;
    const uint32_t used_after = vmm_kernel_l1_slots_used();
    ua_end(&u);

    UA_EQUAL_MSG(0, differ, "a user table lacks a kernel slot");
    UA_EQUAL_MSG(0, in_user_window,
                                     "the kernel maps something in the user window");
    UA_EQUAL_MSG(0, kbuf_empty, "a kbuf slot was not filled at boot");
    TEST_ASSERT_TRUE_MESSAGE(empty >= 0, "no empty kernel slot to try");
    UA_EQUAL_MSG(-1, late, "a level-1 slot was filled after the first process");
    UA_EQUAL_MSG(1, fills_after_late, "the late fill did not reach the panic");
    TEST_ASSERT_EQUAL_UINT64((uint64_t)empty, ua_late_slot);
    TEST_ASSERT_TRUE(still_empty);
    TEST_ASSERT_EQUAL_INT(0, kbuf_first);
    TEST_ASSERT_EQUAL_INT(0, kbuf_last);
    TEST_ASSERT_EQUAL_UINT32(1, fills_after_kbuf);
    TEST_ASSERT_EQUAL_UINT32(used, used_after);
#if defined(PLATFORM_QEMU_VIRT)
    /* The PCIe configuration window: at its alias, not at its own address. */
    TEST_ASSERT_TRUE(QEMU_ECAM_L1_SLOT < USER_L1_FIRST);
    TEST_ASSERT_TRUE(L1_INDEX(QEMU_ECAM_PA) >= USER_L1_FIRST);
    TEST_ASSERT_TRUE(vmm_is_mapped(QEMU_ECAM_KVA));
    TEST_ASSERT_FALSE(vmm_is_mapped(QEMU_ECAM_PA));
#endif
}

/* Not a test of the default suite: it ends in a panic. `make
 * test-user-copies` boots a test kernel with only this test named and checks
 * the console (scripts/test-l1-panic.sh): the line below, then the panic
 * with the same slot, and nothing of the test or the harness after it.
 * test_kernel_l1_is_closed_after_the_first_process puts a hook in the
 * panic's place, so by itself it would also pass if the panic were replaced
 * by an error return; here no hook is set. */
static void test_late_l1_fill_panics(void)
{
    struct ua u;
    TEST_ASSERT_TRUE(ua_begin(&u));
    TEST_ASSERT_TRUE(vmm_kernel_l1_closed());
    const uint64_t *kernel_l1 = (const uint64_t *)(uintptr_t)vmm_boot_l1_pa();
    int64_t empty = -1;
    for (uint32_t i = 0; i < USER_L1_FIRST; i++) {
        if (kernel_l1[i] == 0) {
            empty = i;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(empty >= 0, "no empty kernel slot to try");
    TEST_ASSERT_NULL(vmm_test_on_late_l1_fill);
    uart_printf("[uaccess] L1-PANIC-TEST: filling empty kernel slot %ld with no hook; "
                "the kernel must panic now\n", (long)empty);
    const int rc = vmm_ensure_kernel_l2_table((uint64_t)empty << 30);
    uart_printf("[uaccess] L1-PANIC-TEST: RETURNED %d, slot %s: there was no panic\n", rc,
                kernel_l1[empty] == 0 ? "still empty" : "FILLED");
    ua_end(&u);
    TEST_FAIL_MESSAGE("a late level-1 fill returned to its caller");
}

/* ---- Speculation set-up on every CPU ---- */

struct ua_cpu_seen {
    volatile uint32_t done;
    uint32_t ran_on;
    uint64_t pfr0, mmfr1, pfr1, midr, sctlr, pan;
    uint64_t spsr_task, spsr_allowed, spsr_init;    /* UA_NO_FAULT: none taken */
};
static struct ua_cpu_seen ua_seen[MAX_CPUS];
static struct task *ua_cpu_tasks[MAX_CPUS];

#define UA_NO_FAULT     (~0ULL)
#define UA_SPSR_SSBS    (1ULL << 12)

/* The PSTATE of the calling code, from the state saved by a fault it takes:
 * a copy from a user address that the kernel's own table does not map. No
 * other way reads PSTATE.SSBS on a core without MRS SSBS (the boards'). */
static uint64_t ua_live_pstate(void)
{
    const uint32_t cpu = cpu_id();
    uint8_t b = 0;

    __atomic_store_n(&uaccess_test_fault_spsr[cpu], UA_NO_FAULT, __ATOMIC_RELAXED);
    (void)copy_from_user(&b, (const void *)(uintptr_t)(USER_VA_BASE + 64u * PAGE_SIZE), 1);
    return __atomic_load_n(&uaccess_test_fault_spsr[cpu], __ATOMIC_RELAXED);
}

/* What the per-CPU task does: only look, or run the set-up again. */
static volatile bool ua_cpu_reinit;

static void ua_cpu_task(void *arg)
{
    struct ua_cpu_seen *s = &ua_seen[(uint32_t)(uintptr_t)arg];
    s->ran_on = cpu_id();

    if (!ua_cpu_reinit) {
        /* Look only: the state the CPU's boot left. Nothing here writes a
         * control register or calls the set-up, so a CPU whose boot skipped
         * it is seen as it is. (The fault that reads PSTATE returns to the
         * state it saved.) */
        s->spsr_task = ua_live_pstate();
        s->spsr_allowed = s->spsr_init = s->spsr_task;
    } else {
        /* Store bypass: as a firmware that allows it would leave the CPU,
         * then after the CPU's set-up has run again. Interrupts stay masked
         * in between: a task switched in here would inherit the allowed
         * state. */
        const irq_flags_t flags = irq_save();
        s->spsr_task = ua_live_pstate();
        cpu_security_test_allow_store_bypass();
        s->spsr_allowed = ua_live_pstate();
        cpu_security_init_this_cpu(s->ran_on);
        s->spsr_init = ua_live_pstate();
        irq_restore(flags);
    }

    __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(s->pfr0));
    __asm__ volatile("mrs %0, id_aa64mmfr1_el1" : "=r"(s->mmfr1));
    __asm__ volatile("mrs %0, id_aa64pfr1_el1" : "=r"(s->pfr1));
    __asm__ volatile("mrs %0, midr_el1" : "=r"(s->midr));
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(s->sctlr));
    __asm__ volatile("mrs %0, pan" : "=r"(s->pan));
    __atomic_store_n(&s->done, 1, __ATOMIC_RELEASE);
}

/* Runs ua_cpu_task on every CPU and waits for all of them. */
static bool ua_run_on_every_cpu(bool reinit)
{
    ua_cpu_reinit = reinit;
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        memset(&ua_seen[cpu], 0, sizeof(ua_seen[cpu]));
        struct task *t = task_create("ua_cpu", ua_cpu_task, (void *)(uintptr_t)cpu);
        ua_cpu_tasks[cpu] = t;
        if (!t) {
            continue;                           /* counted below as not run */
        }
        task_set_affinity(t, cpu);
        scheduler_add_task_to_cpu(t, cpu);
    }
    /* A task that did not run is taken off its queue before any assertion
     * can leave the test: left there it would block that CPU's later tests. */
    bool all_ran = true;
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        if (!ua_cpu_tasks[cpu]) {
            all_ran = false;
            continue;
        }
        (void)test_wait_u32_nonzero("ua_cpu", &ua_seen[cpu].done, TEST_WAIT_S(2));
        if (!ua_seen[cpu].done) {
            all_ran = false;
            scheduler_terminate_task(ua_cpu_tasks[cpu]);
            task_destroy(ua_cpu_tasks[cpu]);
        }
        ua_cpu_tasks[cpu] = NULL;
    }
    return all_ran;
}

/* Test: every CPU read its own CSV3 field at boot (the record equals what a
 * task pinned there reads now), runs kernel code with PAN set and SPAN
 * clear, and leaves speculative store bypass off in handlers (DSSBS clear)
 * and in tasks (PSTATE.SSBS is 0 in the task).
 * The records are copied before any per-CPU task runs, and the tasks only
 * read: the test calls no set-up, so it sees what the boot did on each CPU
 * and cannot repair a CPU whose boot left the set-up out.
 * On a board every core must report CSV3 other than 0; QEMU's CPU model is
 * reported only. The history loop's rounds are the core's. */
static void test_cpu_security_on_every_cpu(void)
{
    static struct cpu_security boot_rec[MAX_CPUS];
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        boot_rec[cpu] = cpu_security_get(cpu);
    }
    const uint32_t boot_rounds = spectre_bhb_rounds;
    TEST_ASSERT_TRUE_MESSAGE(ua_run_on_every_cpu(false), "a per-CPU task never ran");
    uint32_t rounds_max = 0;
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        const struct ua_cpu_seen *s = &ua_seen[cpu];
        const struct cpu_security rec = boot_rec[cpu];
        uart_printf("[uaccess] CPU %u: MIDR 0x%08lx CSV3=%u CSV2=%u PAN=%u SSBS=%u, "
                    "SCTLR.SPAN=%u SCTLR.DSSBS=%u PSTATE.PAN=%u, %u rounds\n",
                    cpu, (unsigned long)rec.midr, rec.csv3, rec.csv2, rec.pan, rec.ssbs,
                    (unsigned)((s->sctlr >> 23) & 1u), (unsigned)((s->sctlr >> 44) & 1u),
                    (unsigned)((s->pan >> 22) & 1u), rec.bhb_rounds);
        TEST_ASSERT_EQUAL_UINT32(cpu, s->ran_on);
        UA_EQUAL_MSG(1, rec.done, "a CPU did not read its CSV3");
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(s->pfr0 >> 60), rec.csv3);
        TEST_ASSERT_EQUAL_UINT8((uint8_t)((s->pfr0 >> 56) & 0xFu), rec.csv2);
        TEST_ASSERT_EQUAL_UINT8((uint8_t)((s->mmfr1 >> 20) & 0xFu), rec.pan);
        TEST_ASSERT_EQUAL_UINT8((uint8_t)((s->pfr1 >> 4) & 0xFu), rec.ssbs);
        TEST_ASSERT_EQUAL_HEX64(s->midr, rec.midr);
        TEST_ASSERT_TRUE_MESSAGE(rec.pan != 0, "the core has no PAN");
        UA_EQUAL_MSG(0, s->sctlr & SCTLR_SPAN,
                                         "SCTLR.SPAN is set: exceptions would not set PAN");
        TEST_ASSERT_TRUE_MESSAGE((s->pan & PSTATE_PAN) != 0, "PSTATE.PAN is clear in a task");
        UA_EQUAL_MSG(0, (s->sctlr >> 44) & 1u,
                                         "SCTLR.DSSBS is set: handlers would allow store bypass");
        uart_printf("[uaccess] CPU %u: PSTATE.SSBS in a task %u, PSTATE.PAN %u\n", cpu,
                    (unsigned)((s->spsr_task >> 12) & 1u),
                    (unsigned)((s->spsr_task >> 22) & 1u));
        TEST_ASSERT_TRUE_MESSAGE(s->spsr_task != UA_NO_FAULT,
                                 "the copy that reads PSTATE took no fault");
        if (rec.ssbs != 0) {
            UA_EQUAL_MSG(0, s->spsr_task & UA_SPSR_SSBS,
                         "a kernel task runs with speculative store bypass allowed");
        }
        TEST_ASSERT_TRUE_MESSAGE((s->spsr_task & PSTATE_PAN) != 0,
                                 "PSTATE.PAN is clear in the state a fault saved");
        const uint32_t part = (uint32_t)(s->midr >> 4) & 0xFFFu;
        const uint32_t want = part == 0xD0Bu ? BHB_ROUNDS_CORTEX_A76 :
                              part == 0xD42u ? BHB_ROUNDS_CORTEX_A78AE : BHB_ROUNDS_MAX;
        TEST_ASSERT_EQUAL_UINT32(want, rec.bhb_rounds);
        rounds_max = rec.bhb_rounds > rounds_max ? rec.bhb_rounds : rounds_max;
#if !defined(PLATFORM_QEMU_VIRT)
        TEST_ASSERT_TRUE_MESSAGE(rec.csv3 != 0, "a board core reports CSV3 = 0");
#endif
    }
    TEST_ASSERT_EQUAL_UINT32(rounds_max, boot_rounds);
    TEST_ASSERT_TRUE(cpu_security_user_allowed());
}

/* Test: the CPU's set-up clears PSTATE.SSBS when a firmware left it set.
 * On each CPU the test sets the bit first, as such a firmware would, checks
 * that it is set, runs the set-up again and checks that it is clear, with
 * PAN still set. (This one does call the set-up, so it says nothing about
 * what the boot did: test_cpu_security_on_every_cpu does.) */
static void test_cpu_setup_clears_store_bypass(void)
{
    TEST_ASSERT_TRUE_MESSAGE(ua_run_on_every_cpu(true), "a per-CPU task never ran");
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        const struct ua_cpu_seen *s = &ua_seen[cpu];
        const struct cpu_security rec = cpu_security_get(cpu);
        uart_printf("[uaccess] CPU %u: PSTATE.SSBS in a task %u, after a firmware "
                    "that allows bypass %u, after the CPU's set-up %u\n", cpu,
                    (unsigned)((s->spsr_task >> 12) & 1u),
                    (unsigned)((s->spsr_allowed >> 12) & 1u),
                    (unsigned)((s->spsr_init >> 12) & 1u));
        TEST_ASSERT_EQUAL_UINT32(cpu, s->ran_on);
        TEST_ASSERT_TRUE_MESSAGE(s->spsr_task != UA_NO_FAULT && s->spsr_allowed != UA_NO_FAULT &&
                                 s->spsr_init != UA_NO_FAULT,
                                 "the copy that reads PSTATE took no fault");
        if (rec.ssbs != 0) {
            TEST_ASSERT_TRUE_MESSAGE((s->spsr_allowed & UA_SPSR_SSBS) != 0,
                                     "the test could not set PSTATE.SSBS: it proves nothing");
            UA_EQUAL_MSG(0, s->spsr_init & UA_SPSR_SSBS,
                         "the CPU's set-up left speculative store bypass allowed");
        }
        TEST_ASSERT_TRUE_MESSAGE((s->spsr_init & PSTATE_PAN) != 0,
                                 "the CPU's set-up left PSTATE.PAN clear");
    }
}

extern const uint8_t user_hello_elf_start[];
extern const uint8_t user_hello_elf_end[];

/* Makes a user process each way (the built-in entry and a valid embedded
 * ELF) and frees them again. Bit 0: the first was made; bit 1: the second. */
static uint32_t ua_make_both(void)
{
    const size_t elf_len = (size_t)(user_hello_elf_end - user_hello_elf_start);
    struct task *made[2] = {
        task_create_user("ua-admit", (task_entry_t)user_smoke_main, NULL,
                         TASK_PRIORITY_NORMAL),
        task_create_user_elf("ua-admit-elf", user_hello_elf_start, elf_len,
                             TASK_PRIORITY_NORMAL),
    };
    uint32_t got = 0;
    for (uint32_t i = 0; i < 2; i++) {
        if (made[i]) {
            got |= 1u << i;
            made[i]->state = TASK_TERMINATED;
            task_destroy(made[i]);
        }
    }
    return got;
}

/* Test: with a core that reports CSV3 = 0, no user process is created, by
 * either way of creating one; without it both ways work, before and after.
 * No lab core reports 0, so the test gives the value to the rule: the bit of
 * cpu_security_test_csv3_zero replaces what the rule reads for that CPU, and
 * the rule itself (the per-CPU loop in cpu_security.c) decides. Each CPU in
 * turn is the one that reports it. On QEMU the boards' rule is switched on
 * for the test; QEMU's own rule, which only warns, is checked too. */
static void test_no_user_process_when_csv3_is_zero(void)
{
    cpu_security_test_strict = 1;
    const uint32_t before = ua_make_both();
    uint32_t wrongly_made = 0, wrongly_allowed = 0;
    for (uint32_t cpu = 0; cpu < cpu_count; cpu++) {
        cpu_security_test_csv3_zero = 1u << cpu;
        wrongly_allowed += cpu_security_user_allowed();
        wrongly_made += ua_make_both() != 0;
        cpu_security_test_csv3_zero = 0;
    }
    const uint32_t after = ua_make_both();
#if defined(PLATFORM_QEMU_VIRT)
    cpu_security_test_strict = 0;
    cpu_security_test_csv3_zero = 1u;
    const uint32_t qemu_rule = ua_make_both();
    cpu_security_test_csv3_zero = 0;
#endif
    cpu_security_test_strict = 0;

    UA_EQUAL_MSG(3, before, "a user process could not be made before the test");
    UA_EQUAL_MSG(0, wrongly_allowed, "the rule allowed user processes with CSV3 = 0");
    UA_EQUAL_MSG(0, wrongly_made, "a user process was created with CSV3 = 0");
    UA_EQUAL_MSG(3, after, "user processes stayed refused");
#if defined(PLATFORM_QEMU_VIRT)
    UA_EQUAL_MSG(3, qemu_rule, "QEMU's rule refused: it only warns");
#endif
}

/* Test: a CPU that reports late (#1692). While it has not reported, the rule
 * does not count it, so a user process may be allowed without it; from then
 * on such a CPU goes online only if it is fit. The last CPU plays it: the
 * rule is told that it has not reported and that its CSV3 reads 0.
 *   - nothing allowed yet: it may go online (and, online, refuses them);
 *   - a user process allowed while it was away: it may not go online;
 *   - a fit CPU that is as late may.
 * The decision is cpu_security_go_online()'s own; the test asks for it
 * without the CPU going offline or online. */
static void test_late_unfit_cpu_stays_offline(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    const uint32_t late = cpu_count - 1u;
    cpu_security_test_strict = 1;
    const bool was = cpu_security_test_set_admitted(false);

    cpu_security_test_csv3_zero = 1u << late;
    const bool early_may = cpu_security_test_would_go_online(late);
    const bool refused_while_online = !cpu_security_user_allowed();
    const uint32_t made_while_online = ua_make_both();

    cpu_security_test_not_yet_online = 1u << late;
    const bool allowed_without_it = cpu_security_user_allowed();   /* remembered */
    const uint32_t made_without_it = ua_make_both();
    const bool late_unfit_may = cpu_security_test_would_go_online(late);
    cpu_security_test_csv3_zero = 0;
    const bool late_fit_may = cpu_security_test_would_go_online(late);

    cpu_security_test_not_yet_online = 0;
    cpu_security_test_strict = 0;
    (void)cpu_security_test_set_admitted(was);

    TEST_ASSERT_TRUE_MESSAGE(early_may,
        "an unfit CPU was kept offline before any user process was allowed");
    TEST_ASSERT_TRUE_MESSAGE(refused_while_online,
        "user processes were allowed with an unfit CPU online");
    UA_EQUAL_MSG(0, made_while_online, "a user process was made with an unfit CPU online");
    TEST_ASSERT_TRUE(allowed_without_it);
    UA_EQUAL_MSG(3, made_without_it, "no user process without the late CPU");
    TEST_ASSERT_FALSE_MESSAGE(late_unfit_may,
        "an unfit CPU that reports late would go online and run user tasks");
    TEST_ASSERT_TRUE_MESSAGE(late_fit_may, "a fit CPU that reports late was kept offline");
}

/* Test: when vmm_kernel_l1_prepare() fails (a level-2 table that could not
 * be allocated, which the test switch stands in for), no user table is made,
 * so the incomplete kernel table is never closed, and neither way of making
 * a user process works; after a prepare step that succeeds both do. */
static void test_no_user_table_after_a_failed_l1_prepare(void)
{
    uint64_t pa = 0;
    vmm_test_l1_prepare_fail = true;
    const int failed = vmm_kernel_l1_prepare();
    vmm_test_l1_prepare_fail = false;
    const size_t free_before = pmm_get_free_pages();
    const int table = vmm_create_user_l1(&pa);
    const uint32_t made = ua_make_both();
    const size_t free_after = pmm_get_free_pages();
    const int again = vmm_kernel_l1_prepare();
    const uint32_t made_after = ua_make_both();

    UA_EQUAL_MSG(-1, failed, "the prepare step did not report its failure");
    UA_EQUAL_MSG(-1, table, "a user table was made from an incomplete kernel table");
    UA_EQUAL_MSG(0, pa, "the refused call returned a table");
    UA_EQUAL_MSG(0, made, "a user process was made after a failed prepare step");
    TEST_ASSERT_EQUAL_UINT64(free_before, free_after);      /* the refusals leak nothing */
    UA_EQUAL_MSG(0, again, "the prepare step failed without the switch");
    UA_EQUAL_MSG(3, made_after, "user processes stayed refused");
}

/* Test: each of the four vectors for exceptions from EL0 clears the branch
 * history before it calls anything: Linux's loop (b .+4; subs; b.ne; dsb
 * nsh; isb) is there, counting a register loaded from spectre_bhb_rounds,
 * before the first BL. The entries are followed from the vector table, so
 * this is the code an exception from EL0 runs. */
extern char exception_vectors[];

static void test_el0_vectors_clear_the_branch_history(void)
{
    static const char *const name[4] = { "sync", "irq", "fiq", "serror" };
    for (uint32_t v = 0; v < 4; v++) {
        const uint32_t *slot =
            (const uint32_t *)((uintptr_t)exception_vectors + 0x400u + 0x80u * v);
        TEST_ASSERT_EQUAL_HEX32(0x14000000u, slot[0] & 0xFC000000u);    /* b <entry> */
        const int32_t imm26 = (int32_t)(slot[0] << 6) >> 6;
        const uint32_t *code = (const uint32_t *)((uintptr_t)slot + ((int64_t)imm26 << 2));
        bool found = false;
        bool counted = false;
        for (uint32_t i = 0; i + 4 < 200 && !found; i++) {
            if ((code[i] & 0xFC000000u) == 0x94000000u) {
                break;                                                  /* bl: too late */
            }
            const uint32_t reg = code[i + 1] & 0x1Fu;
            found = code[i] == 0x14000001u &&                           /* b .+4 */
                    code[i + 1] == (0xF1000400u | reg << 5 | reg) &&    /* subs xN, xN, #1 */
                    code[i + 2] == 0x54FFFFC1u &&                       /* b.ne to the b */
                    code[i + 3] == 0xD503379Fu &&                       /* dsb nsh */
                    code[i + 4] == 0xD5033FDFu;                         /* isb */
            if (found && i >= 2) {
                /* The loop counts the register the two instructions before it
                 * load from spectre_bhb_rounds: adrp xN, <page>; ldr wN, [xN,
                 * #<offset>], with the address worked out as the CPU does. A
                 * constant or another variable in its place is not the count
                 * the CPU's set-up chose. */
                const uint32_t adrp = code[i - 2];
                const uint32_t ldr = code[i - 1];
                const uint64_t immhi = (adrp >> 5) & 0x7FFFFu;
                const uint64_t immlo = (adrp >> 29) & 0x3u;
                const int64_t pages = (int64_t)(((immhi << 2) | immlo) << 43) >> 43;
                const uintptr_t loaded =
                    (((uintptr_t)&code[i - 2] & ~(uintptr_t)0xFFFu) +
                     (uintptr_t)(pages * 4096)) + ((ldr >> 10) & 0xFFFu) * 4u;
                counted = (adrp & 0x9F00001Fu) == (0x90000000u | reg) &&
                          (ldr & 0xFFC003FFu) == (0xB9400000u | reg << 5 | reg) &&
                          loaded == (uintptr_t)&spectre_bhb_rounds;
            }
        }
        if (!found) {
            uart_printf("[uaccess] no history loop in the EL0 %s vector\n", name[v]);
        } else if (!counted) {
            uart_printf("[uaccess] the history loop of the EL0 %s vector does not count "
                        "spectre_bhb_rounds\n", name[v]);
        }
        TEST_ASSERT_TRUE_MESSAGE(found, "an EL0 vector does not clear the branch history");
        TEST_ASSERT_TRUE_MESSAGE(counted, "the history loop's count is not loaded from "
                                          "spectre_bhb_rounds");
    }
    TEST_ASSERT_TRUE(spectre_bhb_rounds == BHB_ROUNDS_CORTEX_A76 ||
                     spectre_bhb_rounds == BHB_ROUNDS_CORTEX_A78AE);
}

int test_suite_uaccess(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_nospec_index_mask);
    RUN_TEST(test_user_range_ok_bounds);
    RUN_TEST(test_copy_user_copies_every_length);
    RUN_TEST(test_copy_user_refuses_ranges_outside_the_window);
    RUN_TEST(test_copy_user_fault_returns_an_error);
    RUN_TEST(test_strncpy_from_user);
    RUN_TEST(test_syscalls_refuse_bad_pointers);
    RUN_TEST(test_sys_recv_keeps_the_message_when_the_copy_faults);
    RUN_TEST(test_direct_user_read_faults_under_pan);
    RUN_TEST(test_el0_bad_pointers_return_errors);
    RUN_TEST(test_el0_copy_fault_keeps_the_thread_pointer);
    RUN_TEST(test_sys_infer_copies_its_output);
    RUN_TEST(test_sys_infer_killed_caller_leaks_nothing);
    RUN_TEST(test_kernel_l1_is_closed_after_the_first_process);
    RUN_TEST(test_cpu_security_on_every_cpu);
    RUN_TEST(test_cpu_setup_clears_store_bypass);
    RUN_TEST(test_no_user_process_when_csv3_is_zero);
    RUN_TEST(test_late_unfit_cpu_stays_offline);
    RUN_TEST(test_no_user_table_after_a_failed_l1_prepare);
    RUN_TEST(test_el0_vectors_clear_the_branch_history);
    /* Only when named: it ends in a panic (`make test-user-copies`). */
    if (test_filter_active() &&
        test_filter_index_of(&g_test_filter, "test_late_l1_fill_panics") >= 0) {
        RUN_TEST(test_late_l1_fill_panics);
    }
    return UNITY_END();
}

#endif /* ENABLE_BOOT_TESTS */
