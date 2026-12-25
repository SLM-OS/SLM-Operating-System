/*
 * bench_user.c - Kernel side of `ubench` (USER_BENCH=ON, ARM64, #1673): the
 * bench system calls, the runs and the shell command. What is measured and
 * why is in bench_user.h; the EL0 programs are in user_bench.c and the tests
 * in kernel/tests/test_bench_user.c.
 *
 * One run at a time. A run owns one or two EL0 tasks pinned to their CPUs at
 * TASK_PRIORITY_HIGH; the handlers answer those tasks only (ub_caller()).
 * scripts/check-ubench-code.py checks the hardening steps in every image built
 * with USER_BENCH=ON: a step lost in an edit would make the figures too good.
 *
 * User memory: a range must lie in the user window, and the hardened calls
 * then use LDTR/STTR, which are checked with EL0's permissions. There is no
 * fault fixup yet (ADR 0019 stage 1 adds it), so an address inside the window
 * that is not mapped still faults in the kernel and stops the CPU. Only the
 * programs compiled into the image can reach these handlers.
 */

#include "bench_user.h"
#include "debug.h"
#include "ipc.h"
#include "kill_defer.h"
#include "sched.h"
#include "shell.h"
#include "shell_internal.h"
#include "slm_ffi.h"        /* slm_time_ticks_to_ns */
#include "smp.h"
#include "string.h"
#include "syscall.h"
#include "task.h"
#include "timer.h"
#include "trap.h"
#include "vmm.h"
#include <stddef.h>

_Static_assert(SYS_UB_BASE > SYS_MAX, "bench numbers must not reach the real ones");

/* ---- State of the active run ---- */

enum ub_type { UB_T_NONE, UB_T_STREAM, UB_T_CHANNEL };

#define UB_R_READ   1u
#define UB_R_WRITE  2u
#define UB_R_CALL   4u
#define UB_R_RECV   8u

struct ub_handle {
    uint8_t type;
    uint8_t rights;
    uint32_t gen;
    void   *obj;
};

/* What one queue slot carries: the sender's identity, stamped by the kernel
 * as ADR 0019's channels will, and the payload. */
struct ub_msg {
    uint32_t len;                   /* bytes, or UB_LEN_STOP */
    uint32_t sender;                /* task id */
    uint64_t data[UB_MSG_WORDS];
};
#define UB_MSG_HEADER   ((uint32_t)offsetof(struct ub_msg, data))
#define UB_LEN_STOP     UINT32_MAX

struct ub_channel {
    struct msg_queue *req;
    struct msg_queue *rep;
    uint32_t max;                   /* payload bytes */
};

struct ub_proc {
    volatile uint32_t task_id;      /* 0: no task */
    uint32_t cpu;                   /* where the result says it runs */
    uint32_t wrong_cpu;             /* its calls seen on another one */
    enum bench_user_ssb ssb_kernel, ssb_el0;
    struct ub_handle handles[UB_HANDLES];
    struct msg_queue *peer_waits_on;    /* where this task's end is announced */
    volatile uint32_t done;
    int64_t  status;
    uint64_t count;
    uint32_t switches;              /* task->switches at the end */
};

#define UB_STAMPS   (UB_WARMUP_TRIPS + BENCH_MAX_SAMPLES + 1u)
#define UB_GRACE_MS     200u        /* for tasks told to stop, before task_kill */
#define UB_REAP_MS      3000u       /* task_destroy waits 2 s for the CPU */

static struct {
    volatile uint32_t active;
    volatile uint32_t stop;
    bool     stuck;                 /* a task could not be ended: never reused */
    struct ub_proc proc[2];         /* client (or only task), server */
    struct ub_channel chan;
    /* System-call runs. */
    uint64_t calls;
    uint64_t t0;
    uint32_t n_empty;
    uint32_t n_batches;
    uint64_t empty[UB_EMPTY_BATCHES];
    /* IPC runs. */
    uint32_t requests;
    uint32_t received;
    uint64_t stamps[UB_STAMPS];     /* counter at each `call` entry */
    /* Batch or round-trip times: counter periods, then ns. */
    uint64_t samples[BENCH_MAX_SAMPLES];
#if defined(ENABLE_BOOT_TESTS)
    struct bench_user_probe *probes;
    uint32_t n_probes;
    uint32_t next_probe;
    uint32_t made[2][SYS_UB_LIMIT + 1u];    /* each task's calls of each number */
    uint32_t cpus_seen[2];
    uint32_t switches_seen[2];
    uint32_t calls_so_far;                  /* of both, except SYS_UB_MARK */
    uint32_t n_marks;                       /* time stamps in `marks` */
    struct bench_user_stamp marks[UB_STAMPS];
    struct bench_user_work work;
#endif
} ub;

/* Counts a hardening step where it is done. Boot tests only: in the images
 * that are measured it is no code at all. */
#if defined(ENABLE_BOOT_TESTS)
#define UB_COUNT(what, n) \
    ((void)__atomic_fetch_add(&ub.work.what, (uint64_t)(n), __ATOMIC_RELAXED))
#else
#define UB_COUNT(what, n)   ((void)0)
#endif

/* Rounds of the history loop. Never 0, which the loop would count down from
 * 2^64: any task can make a hardened call, also before the first run, and the
 * loop comes before the caller is checked. ub_acquire() sets the core's own
 * number, 24 or 32. */
#define UB_BHB_ROUNDS_MAX   32u
static uint32_t ub_bhb_rounds = UB_BHB_ROUNDS_MAX;

#if defined(ENABLE_BOOT_TESTS)
volatile uint32_t bench_user_test_faults;
volatile uint32_t bench_user_test_killed;
static uint32_t ub_runs_started;
#define UB_FAULT_AT     5u          /* the request or reply that is changed */

uint32_t bench_user_history_rounds(void)
{
    return ub_bhb_rounds;
}

uint32_t bench_user_runs_started(void)
{
    return ub_runs_started;
}

void (*bench_user_test_run_done)(void);
void (*bench_user_test_on_verdict)(uint64_t total_ns, uint64_t n);
uint32_t bench_user_test_default;

void bench_user_saw(uint64_t sysno)
{
    const struct task *t = task_current();
    for (uint32_t who = 0; t && t->id != 0 && who < 2; who++) {
        if (ub.proc[who].task_id == t->id) {
            const uint64_t nr = sysno < SYS_UB_LIMIT ? sysno : SYS_UB_LIMIT;
            (void)__atomic_fetch_add(&ub.made[who][nr], 1, __ATOMIC_RELAXED);
            (void)__atomic_fetch_or(&ub.cpus_seen[who], 1u << cpu_id(), __ATOMIC_RELAXED);
            ub.switches_seen[who] = (uint32_t)t->switches;
            if (sysno != SYS_UB_MARK) {
                (void)__atomic_fetch_add(&ub.calls_so_far, 1, __ATOMIC_RELAXED);
            }
            return;
        }
    }
}

uint32_t bench_user_calls_made(uint32_t who, uint32_t sysno)
{
    return __atomic_load_n(&ub.made[who][sysno], __ATOMIC_ACQUIRE);
}

uint32_t bench_user_cpus_seen(uint32_t who)
{
    return __atomic_load_n(&ub.cpus_seen[who], __ATOMIC_ACQUIRE);
}

uint32_t bench_user_switches_seen(uint32_t who)
{
    return ub.switches_seen[who];
}

const struct bench_user_stamp *bench_user_stamps(uint32_t *n)
{
    *n = ub.n_marks;
    return ub.marks;
}

/* The counter that CNTFRQ_EL0 gives the rate of, read without the timer driver
 * and not earlier or later than the code around it says. */
static uint64_t ub_count_in_order(void)
{
    uint64_t now;
    __asm__ volatile("isb\n mrs %0, cntpct_el0\n isb" : "=r"(now) : : "memory");
    return now;
}

/* Only one task of a run takes time stamps. */
static void ub_note_stamp(uint32_t what, uint64_t before, uint64_t taken)
{
    if (ub.n_marks < UB_STAMPS) {
        ub.marks[ub.n_marks++] = (struct bench_user_stamp){
            .before = before, .taken = taken, .after = ub_count_in_order(),
            .what = what,
            .calls = __atomic_load_n(&ub.calls_so_far, __ATOMIC_RELAXED),
        };
    }
}

struct bench_user_work bench_user_work_done(void)
{
    return ub.work;
}

bool bench_user_active(void)
{
    return __atomic_load_n(&ub.active, __ATOMIC_ACQUIRE) != 0;
}
#endif

/* ---- The steps stage 1 adds to a call ---- */

/* Linux's __mitigate_spectre_bhb_loop, with the barrier it uses on cores
 * without SB (arch/arm64/include/asm/assembler.h). */
static inline __attribute__((always_inline)) void ub_clear_branch_history(void)
{
    uint64_t n = ub_bhb_rounds;
#if defined(ENABLE_BOOT_TESTS)
    const uint64_t start = n;
#endif
    __asm__ volatile(
        "1: b    . + 4\n"
        "   subs %0, %0, #1\n"
        "   b.ne 1b\n"
        "   dsb  nsh\n"
        "   isb\n"
        : "+r"(n) : : "cc", "memory");
    /* Each round took 1 off n (check-ubench-code.py checks the step), so this
     * is what ran, not what was asked for. The loop itself stays as measured. */
#if defined(ENABLE_BOOT_TESTS)
    UB_COUNT(rounds, start - n);
#endif
}

/* Rounds per core, from Linux's spectre_bhb_loop_affected()
 * (arch/arm64/kernel/proton-pack.c). Another core gets the larger value of
 * the two board cores; `ubench` prints the number. */
static uint32_t ub_bhb_rounds_for_this_cpu(void)
{
    uint64_t midr;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    const uint32_t implementer = (uint32_t)(midr >> 24) & 0xFFu;
    const uint32_t part = (uint32_t)(midr >> 4) & 0xFFFu;
    const bool cortex_a76 = implementer == 0x41u && part == 0xD0Bu;
    return cortex_a76 ? 24u : UB_BHB_ROUNDS_MAX;    /* Cortex-A78AE (0xD42): 32 */
}

/*
 * PSTATE.SSBS in a handler on this CPU and at EL0 below it (f->spsr).
 * ID_AA64PFR1_EL1.SSBS (bits 7:4) says whether the bit exists (1) and whether
 * MRS can read it (2). Both board cores report 1; the handler's value is then
 * SCTLR_ELx.DSSBS, which every exception entry copies into it. SCTLR_EL1
 * names SCTLR_EL2 on the boards (E2H), as the kernel's level needs.
 */
static void ub_note_ssb(struct ub_proc *p, const struct trap_frame *f)
{
    uint64_t pfr1;
    uint64_t v;
    __asm__ volatile("mrs %0, id_aa64pfr1_el1" : "=r"(pfr1));
    const uint32_t ssbs = (uint32_t)(pfr1 >> 4) & 0xFu;
    if (ssbs == 0) {
        p->ssb_kernel = p->ssb_el0 = BENCH_USER_SSB_UNKNOWN;
        return;
    }
    if (ssbs == 1) {
        __asm__ volatile("mrs %0, sctlr_el1" : "=r"(v));
        v >>= 44;                                               /* DSSBS */
    } else {
        __asm__ volatile("mrs %0, s3_3_c4_c2_6" : "=r"(v));     /* SSBS */
        v >>= 12;
    }
    p->ssb_kernel = (v & 1u) ? BENCH_USER_SSB_ALLOWED : BENCH_USER_SSB_OFF;
    p->ssb_el0 = ((f->spsr >> 12) & 1u) ? BENCH_USER_SSB_ALLOWED : BENCH_USER_SSB_OFF;
}

/* All ones if i < n, else 0, also under speculation (Linux's
 * array_index_mask_nospec). HINT #20 is CSDB. */
static inline uint64_t ub_index_mask(uint64_t i, uint64_t n)
{
    uint64_t mask;
    __asm__ volatile(
        "cmp  %1, %2\n"
        "sbc  %0, xzr, xzr\n"
        "hint #20\n"
        : "=r"(mask) : "r"(i), "r"(n) : "cc");
    return mask;
}

static inline __attribute__((always_inline))
int64_t ub_handle_get(struct ub_proc *p, uint64_t h, uint8_t type,
                      uint8_t right, void **obj)
{
    const uint64_t i = UB_HANDLE_INDEX(h);
    if (i >= UB_HANDLES) {
        return UB_E_HANDLE;
    }
    const struct ub_handle *e = &p->handles[i & ub_index_mask(i, UB_HANDLES)];
    if (e->type == UB_T_NONE) {
        return UB_E_HANDLE;
    }
    if (e->gen != (uint32_t)(h >> 32)) {
        return UB_E_STALE;
    }
    if (e->type != type) {
        return UB_E_TYPE;
    }
    if ((e->rights & right) == 0) {
        return UB_E_RIGHT;
    }
    *obj = e->obj;
    UB_COUNT(lookups, 1);
    return 0;
}

static inline bool ub_user_range_ok(uint64_t va, uint64_t len)
{
    return len <= USER_VA_LIMIT - USER_VA_BASE && va >= USER_VA_BASE &&
           va <= USER_VA_LIMIT - len;
}

static inline bool ub_len_ok(uint64_t len, uint32_t max)
{
    return len != 0 && len <= max && (len & 7u) == 0;
}

/* len is a multiple of 8 and fits the kernel buffer (ub_len_ok). */
static inline __attribute__((always_inline))
int64_t ub_copy_in(uint64_t *dst, uint64_t va, uint64_t len, bool hardened)
{
    if (!ub_user_range_ok(va, len)) {
        return UB_E_PTR;
    }
    if (!hardened) {
        const uint64_t *src = (const uint64_t *)(uintptr_t)va;
        for (uint64_t w = 0; w < len / 8u; w++) {
            dst[w] = src[w];
            UB_COUNT(plain_in, 8);
        }
        return 0;
    }
    for (; len >= 32u; len -= 32u, va += 32u, dst += 4) {
        UB_COUNT(ldtr_in, 32);
        __asm__ volatile(
            "ldtr %0, [%4]\n"
            "ldtr %1, [%4, #8]\n"
            "ldtr %2, [%4, #16]\n"
            "ldtr %3, [%4, #24]\n"
            : "=&r"(dst[0]), "=&r"(dst[1]), "=&r"(dst[2]), "=&r"(dst[3])
            : "r"(va) : "memory");
    }
    for (; len != 0; len -= 8u, va += 8u, dst++) {
        UB_COUNT(ldtr_in, 8);
        __asm__ volatile("ldtr %0, [%1]" : "=r"(*dst) : "r"(va) : "memory");
    }
    return 0;
}

static inline __attribute__((always_inline))
int64_t ub_copy_out(uint64_t va, const uint64_t *src, uint64_t len, bool hardened)
{
    if (!ub_user_range_ok(va, len)) {
        return UB_E_PTR;
    }
    if (!hardened) {
        uint64_t *dst = (uint64_t *)(uintptr_t)va;
        for (uint64_t w = 0; w < len / 8u; w++) {
            dst[w] = src[w];
            UB_COUNT(plain_out, 8);
        }
        return 0;
    }
    for (; len >= 32u; len -= 32u, va += 32u, src += 4) {
        UB_COUNT(sttr_out, 32);
        __asm__ volatile(
            "sttr %0, [%4]\n"
            "sttr %1, [%4, #8]\n"
            "sttr %2, [%4, #16]\n"
            "sttr %3, [%4, #24]\n"
            : : "r"(src[0]), "r"(src[1]), "r"(src[2]), "r"(src[3]), "r"(va)
            : "memory");
    }
    for (; len != 0; len -= 8u, va += 8u, src++) {
        UB_COUNT(sttr_out, 8);
        __asm__ volatile("sttr %0, [%1]" : : "r"(*src), "r"(va) : "memory");
    }
    return 0;
}

/* ---- System calls ---- */

/* The run's record of the calling task, or NULL if it is no bench task. Also
 * notes a call made on another CPU than the run states. */
static inline struct ub_proc *ub_caller(void)
{
    const struct task *t = task_current();
    if (t && t->id != 0) {
        for (uint32_t i = 0; i < 2; i++) {
            if (ub.proc[i].task_id == t->id) {
                if (cpu_id() != ub.proc[i].cpu) {
                    ub.proc[i].wrong_cpu++;
                }
                return &ub.proc[i];
            }
        }
    }
    return NULL;
}

static void ub_post_stop(struct msg_queue *q)
{
    if (q) {
        const struct ub_msg m = { .len = UB_LEN_STOP };
        (void)msg_send(q, &m, MSG_NO_WAIT);
    }
}

/* The counted return of a null call is today's path: no caller check, which
 * today's SYS_YIELD does not have either. It touches the counter only. */
static int64_t ub_sys_null(struct trap_frame *f)
{
    (void)f;
    ub.calls++;
    return 0;
}

static int64_t ub_sys_mark(struct trap_frame *f)
{
#if defined(ENABLE_BOOT_TESTS)
    const uint64_t before = ub_count_in_order();
#endif
    const uint64_t now = timer_get_count();
    if (!ub_caller()) {
        return UB_E_CALLER;
    }
    if (ub.stop) {
        return UB_E_STOP;
    }
#if defined(ENABLE_BOOT_TESTS)
    ub_note_stamp((uint32_t)f->x0, before, now);
#endif
    if (f->x0 == UB_MARK_BEGIN) {
        ub.t0 = now;
    } else if (f->x0 == UB_MARK_END_EMPTY) {
        if (ub.n_empty < UB_EMPTY_BATCHES) {
            ub.empty[ub.n_empty++] = now - ub.t0;
        }
    } else if (ub.n_batches < BENCH_MAX_SAMPLES) {
        ub.samples[ub.n_batches++] = now - ub.t0;
    }
    return 0;
}

/* Records how the calling bench task ended and ends it. task_exit() prints its
 * usual console line, after the last time stamp. */
static int64_t ub_sys_done(struct trap_frame *f)
{
    struct ub_proc *p = ub_caller();
    if (!p) {
        return UB_E_CALLER;
    }
    p->status = (int64_t)f->x0;
    p->count = f->x1;
    p->switches = (uint32_t)task_current()->switches;
    ub_note_ssb(p, f);
    ub_post_stop(p->peer_waits_on);
    __atomic_store_n(&p->done, 1, __ATOMIC_RELEASE);
    task_exit();
    return 0;
}

static int64_t ub_sys_planned(struct trap_frame *f)
{
    struct ub_proc *p = ub_caller();
    if (!p) {
        return UB_E_CALLER;
    }
    void *obj;
    uint64_t buf[UB_MSG_WORDS];
#if defined(ENABLE_BOOT_TESTS)
    memset(buf, 0, sizeof(buf));    /* no words of the call before this one */
#endif
    const uint64_t len = f->x2;
    int64_t rc = ub_handle_get(p, f->x0, UB_T_STREAM, UB_R_WRITE, &obj);
    if (rc != 0) {
        return rc;
    }
    if (!ub_len_ok(len, UB_MSG_MAX)) {
        return UB_E_SIZE;
    }
    rc = ub_copy_in(buf, f->x1, len, true);
    if (rc != 0) {
        return rc;
    }
    ub.calls++;
#if defined(ENABLE_BOOT_TESTS)
    for (uint64_t w = 0; w < len / 8u; w++) {
        UB_COUNT(planned_right, buf[w] == UB_PATTERN(UB_SYSCALL_I, w));
    }
    if ((bench_user_test_faults & BENCH_USER_T_BAD_REQUEST) && ub.calls == UB_FAULT_AT) {
        buf[0] ^= 1u;
    }
#endif
    /* Shows the EL0 side that its first and last word arrived; test kernels
     * check the others above. */
    return (int64_t)((buf[0] ^ buf[len / 8u - 1u]) & (uint64_t)INT64_MAX);
}

static inline __attribute__((always_inline))
int64_t ub_call(struct trap_frame *f, bool hardened)
{
#if defined(ENABLE_BOOT_TESTS)
    const uint64_t before = ub_count_in_order();
#endif
    const uint64_t now = timer_get_count();
    struct ub_proc *p = ub_caller();
    if (!p) {
        return UB_E_CALLER;
    }
    void *obj = &ub.chan;
    if (hardened) {
        int64_t rc = ub_handle_get(p, f->x0, UB_T_CHANNEL, UB_R_CALL, &obj);
        if (rc != 0) {
            return rc;
        }
    }
    struct ub_channel *ch = obj;
    const uint64_t len = f->x2;
    const uint64_t cap = f->x4;
    if (!ub_len_ok(len, ch->max)) {
        return UB_E_SIZE;
    }
    if (!ub_user_range_ok(f->x3, cap)) {
        return UB_E_PTR;            /* before the request is sent */
    }
    struct ub_msg m;
    int64_t rc = ub_copy_in(m.data, f->x1, len, hardened);
    if (rc != 0) {
        return rc;
    }
    m.len = (uint32_t)len;
    m.sender = p->task_id;

    const uint32_t i = ub.requests;
    if (i < UB_STAMPS) {
        ub.stamps[i] = now;
    }
    ub.requests = i + 1u;
#if defined(ENABLE_BOOT_TESTS)
    ub_note_stamp((uint32_t)f->x8, before, now);
    if ((bench_user_test_faults & BENCH_USER_T_BAD_REQUEST) && i == UB_FAULT_AT) {
        m.data[len / 8u - 1u] ^= 1u;
    }
#endif
    if (msg_send(ch->req, &m, MSG_WAIT_FOREVER) != IPC_OK ||
        msg_recv(ch->rep, &m, MSG_WAIT_FOREVER) != IPC_OK) {
        return UB_E_IPC;
    }
    if (m.len == UB_LEN_STOP) {
        return UB_E_STOP;
    }
    if (m.len > cap) {
        return UB_E_SIZE;
    }
    rc = ub_copy_out(f->x3, m.data, m.len, hardened);
    return rc != 0 ? rc : (int64_t)m.len;
}

/* Finds the server's channel. The plain call has no handle to look up. */
static inline __attribute__((always_inline))
int64_t ub_server_channel(struct ub_proc *p, uint64_t h, bool hardened,
                          struct ub_channel **ch)
{
    void *obj = &ub.chan;
    int64_t rc = hardened ? ub_handle_get(p, h, UB_T_CHANNEL, UB_R_RECV, &obj) : 0;
    *ch = obj;
    return rc;
}

/* Copies a reply of len bytes in and sends it. `m` is scratch space. */
static inline __attribute__((always_inline))
int64_t ub_send_reply(const struct ub_proc *p, struct ub_channel *ch,
                      struct ub_msg *m, uint64_t va, uint64_t len, bool hardened)
{
    int64_t rc = ub_copy_in(m->data, va, len, hardened);
    if (rc != 0) {
        return rc;
    }
    m->len = (uint32_t)len;
    m->sender = p->task_id;
#if defined(ENABLE_BOOT_TESTS)
    if ((bench_user_test_faults & BENCH_USER_T_BAD_REPLY) &&
        ub.received == UB_FAULT_AT) {
        m->data[len / 8u - 1u] ^= 1u;
    }
    if (bench_user_test_faults & BENCH_USER_T_DROP_REPLY) {
        return 0;
    }
#endif
    return msg_send(ch->rep, m, MSG_WAIT_FOREVER) == IPC_OK ? 0 : UB_E_IPC;
}

/* Waits for a request and copies it out: its length, or an error. */
static inline __attribute__((always_inline))
int64_t ub_take_request(struct ub_channel *ch, struct ub_msg *m, uint64_t va,
                        uint64_t cap, bool hardened)
{
    if (msg_recv(ch->req, m, MSG_WAIT_FOREVER) != IPC_OK) {
        return UB_E_IPC;
    }
    if (m->len == UB_LEN_STOP) {
        return UB_E_STOP;
    }
    if (m->len > cap) {
        return UB_E_SIZE;
    }
    ub.received++;
    int64_t rc = ub_copy_out(va, m->data, m->len, hardened);
    return rc != 0 ? rc : (int64_t)m->len;
}

static inline __attribute__((always_inline))
int64_t ub_reply_wait(struct trap_frame *f, bool hardened)
{
    struct ub_proc *p = ub_caller();
    if (!p) {
        return UB_E_CALLER;
    }
    struct ub_channel *ch;
    int64_t rc = ub_server_channel(p, f->x0, hardened, &ch);
    if (rc != 0) {
        return rc;
    }
    const uint64_t len = f->x2;     /* 0: nothing to reply to yet */
    if (len != 0 && !ub_len_ok(len, ch->max)) {
        return UB_E_SIZE;
    }
    if (!ub_user_range_ok(f->x3, f->x4)) {
        return UB_E_PTR;            /* before the reply is sent */
    }
    struct ub_msg m;
    if (len != 0) {
        rc = ub_send_reply(p, ch, &m, f->x1, len, hardened);
        if (rc != 0) {
            return rc;
        }
    }
    return ub_take_request(ch, &m, f->x3, f->x4, hardened);
}

/*
 * The two calls ADR 0019 plans for a server. A client that runs between them
 * sends its next request into the queue, where `receive` finds it: nothing is
 * lost, and as the client waits for each reply, at most one request is there.
 */
static int64_t ub_sys_receive(struct trap_frame *f)
{
    struct ub_proc *p = ub_caller();
    if (!p) {
        return UB_E_CALLER;
    }
    struct ub_channel *ch;
    int64_t rc = ub_server_channel(p, f->x0, true, &ch);
    if (rc != 0) {
        return rc;
    }
    if (!ub_user_range_ok(f->x1, f->x2)) {
        return UB_E_PTR;            /* before a request is taken */
    }
    struct ub_msg m;
    return ub_take_request(ch, &m, f->x1, f->x2, true);
}

static int64_t ub_sys_reply(struct trap_frame *f)
{
    struct ub_proc *p = ub_caller();
    if (!p) {
        return UB_E_CALLER;
    }
    struct ub_channel *ch;
    int64_t rc = ub_server_channel(p, f->x0, true, &ch);
    if (rc != 0) {
        return rc;
    }
    if (!ub_len_ok(f->x2, ch->max)) {
        return UB_E_SIZE;
    }
    struct ub_msg m;
    return ub_send_reply(p, ch, &m, f->x1, f->x2, true);
}

static int64_t ub_sys_call(struct trap_frame *f)
{
    return ub_call(f, true);
}

static int64_t ub_sys_call_plain(struct trap_frame *f)
{
    return ub_call(f, false);
}

static int64_t ub_sys_reply_wait(struct trap_frame *f)
{
    return ub_reply_wait(f, true);
}

static int64_t ub_sys_reply_wait_plain(struct trap_frame *f)
{
    return ub_reply_wait(f, false);
}

#if defined(ENABLE_BOOT_TESTS)
/* Stores the last probe's result and hands out the next: 1, or 0 at the end. */
static int64_t ub_sys_probe(struct trap_frame *f)
{
    if (!ub_caller() || !ub.probes) {
        return UB_E_CALLER;
    }
    if (ub.next_probe > 0) {
        ub.probes[ub.next_probe - 1u].ret = (int64_t)f->x1;
    }
    if (ub.next_probe >= ub.n_probes) {
        return 0;
    }
    const struct bench_user_probe *b = &ub.probes[ub.next_probe++];
    const uint64_t words[6] = { b->nr, b->arg[0], b->arg[1], b->arg[2],
                                b->arg[3], b->arg[4] };
    return ub_copy_out(f->x0, words, sizeof(words), true) == 0 ? 1 : UB_E_PTR;
}
#endif

typedef int64_t (*ub_handler_t)(struct trap_frame *f);

static const ub_handler_t ub_table[SYS_UB_LIMIT - SYS_UB_BASE] = {
    [SYS_UB_NULL - SYS_UB_BASE]             = ub_sys_null,
    [SYS_UB_MARK - SYS_UB_BASE]             = ub_sys_mark,
    [SYS_UB_DONE - SYS_UB_BASE]             = ub_sys_done,
    [SYS_UB_CALL_PLAIN - SYS_UB_BASE]       = ub_sys_call_plain,
    [SYS_UB_REPLY_WAIT_PLAIN - SYS_UB_BASE] = ub_sys_reply_wait_plain,
#if defined(ENABLE_BOOT_TESTS)
    [SYS_UB_PROBE - SYS_UB_BASE]            = ub_sys_probe,
#endif
    [SYS_UB_NULL_BHB - SYS_UB_BASE]         = ub_sys_null,
    [SYS_UB_PLANNED - SYS_UB_BASE]          = ub_sys_planned,
    [SYS_UB_CALL - SYS_UB_BASE]             = ub_sys_call,
    [SYS_UB_REPLY_WAIT - SYS_UB_BASE]       = ub_sys_reply_wait,
    [SYS_UB_RECEIVE - SYS_UB_BASE]          = ub_sys_receive,
    [SYS_UB_REPLY - SYS_UB_BASE]            = ub_sys_reply,
};

/* bench_user_syscall() clears the history from SYS_UB_HARDENED on: the calls
 * whose figures include that must be there, those compared with them not. */
_Static_assert(SYS_UB_NULL_BHB >= SYS_UB_HARDENED && SYS_UB_PLANNED >= SYS_UB_HARDENED &&
               SYS_UB_CALL >= SYS_UB_HARDENED && SYS_UB_REPLY_WAIT >= SYS_UB_HARDENED &&
               SYS_UB_RECEIVE >= SYS_UB_HARDENED && SYS_UB_REPLY >= SYS_UB_HARDENED,
               "a hardened bench call would not clear the branch history");
_Static_assert(SYS_UB_NULL < SYS_UB_HARDENED && SYS_UB_CALL_PLAIN < SYS_UB_HARDENED &&
               SYS_UB_REPLY_WAIT_PLAIN < SYS_UB_HARDENED,
               "a plain bench call would clear the branch history");

bool bench_user_syscall(uint64_t sysno, struct trap_frame *frame)
{
    uint64_t i = sysno - SYS_UB_BASE;   /* wraps to a large number below it */
    if (i >= SYS_UB_LIMIT - SYS_UB_BASE) {
        return false;
    }
    /* Linux clears the history in the vector, before any C code. The cost is
     * the same here, and the other calls stay as they are. */
    if (i >= SYS_UB_HARDENED - SYS_UB_BASE) {
        ub_clear_branch_history();
        i &= ub_index_mask(i, SYS_UB_LIMIT - SYS_UB_BASE);
    }
    const ub_handler_t handler = ub_table[i];
    if (!handler) {
        return false;
    }
    frame->x0 = (uint64_t)handler(frame);
    return true;
}

/* ---- Running EL0 tasks ---- */

struct ub_spec {
    const char  *name;
    task_entry_t entry;
    uint64_t     arg;
    uint32_t     cpu;
};

/* Takes the run, in a kill-deferred section: a `kill` of the calling task then
 * waits until ub_release(), which may end the task instead of returning. */
static bool ub_acquire(void)
{
    if (!kill_defer_enter()) {
        return false;               /* the caller is being killed */
    }
    if (__atomic_exchange_n(&ub.active, 1, __ATOMIC_ACQ_REL)) {
        kill_defer_exit();
        return false;
    }
    ub.stop = 0;
    ub.calls = 0;
    ub.n_empty = 0;
    ub.n_batches = 0;
    ub.requests = 0;
    ub.received = 0;
    ub_bhb_rounds = ub_bhb_rounds_for_this_cpu();
#if defined(ENABLE_BOOT_TESTS)
    ub_runs_started++;
    ub.probes = NULL;
    memset(ub.made, 0, sizeof(ub.made));
    memset(ub.cpus_seen, 0, sizeof(ub.cpus_seen));
    memset(ub.switches_seen, 0, sizeof(ub.switches_seen));
    ub.calls_so_far = 0;
    ub.n_marks = 0;
    memset(&ub.work, 0, sizeof(ub.work));
#endif
    return true;
}

static void ub_release(void)
{
#if defined(ENABLE_BOOT_TESTS)
    if (bench_user_test_run_done) {
        bench_user_test_run_done();
    }
#endif
    if (!ub.stuck) {
        __atomic_store_n(&ub.active, 0, __ATOMIC_RELEASE);
    }
    kill_defer_exit();
}

/* True once the task's slot is free. Reclaims a finished task here rather
 * than waiting for its CPU's next schedule(). */
static bool ub_task_gone(struct task *t, uint32_t gen)
{
    if (__atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) == gen &&
        __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
        (void)task_destroy_gen(t, gen);
    }
    return __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) != gen;
}

/* False at timeout_ms, or earlier if stop_on_kill and this task is to end. */
static bool ub_wait_gone(struct task *const t[2], const uint32_t gen[2],
                         uint32_t n, uint32_t timeout_ms, bool stop_on_kill)
{
    const uint64_t t0 = timer_get_count();
    const uint64_t limit = (uint64_t)timeout_ms * timer_get_frequency() / 1000u;
    for (;;) {
        bool all = true;
        for (uint32_t i = 0; i < n; i++) {
            if (!ub_task_gone(t[i], gen[i])) {
                all = false;
            }
        }
        if (all) {
            return true;
        }
        if (timer_get_count() - t0 >= limit ||
            (stop_on_kill && kill_defer_requested())) {
            return false;
        }
        task_sleep_ms(1);
    }
}

static void ub_proc_setup(struct ub_proc *p, bool server)
{
    const uint32_t gen = UB_HANDLE_GEN;
    memset(p, 0, sizeof(*p));
    p->handles[UB_HANDLE_INDEX(UB_H_STREAM)] =
        (struct ub_handle){ UB_T_STREAM, UB_R_WRITE, gen, &ub };
    p->handles[UB_HANDLE_INDEX(UB_H_READONLY)] =
        (struct ub_handle){ UB_T_STREAM, UB_R_READ, gen, &ub };
    if (server) {
        p->handles[UB_HANDLE_INDEX(UB_H_SERVER)] =
            (struct ub_handle){ UB_T_CHANNEL, UB_R_RECV, gen, &ub.chan };
        p->peer_waits_on = ub.chan.rep;
    } else {
        p->handles[UB_HANDLE_INDEX(UB_H_CLIENT)] =
            (struct ub_handle){ UB_T_CHANNEL, UB_R_CALL, gen, &ub.chan };
        p->peer_waits_on = ub.chan.req;
#if defined(ENABLE_BOOT_TESTS)
        if (ub.probes) {
            p->handles[UB_HANDLE_INDEX(UB_H_PROBE)] =
                (struct ub_handle){ UB_T_CHANNEL, UB_R_RECV, gen, &ub.chan };
        }
#endif
    }
}

static void ub_free_channel(void)
{
    if (ub.chan.req) {
        (void)msg_queue_destroy(ub.chan.req);
    }
    if (ub.chan.rep) {
        (void)msg_queue_destroy(ub.chan.rep);
    }
    ub.chan = (struct ub_channel){0};
}

/*
 * Run n EL0 tasks (n = 2: client, server, with a channel of `bytes`) until
 * they end or timeout_ms passes. The caller holds the run (ub_acquire).
 * Returns BENCH_OK, BENCH_ERR_NOMEM or BENCH_ERR_TIMEOUT; no task is left in
 * any case, unless the kernel could not end one, which is reported and keeps
 * the run held for good.
 */
static int ub_run_tasks(const struct ub_spec *spec, uint32_t n, uint32_t bytes,
                        uint32_t timeout_ms)
{
    struct task *t[2] = { NULL, NULL };
    uint32_t gen[2] = { 0, 0 };
    uint32_t pin[2] = { spec[0].cpu, n == 2 ? spec[1].cpu : 0u };
#if defined(ENABLE_BOOT_TESTS)
    if (bench_user_test_faults & BENCH_USER_T_WRONG_CPU) {
        pin[0] = (pin[0] + 1u) % cpu_count;
        pin[1] = (pin[1] + 1u) % cpu_count;
    }
#endif

    if (n == 2) {
        ub.chan.max = bytes;
        ub.chan.req = msg_queue_create(4, UB_MSG_HEADER + bytes);
        ub.chan.rep = msg_queue_create(4, UB_MSG_HEADER + bytes);
        if (!ub.chan.req || !ub.chan.rep) {
            ub_free_channel();
            return BENCH_ERR_NOMEM;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        ub_proc_setup(&ub.proc[i], i == 1);
    }
    for (uint32_t i = 0; i < n; i++) {
        t[i] = task_create_user(spec[i].name, spec[i].entry,
                                (void *)(uintptr_t)spec[i].arg,
                                TASK_PRIORITY_HIGH);
        if (!t[i]) {
            if (i == 1) {           /* never queued */
                scheduler_terminate_task(t[0]);
                task_destroy(t[0]);
            }
            ub.proc[0].task_id = 0;
            ub_free_channel();
            return BENCH_ERR_NOMEM;
        }
        gen[i] = t[i]->generation;
        task_set_affinity(t[i], pin[i]);
        ub.proc[i].cpu = spec[i].cpu;
        ub.proc[i].task_id = t[i]->id;
    }
    /* The server first, so that it waits when the first request comes. The
     * callers have checked that the CPUs run. One that stopped since then
     * runs nothing, whether the task is refused here or queued: the run times
     * out below and stays held, with a [WARN]. */
    for (uint32_t i = n; i-- > 0;) {
        (void)scheduler_add_task_to_cpu(t[i], pin[i]);
    }

    const bool finished = ub_wait_gone(t, gen, n, timeout_ms, true);
    if (!finished) {
        bool wake = true;
#if defined(ENABLE_BOOT_TESTS)
        wake = !(bench_user_test_faults & BENCH_USER_T_NO_STOP);
#endif
        ub.stop = 1;
        if (wake) {
            ub_post_stop(ub.chan.req);
            ub_post_stop(ub.chan.rep);
        }
        if (!ub_wait_gone(t, gen, n, UB_GRACE_MS, false)) {
            for (uint32_t i = 0; i < n; i++) {
                int rc = task_kill(t[i], gen[i]);
                (void)rc;
#if defined(ENABLE_BOOT_TESTS)
                if (rc == TASK_KILL_OK) {
                    bench_user_test_killed = bench_user_test_killed + 1u;
                }
#endif
            }
        }
        if (!ub_wait_gone(t, gen, n, UB_REAP_MS, false)) {
            WARN("ubench: a user task could not be ended; ubench is off until"
                 " the next boot");
            ub.stuck = true;        /* its queues stay too: it may hold them */
            return BENCH_ERR_TIMEOUT;
        }
    }
    ub.proc[0].task_id = 0;
    ub.proc[1].task_id = 0;
    ub_free_channel();
    return finished ? BENCH_OK : BENCH_ERR_TIMEOUT;
}

/* Turn samples[0..n) from counter periods into ns and return their sum,
 * converted as a whole, so that it carries no rounding per sample. */
static uint64_t ub_samples_to_ns(uint64_t *samples, uint32_t n)
{
    const uint64_t hz = timer_get_frequency();
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        sum += samples[i];
        samples[i] = slm_time_ticks_to_ns(samples[i], hz);
    }
    return slm_time_ticks_to_ns(sum, hz);
}

/* ---- System call run ---- */

static const struct {
    const char *what;
    uint32_t    nr;
    uint32_t    len;
} ub_variants[BENCH_USER_VARIANTS] = {
    [BENCH_USER_NULL]        = { "null (today's path)", SYS_UB_NULL, 0 },
    [BENCH_USER_NULL_BHB]    = { "+ branch history cleared", SYS_UB_NULL_BHB, 0 },
    [BENCH_USER_PLANNED_16]  = { "+ handle, 16 bytes in", SYS_UB_PLANNED, 16 },
    [BENCH_USER_PLANNED_256] = { "+ handle, 256 bytes in", SYS_UB_PLANNED, 256 },
    [BENCH_USER_YIELD]       = { "SYS_YIELD, none ready", SYS_YIELD, 0 },
};

int bench_user_syscall_run(uint32_t cpu, enum bench_user_variant variant,
                           uint32_t calls, uint32_t batches,
                           uint32_t timeout_ms,
                           struct bench_user_sys_result *out)
{
    if (!out || cpu >= cpu_count || (uint32_t)variant >= BENCH_USER_VARIANTS ||
        calls == 0 || calls > BENCH_USER_MAX_CALLS || batches == 0 ||
        batches > BENCH_USER_MAX_BATCHES) {
        return BENCH_ERR_ARG;
    }
    if (!cpu_is_online(cpu)) {
        return BENCH_ERR_OFFLINE;
    }
    if (!ub_acquire()) {
        return BENCH_ERR_BUSY;
    }
    *out = (struct bench_user_sys_result){ .cpu = cpu, .calls = calls,
                                           .bhb_rounds = ub_bhb_rounds };
    const struct ub_spec spec = {
        .name = "ubench_sys",
        .entry = user_bench_syscall_main,
        .arg = (uint64_t)calls | (uint64_t)batches << 16 |
               (uint64_t)ub_variants[variant].nr << 32 |
               (uint64_t)ub_variants[variant].len << 48,
        .cpu = cpu,
    };
    int rc = ub_run_tasks(&spec, 1, 0, timeout_ms);
    if (rc == BENCH_ERR_NOMEM || ub.stuck) {
        ub_release();
        return rc;
    }

    const struct ub_proc *p = &ub.proc[0];
    const uint32_t n = ub.n_batches;
    struct bench_lat_stats empty;
    (void)ub_samples_to_ns(ub.empty, ub.n_empty);
    bench_lat_stats_compute(ub.empty, ub.n_empty, &empty);
    const uint64_t total = ub_samples_to_ns(ub.samples, n);
    bench_lat_stats_compute(ub.samples, n, &out->batch);
    out->batches = n;
    out->calls_made = p->count;
    out->calls_seen = ub.calls;
    out->bad_returns = p->done ? (uint64_t)p->status : 0;
    out->stamp_ns = empty.p50_ns;
    out->wrong_cpu = p->wrong_cpu;
    out->ssb_kernel = p->ssb_kernel;
    out->ssb_el0 = p->ssb_el0;
    out->total_ns = total;
    if (n > 0) {
        out->mean_ns_x10 = total * 10u / ((uint64_t)n * calls);
    }
    const bool counted = variant == BENCH_USER_YIELD ||
                         out->calls_seen == out->calls_made;
    const bool whole = p->done && n == batches &&
                       out->calls_made == (uint64_t)calls * batches;
    const bool right = p->status == 0;
    ub_release();

    if (rc != BENCH_OK) {
        return rc;
    }
    if (out->wrong_cpu != 0) {
        return BENCH_USER_ERR_CPU;
    }
    return whole && counted && right ? BENCH_OK : BENCH_ERR_SHORT;
}

/* ---- IPC run ---- */

int bench_user_ipc_run(uint32_t cpu_client, uint32_t cpu_server,
                       uint32_t bytes, enum bench_user_ipc_mode mode,
                       uint32_t trips, uint32_t timeout_ms,
                       struct bench_user_ipc_result *out)
{
    const bool hardened = mode != BENCH_USER_IPC_PLAIN;
    if (!out || cpu_client >= cpu_count || cpu_server >= cpu_count ||
        (uint32_t)mode >= BENCH_USER_IPC_MODES ||
        !ub_len_ok(bytes, UB_MSG_MAX) || trips == 0 ||
        trips > BENCH_MAX_SAMPLES) {
        return BENCH_ERR_ARG;
    }
    if (!cpu_is_online(cpu_client) || !cpu_is_online(cpu_server)) {
        return BENCH_ERR_OFFLINE;
    }
    if (!ub_acquire()) {
        return BENCH_ERR_BUSY;
    }
    *out = (struct bench_user_ipc_result){
        .cpu_client = cpu_client, .cpu_server = cpu_server, .bytes = bytes,
        .mode = mode, .bhb_rounds = hardened ? ub_bhb_rounds : 0u,
    };
    /* The last call only ends the last timed period. */
    const uint32_t calls = UB_WARMUP_TRIPS + trips + 1u;
    const uint64_t arg = (uint64_t)calls | (uint64_t)bytes << 16;
    const uint64_t nr_call = hardened ? SYS_UB_CALL : SYS_UB_CALL_PLAIN;
    const uint64_t nr_server = mode == BENCH_USER_IPC_SEPARATE ? SYS_UB_RECEIVE :
                               hardened ? SYS_UB_REPLY_WAIT : SYS_UB_REPLY_WAIT_PLAIN;
    const struct ub_spec spec[2] = {
        { "ubench_client", user_bench_client_main, arg | nr_call << 32, cpu_client },
        { "ubench_server", user_bench_server_main, arg | nr_server << 32, cpu_server },
    };
    int rc = ub_run_tasks(spec, 2, bytes, timeout_ms);
    if (rc == BENCH_ERR_NOMEM || ub.stuck) {
        ub_release();
        return rc;
    }

    const struct ub_proc *c = &ub.proc[0];
    const struct ub_proc *s = &ub.proc[1];
    const uint32_t stamps = ub.requests < UB_STAMPS ? ub.requests : UB_STAMPS;
    uint32_t n = 0;
    for (uint32_t i = UB_WARMUP_TRIPS; i + 1u < stamps; i++) {
        ub.samples[n++] = ub.stamps[i + 1u] - ub.stamps[i];
    }
    const uint64_t total = ub_samples_to_ns(ub.samples, n);
    bench_lat_stats_compute(ub.samples, n, &out->lat);
    out->round_trips = n;
    out->requests = ub.requests;
    out->server_received = ub.received;
    for (uint32_t i = 0; i < 2; i++) {
        out->switches[i] = ub.proc[i].switches;
        out->status[i] = ub.proc[i].status;
        out->wrong_cpu[i] = ub.proc[i].wrong_cpu;
        out->ssb_kernel[i] = ub.proc[i].ssb_kernel;
        out->ssb_el0[i] = ub.proc[i].ssb_el0;
    }
    out->total_ns = total;
    if (n > 0) {
        out->mean_ns_x10 = total * 10u / n;
    }
    /* Both ends checked every payload against its number in the sequence, so
     * equal counts and clean exits mean strict turns. */
    const bool whole = c->done && s->done && c->status == 0 && s->status == 0 &&
                       n == trips && ub.requests == calls && c->count == calls &&
                       ub.received == calls && s->count == calls;
    ub_release();

    if (rc != BENCH_OK) {
        return rc;
    }
    if (out->wrong_cpu[0] != 0 || out->wrong_cpu[1] != 0) {
        return BENCH_USER_ERR_CPU;
    }
    if (!whole) {
        return BENCH_ERR_SHORT;
    }
    /* On one CPU every round trip also switches each task in once, however
     * many calls the server makes: the reply needs the server to run after
     * the request was sent, the next request needs the client to run after
     * the reply. */
    if (cpu_client == cpu_server &&
        (out->switches[0] < calls || out->switches[1] < calls)) {
        return BENCH_ERR_NOTHING;
    }
    return BENCH_OK;
}

#if defined(ENABLE_BOOT_TESTS)
int bench_user_probe_run(struct bench_user_probe *probes, uint32_t n,
                         uint32_t timeout_ms)
{
    if (!ub_acquire()) {
        return BENCH_ERR_BUSY;
    }
    ub.probes = probes;
    ub.n_probes = n;
    ub.next_probe = 0;
    /* A channel limit for the length check; no server exists, so a call that
     * is not refused never returns and the run times out. */
    const struct ub_spec spec[2] = {
        { "ubench_probe", user_bench_probe_main, 0, 0 },
        { "ubench_idle", user_bench_server_main,
          (uint64_t)UB_MSG_MAX << 16 | (uint64_t)SYS_UB_REPLY_WAIT << 32, 0 },
    };
    int rc = ub_run_tasks(spec, 2, UB_MSG_MAX, timeout_ms);
    if (rc == BENCH_OK && (!ub.proc[0].done || ub.proc[0].count != n)) {
        rc = BENCH_ERR_SHORT;
    }
    ub_release();
    return rc;
}
#endif

/* ---- Shell command ---- */

#define UBENCH_CALLS        1000u
#define UBENCH_BATCHES      200u
#define UBENCH_TRIPS        1000u
#define UBENCH_TIMEOUT_MS   20000u

/* cold: in a section of its own, so that a new text here does not move the
 * measured handlers and change the padding inside them. */
static __attribute__((cold)) const char *ub_rc_str(int rc)
{
    switch (rc) {
    case BENCH_OK:          return "ok";
    case BENCH_ERR_ARG:     return "bad argument";
    case BENCH_ERR_NOMEM:   return "allocation failed";
    case BENCH_ERR_TIMEOUT: return "timed out";
    case BENCH_ERR_NOTHING: return "the two tasks did not take turns";
    case BENCH_ERR_BUSY:    return "another ubench run is active";
    case BENCH_ERR_SHORT:   return "wrong count, result or payload";
    case BENCH_ERR_OFFLINE: return "CPU is not running";
    case BENCH_USER_ERR_CPU: return "a task did not run on its stated CPU";
    default:                return "error";
    }
}

static void ub_print_tenths(const char *label, uint64_t x10)
{
    shell_printf("%s%lu.%lu", label, (unsigned long)(x10 / 10u),
                 (unsigned long)(x10 % 10u));
}

/* CPU speed while busy: a Jetson in auto mode raises its clocks only later. */
static void ub_print_cpu(uint32_t cpu)
{
    const uint64_t hz = timer_get_frequency();
    shell_printf("  CPU %lu runs at %lu MHz; counter period %lu ns\r\n",
                 (unsigned long)cpu, (unsigned long)bench_cpu_mhz(cpu),
                 (unsigned long)(1000000000ULL / hz));
}

static const char *ub_ssb_str(enum bench_user_ssb s)
{
    switch (s) {
    case BENCH_USER_SSB_OFF:     return "off (SSBS=0)";
    case BENCH_USER_SSB_ALLOWED: return "ALLOWED (SSBS=1)";
    default:                     return "not known (no PSTATE.SSBS)";
    }
}

static void ub_print_ssb(uint32_t cpu, enum bench_user_ssb kernel,
                         enum bench_user_ssb el0)
{
    shell_printf("  CPU %lu speculative store bypass: %s in the kernel, %s at EL0\r\n",
                 (unsigned long)cpu, ub_ssb_str(kernel), ub_ssb_str(el0));
}

/* What the figures need to count for ADR 0019's stop rule. */
static void ub_print_rule(void)
{
    shell_printf("Lines marked [stop rule] decide ADR 0019's stage 1: every mean must be"
                 " within its limit.\r\n");
#if defined(PLATFORM_JETSON_ORIN_NANO)
    shell_printf("They count only under `clocks fixed` (`clocks` shows it, before and"
                 " after).\r\n");
#elif defined(PLATFORM_RASPI5)
    shell_printf("They count at the Pi 5's idle clock, 1500 MHz: see `runs at` below.\r\n");
#else
    shell_printf("On this platform they decide nothing: only a board's figures count.\r\n");
#endif
}

/* On the total, not on the printed mean, which is cut to tenths of a ns. */
static void ub_print_verdict(uint64_t total_ns, uint64_t n, uint32_t limit_ns)
{
#if defined(ENABLE_BOOT_TESTS)
    if (bench_user_test_on_verdict) {
        bench_user_test_on_verdict(total_ns, n);
    }
#endif
    shell_printf("    [stop rule] limit %lu ns: %s\r\n", (unsigned long)limit_ns,
                 bench_user_mean_within(total_ns, n, limit_ns) ? "within" : "OVER");
}

#if defined(ENABLE_BOOT_TESTS)
void bench_user_test_verdict(uint64_t total_ns, uint64_t n, uint32_t limit_ns)
{
    ub_print_verdict(total_ns, n, limit_ns);
}
#endif

static int ubench_syscall(uint32_t cpu, uint32_t calls)
{
    int worst = 0;
    bool ssb_shown = false;
    shell_printf("System call from EL0 and back, %lu calls per batch, %lu"
                 " batches, ns per call:\r\n", (unsigned long)calls,
                 (unsigned long)UBENCH_BATCHES);
    ub_print_cpu(cpu);
    for (uint32_t v = 0; v < BENCH_USER_VARIANTS; v++) {
        struct bench_user_sys_result r;
        int rc = bench_user_syscall_run(cpu, (enum bench_user_variant)v, calls,
                                        UBENCH_BATCHES, UBENCH_TIMEOUT_MS, &r);
        shell_printf("  %-26s", ub_variants[v].what);
        if (rc != BENCH_OK) {
            shell_printf("FAILED: %s\r\n", ub_rc_str(rc));
            worst = 1;
            continue;
        }
        ub_print_tenths("mean ", r.mean_ns_x10);
        ub_print_tenths("  min ", r.batch.min_ns * 10u / calls);
        ub_print_tenths("  p50 ", r.batch.p50_ns * 10u / calls);
        ub_print_tenths("  p99 ", r.batch.p99_ns * 10u / calls);
        ub_print_tenths("  max ", r.batch.max_ns * 10u / calls);
        /* Rounded up: the figures are high by at most this. */
        ub_print_tenths("  stamping +", (r.stamp_ns * 10u + calls - 1u) / calls);
        shell_printf("  (%lu calls)\r\n", (unsigned long)r.calls_made);
        if (v == BENCH_USER_NULL_BHB) {
            shell_printf("    (history loop: %lu rounds, dsb nsh, isb; in every"
                         " line below but SYS_YIELD)\r\n",
                         (unsigned long)r.bhb_rounds);
        }
        if (v == BENCH_USER_PLANNED_16 || v == BENCH_USER_PLANNED_256) {
            ub_print_verdict(r.total_ns, r.calls_made, BENCH_USER_SYSCALL_LIMIT_NS);
        }
        if (!ssb_shown) {
            ub_print_ssb(cpu, r.ssb_kernel, r.ssb_el0);
            ssb_shown = true;
        }
    }
    return worst;
}

/* *out is written unless the run was refused: another one is active, or a CPU
 * is not running. */
static int ubench_ipc_one(uint32_t a, uint32_t b, uint32_t trips, uint32_t bytes,
                          enum bench_user_ipc_mode mode,
                          struct bench_user_ipc_result *out)
{
    static const char *const names[BENCH_USER_IPC_MODES] = {
        [BENCH_USER_IPC_SEPARATE] = "receive + reply",
        [BENCH_USER_IPC_COMBINED] = "reply_wait",
        [BENCH_USER_IPC_PLAIN]    = "reply_wait, plain",
    };
    int rc = bench_user_ipc_run(a, b, bytes, mode, trips, UBENCH_TIMEOUT_MS, out);
    const struct bench_user_ipc_result r = *out;
    shell_printf("  %3lu bytes, %-18s", (unsigned long)bytes, names[mode]);
    if (rc != BENCH_OK) {
        shell_printf("FAILED: %s\r\n", ub_rc_str(rc));
        if (rc != BENCH_ERR_BUSY && rc != BENCH_ERR_OFFLINE) {
            shell_printf("    requests %lu, received %lu, switched in %lu/%lu,"
                         " ended with %ld/%ld\r\n",
                         (unsigned long)r.requests, (unsigned long)r.server_received,
                         (unsigned long)r.switches[0], (unsigned long)r.switches[1],
                         (long)r.status[0], (long)r.status[1]);
        }
        return 1;
    }
    ub_print_tenths("mean ", r.mean_ns_x10);
    shell_printf("  min %lu  p50 %lu  p99 %lu  max %lu  (n=%lu, switched in"
                 " %lu/%lu)\r\n",
                 (unsigned long)r.lat.min_ns, (unsigned long)r.lat.p50_ns,
                 (unsigned long)r.lat.p99_ns, (unsigned long)r.lat.max_ns,
                 (unsigned long)r.round_trips, (unsigned long)r.switches[0],
                 (unsigned long)r.switches[1]);
    if (mode == BENCH_USER_IPC_SEPARATE && a == b) {
        ub_print_verdict(r.total_ns, r.round_trips, BENCH_USER_ROUND_TRIP_LIMIT_NS);
    }
    return 0;
}

/* bytes 0: every size. */
static int ubench_ipc(bool cross, uint32_t trips, uint32_t bytes)
{
    static const uint32_t sizes[] = { 8, 64, 256 };
    /* The CPUs of `bench ipc` (bench_default_cpu() in shell_sys.c). */
    const uint32_t a = cpu_count > 1 ? 1u : 0u;
    const uint32_t b = cross ? (cpu_count > 2 ? 2u : 0u) : a;
    int worst = 0;
    shell_printf("Round trip between two EL0 tasks, client CPU %lu, server CPU"
                 " %lu, %lu round trips, ns:\r\n", (unsigned long)a,
                 (unsigned long)b, (unsigned long)trips);
    ub_print_cpu(a);
    if (a != b) {
        ub_print_cpu(b);
    }
    shell_printf("  receive + reply: the server's calls as planned, three system calls a"
                 " trip.\r\n  reply_wait: both in one, two a trip; plain: and nothing"
                 " hardened. To compare.\r\n");
    struct bench_user_ipc_result r = {0};
    for (uint32_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        const uint32_t size = bytes ? bytes : sizes[i];
        for (uint32_t m = 0; m < BENCH_USER_IPC_MODES; m++) {
            worst |= ubench_ipc_one(a, b, trips, size, (enum bench_user_ipc_mode)m, &r);
        }
        if (bytes) {
            break;
        }
    }
    if (r.bytes == 0) {         /* every run was refused */
        return worst;
    }
    ub_print_ssb(a, r.ssb_kernel[0], r.ssb_el0[0]);
    if (a != b) {
        ub_print_ssb(b, r.ssb_kernel[1], r.ssb_el0[1]);
    }
    return worst;
}

static int ubench_usage(void)
{
    shell_printf("Usage: ubench                                      all of it\r\n"
                 "       ubench syscall [cpu 0-%lu] [calls per batch 1-%u]\r\n"
                 "       ubench ipc [same|cross] [round-trips 1-%u]"
                 " [bytes 8-%u, multiple of 8]\r\n"
                 "On a Jetson, run `clocks fixed` first.\r\n",
                 (unsigned long)(cpu_count - 1), BENCH_USER_MAX_CALLS,
                 BENCH_MAX_SAMPLES, UB_MSG_MAX);
    return 1;
}

/* Optional number argv[i], else def. False if it is there but no number. */
static bool ub_arg(int argc, char *argv[], int i, uint32_t def, uint32_t *out)
{
    *out = def;
    return i >= argc || shell_parse_uint(argv[i], out) == 0;
}

int cmd_ubench(int argc, char *argv[])
{
    const uint32_t default_cpu = cpu_count > 1 ? 1u : 0u;
    uint32_t default_calls = UBENCH_CALLS;
    uint32_t default_trips = UBENCH_TRIPS;
#if defined(ENABLE_BOOT_TESTS)
    if (bench_user_test_default != 0) {     /* 1000 takes too long under QEMU */
        default_calls = default_trips = bench_user_test_default;
    }
#endif
    if (argc == 1) {
        ub_print_rule();
        int rc = ubench_syscall(default_cpu, default_calls);
        rc |= ubench_ipc(false, default_trips, 0);
        if (cpu_count > 1) {
            rc |= ubench_ipc(true, default_trips, 0);
        }
        return rc;
    }
    if (strcmp(argv[1], "syscall") == 0) {
        uint32_t cpu, calls;
        if (argc > 4 || !ub_arg(argc, argv, 2, default_cpu, &cpu) ||
            !ub_arg(argc, argv, 3, default_calls, &calls) || cpu >= cpu_count ||
            calls == 0 || calls > BENCH_USER_MAX_CALLS) {
            return ubench_usage();
        }
        ub_print_rule();
        return ubench_syscall(cpu, calls);
    }
    if (strcmp(argv[1], "ipc") == 0) {
        const bool cross = argc > 2 && strcmp(argv[2], "cross") == 0;
        const bool same = argc <= 2 || strcmp(argv[2], "same") == 0;
        uint32_t trips, bytes;
        if (argc > 5 || (!cross && !same) || (cross && cpu_count < 2) ||
            !ub_arg(argc, argv, 3, default_trips, &trips) ||
            !ub_arg(argc, argv, 4, 0, &bytes) || trips == 0 ||
            trips > BENCH_MAX_SAMPLES ||
            (argc > 4 && !ub_len_ok(bytes, UB_MSG_MAX))) {
            return ubench_usage();
        }
        if (!cross) {
            ub_print_rule();
        }
        return ubench_ipc(cross, trips, bytes);
    }
    return ubench_usage();
}

/* Not `mutates`: a second session gets "another ubench run is active" at once
 * instead of waiting for the shell's mutation lock. */
static const shell_cmd_t ubench_cmd = {
    "ubench", cmd_ubench,
    "EL0 system call and round trip cost (ubench [syscall|ipc])",
    false, SHELL_CAT_PROCESS
};

void bench_user_register_shell(void)
{
    (void)shell_register_command(&ubench_cmd);
}
