/*
 * user_abi_test.h - shared by the EL0 syscall test programs
 * (kernel/src/user_smoke.c) and the tests that run them
 * (kernel/tests/test_syscall.c). Boot-test kernels only (#1554).
 */

#ifndef USER_ABI_TEST_H
#define USER_ABI_TEST_H

#define USER_ABI_TOPIC   "/el0/report"   /* the programs report here */
#define USER_ABI_REPORT_LEN 16            /* longest report, with its NUL */
#define USER_ABI_SLEEPS  5               /* sys_sleep() calls in the sleep loop */
#define USER_ABI_RECV_LEN 8              /* sys_recv() buffer size */

void user_abi_log_then_munmap_main(void *arg);
void user_abi_sleep_loop_main(void *arg);
void user_abi_recv_main(void *arg);

#endif /* USER_ABI_TEST_H */
