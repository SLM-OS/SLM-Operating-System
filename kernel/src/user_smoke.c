/*
 * user_smoke.c - Smoke EL0 task for #697 PR-4.
 *
 * Runs at EL0 in a per-task TTBR0_EL1 address space. Logs a fixed
 * banner via SYS_LOG, then exits via SYS_EXIT. Exists primarily to
 * prove that the EL0 entry plumbing (per-task L1 from PR-3, .text.user
 * + stack mappings from PR-4, ERET from user_entry.S) actually
 * delivers EL0 → EL1 → EL0 round-trips on QEMU virt and Pi 5.
 *
 * Section attributes ((".text.user") / (".rodata.user")) place all
 * symbols in the page-aligned `.text.user` linker output section so a
 * per-task L1 can map exactly this range with VMM_FLAG_USER without
 * exposing adjacent kernel pages. PC-relative references (adrp/add)
 * inside this section work at the user VA because the relative offset
 * between code and rodata is preserved by the contiguous user mapping.
 *
 * NOTE: every function defined here MUST carry the section attribute
 * — anything that falls into plain `.text` lives at a kernel VA the
 * user L1 doesn't map and would fault on first fetch.
 */

#include "user_syscall.h"
#if defined(ENABLE_BOOT_TESTS)
#include "../tests/user_abi_test.h"
#endif

#define USER_SMOKE_SECTION   __attribute__((section(".text.user"), used, noinline))
#define USER_SMOKE_RODATA    __attribute__((section(".rodata.user"), used))

/* Fixed banners — must live in .rodata.user so adrp+add inside the
 * user-mode code resolves to a user VA at runtime. */
static const char user_smoke_banner[] USER_SMOKE_RODATA =
    "[USERTEST] hello\n";

static const char user_mmap_banner_ok[] USER_SMOKE_RODATA =
    "[MMAPTEST] mmap+write+read+munmap ok\n";

static const char user_mmap_banner_fail[] USER_SMOKE_RODATA =
    "[MMAPTEST] FAIL\n";

/* Length captured at compile time so the user code doesn't pull in a
 * libc strlen — there is no libc at EL0. */
#define USER_SMOKE_BANNER_LEN ((uint32_t)(sizeof(user_smoke_banner) - 1))
#define USER_MMAP_OK_LEN      ((uint32_t)(sizeof(user_mmap_banner_ok) - 1))
#define USER_MMAP_FAIL_LEN    ((uint32_t)(sizeof(user_mmap_banner_fail) - 1))

/*
 * EL0 entry point for the basic smoke test (#697 PR-4). Called via
 * ERET from user_task_enter (kernel/arch/arm64/user_entry.S) with
 * SP_EL0 set to the per-task user stack and TTBR0_EL1 pointing at
 * the per-task L1. The function takes a void* for compatibility with
 * task_entry_t; the smoke does not use the argument.
 */
void user_smoke_main(void *arg) USER_SMOKE_SECTION;
void user_smoke_main(void *arg)
{
    (void)arg;
    sys_log(user_smoke_banner, USER_SMOKE_BANNER_LEN);
    sys_exit(0);
}

/*
 * EL0 entry point for the mmap smoke (mmap follow-up). Allocates a
 * single page via sys_mmap, writes a sentinel, reads it back, then
 * frees it via sys_munmap. Logs success/failure and exits.
 */
void user_mmap_smoke_main(void *arg) USER_SMOKE_SECTION;
void user_mmap_smoke_main(void *arg)
{
    (void)arg;

    void *p = sys_mmap((void *)0, 4096, PROT_READ | PROT_WRITE, MAP_ANONYMOUS);
    if (p == (void *)-1) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }

    /* Write/read sentinel through the mapped page. The kernel
     * zero-fills mmap pages, so we expect 0 before the write. */
    volatile uint32_t *cell = (volatile uint32_t *)p;
    if (cell[0] != 0) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }
    cell[0] = 0xC0FFEEU;
    if (cell[0] != 0xC0FFEEU) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }

    if (sys_munmap(p, 4096) != 0) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }

    sys_log(user_mmap_banner_ok, USER_MMAP_OK_LEN);
    sys_exit(0);
}

/*
 * EL0 entry point for the SYS_INFER test (#1439,
 * kernel/tests/test_s5_l6.c). Issues one SYS_INFER for a model index
 * that is never loaded, with buffers on the user stack. The kernel takes
 * the inference engine lock before it looks the model up, so the call
 * contends with a task holding that lock, then returns an error; the
 * task then exits. The test only checks that the task finishes.
 */
void user_infer_smoke_main(void *arg) USER_SMOKE_SECTION;
void user_infer_smoke_main(void *arg)
{
    (void)arg;
    uint32_t in[4] = { 0u, 0u, 0u, 0u };   /* 0.0f bit patterns (no FP regs here) */
    uint32_t out[4];
    (void)sys_infer(0xFFFFu, in, 4u, out, 4u);
    sys_exit(0);
}

#if defined(ENABLE_BOOT_TESTS)
/*
 * EL0 programs for the syscall stub tests (#1554,
 * kernel/tests/test_syscall.c). Built into boot-test kernels only. Each
 * calls the stubs of user_syscall.h the way an ordinary program would,
 * and reports what it saw as a one-character message on USER_ABI_TOPIC,
 * which the test receives. The bodies must make no function calls (no
 * memset, no memcpy): .text is not mapped at EL0.
 */
static const char user_abi_topic[] USER_SMOKE_RODATA = USER_ABI_TOPIC;

SLMOS_USER_SYSCALL_INLINE void user_abi_report(char result)
{
    volatile char msg[2];
    msg[0] = result;
    msg[1] = '\0';
    (void)sys_send(user_abi_topic, (const char *)msg, 2u);
}

/*
 * Print a buffer, then free it. sys_log() and sys_munmap() take the same
 * pointer in x0, and SYS_LOG's return value overwrites x0 in between.
 * Reports '1' if the munmap succeeded, '0' if it failed, 'm' if the mmap
 * did.
 */
void user_abi_log_then_munmap_main(void *arg) USER_SMOKE_SECTION;
void user_abi_log_then_munmap_main(void *arg)
{
    (void)arg;
    char *p = sys_mmap((void *)0, 4096, PROT_READ | PROT_WRITE, MAP_ANONYMOUS);
    if (p == (char *)-1) {
        user_abi_report('m');
        sys_exit(1);
    }
    p[0] = '.';
    p[1] = '\n';
    sys_log(p, 2u);
    int rc = sys_munmap(p, 4096);
    user_abi_report(rc == 0 ? '1' : '0');
    sys_exit(0);
}

/*
 * Sleep USER_ABI_SLEEPS times for `arg` milliseconds, then report 's'. The
 * argument of each sys_sleep() is the same value in x0, and SYS_SLEEP's
 * return value (0) overwrites x0 after the first.
 */
void user_abi_sleep_loop_main(void *arg) USER_SMOKE_SECTION;
void user_abi_sleep_loop_main(void *arg)
{
    uint32_t ms = (uint32_t)(uintptr_t)arg;
    for (int i = 0; i < USER_ABI_SLEEPS; i++) {
        sys_sleep(ms);
    }
    user_abi_report('s');
    sys_exit(0);
}

/*
 * One sys_recv() into a buffer filled with 'X'. Reports '0' or '-' for the
 * return value, then the buffer, with '.' for a NUL.
 */
void user_abi_recv_main(void *arg) USER_SMOKE_SECTION;
void user_abi_recv_main(void *arg)
{
    (void)arg;
    volatile char topic[16];
    volatile char buf[USER_ABI_RECV_LEN];
    volatile char msg[USER_ABI_RECV_LEN + 2];
    for (int i = 0; i < USER_ABI_RECV_LEN; i++) {
        buf[i] = 'X';
    }
    int rc = sys_recv((char *)topic, (char *)buf, USER_ABI_RECV_LEN, 0u);
    msg[0] = (rc == 0) ? '0' : '-';
    for (int i = 0; i < USER_ABI_RECV_LEN; i++) {
        char c = buf[i];
        msg[i + 1] = c ? c : '.';
    }
    msg[USER_ABI_RECV_LEN + 1] = '\0';
    (void)sys_send(user_abi_topic, (const char *)msg, sizeof(msg));
    sys_exit(0);
}
#endif /* ENABLE_BOOT_TESTS */
