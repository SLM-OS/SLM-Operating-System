/*
 * user_abi_test.h - shared by the EL0 syscall test programs
 * (kernel/src/user_smoke.c) and the tests that run them
 * (kernel/tests/test_syscall.c). Boot-test kernels only (#1554).
 */

#ifndef USER_ABI_TEST_H
#define USER_ABI_TEST_H

#include <stdint.h>

#define USER_ABI_TOPIC   "/el0/report"   /* the programs report here */
#define USER_ABI_REPORT_LEN 16            /* longest report, with its NUL */
#define USER_ABI_SLEEPS  5               /* sys_sleep() calls in the sleep loop */
#define USER_ABI_RECV_LEN 8              /* sys_recv() buffer size */

/*
 * One page shared by a register-probe program (#1562) and the test that
 * runs it. The test owns the page and maps it into the program's address
 * space; the program is passed its user VA. The program writes everything
 * below the first three fields, the test only reads it.
 */
struct user_reg_probe {
    /* Set by the test before the task starts. */
    volatile uint32_t depth;        /* bytes the probes run below the C frame; a
                                     * different one per task, because every EL0
                                     * task's stack is at the same user VA */
    volatile uint32_t spins;        /* loop count of the spin probe, 0 = none */
    /* Set by the test to end the program. */
    volatile uint32_t stop;

    volatile uint32_t spinning;     /* 1 while inside the spin probe */
    volatile uint32_t rounds;       /* rounds finished */
    volatile uint32_t call_bad;     /* syscalls that returned with another SP */
    volatile uint32_t spin_bad;     /* spins during which SP changed */
    volatile uint32_t tls_bad;      /* rounds after which TPIDR_EL0 had changed */
    volatile uint64_t call_want, call_got;      /* SP, first bad syscall */
    volatile uint64_t spin_want, spin_got;      /* SP, first bad spin */
    volatile uint64_t tls_first;                /* TPIDR_EL0 at program start */
    volatile uint64_t tls_want, tls_got;        /* TPIDR_EL0, first bad round */
};

/* What user_abi_fault_main() does to be ended by the kernel. */
enum user_abi_fault {
    USER_ABI_FAULT_NULL_WRITE,      /* data abort */
    USER_ABI_FAULT_RUN_STACK,       /* instruction abort: no execute there */
    USER_ABI_FAULT_UNDEFINED,       /* undefined instruction */
    USER_ABI_FAULT_COUNT
};

void user_abi_fault_main(void *arg);
void user_reg_probe_main(void *arg);

void user_abi_log_then_munmap_main(void *arg);
void user_abi_sleep_loop_main(void *arg);
void user_abi_recv_main(void *arg);

#endif /* USER_ABI_TEST_H */
