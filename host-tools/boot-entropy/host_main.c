/*
 * host_main.c - Runs kernel/tests/test_boot_entropy.c natively (#1308).
 *
 * `make test-boot-entropy-host` compiles the kernel's boot entropy test
 * file, efi_rng.c and boot_entropy.c with the host compiler and links
 * them with this minimal Unity runtime, so the UEFI stub's hand-off is
 * checked on the build machine as well as in the QEMU test kernel. No
 * PLATFORM_* macro is defined here, so the EFI_RNG_PROTOCOL cases are
 * compiled in.
 */

#include "unity.h"
#include <stdio.h>

UnityState Unity;

void unity_output_char(char c) { putchar(c); }
void unity_output_string(const char *s) { fputs(s, stdout); }
void unity_output_number(int64_t n) { printf("%lld", (long long)n); }
void unity_output_hex(uint64_t n) { printf("0x%llx", (unsigned long long)n); }

void UnityBegin(const char *filename)
{
    Unity = (UnityState){0};
    printf("[TEST] %s\n", filename);
}

int UnityEnd(void)
{
    printf("Tests: %d  Passed: %d  Failures: %d\n", Unity.test_count,
           Unity.test_count - Unity.test_failures, Unity.test_failures);
    return Unity.test_failures;
}

void UnityRunTest(UnityTestFunction func, const char *name)
{
    Unity.current_test = name;
    Unity.current_test_failed = 0;
    Unity.test_count++;
    func();
    if (Unity.current_test_failed) {
        Unity.test_failures++;
        printf("[FAIL] %s\n", name);
    } else {
        printf("[PASS] %s\n", name);
    }
}

void unity_fail(const char *file, int line, const char *msg)
{
    Unity.current_test_failed = 1;
    printf("  %s:%d: %s\n", file, line, msg ? msg : "");
}

void unity_fail_expected_actual(const char *file, int line, int64_t expected,
                                int64_t actual, const char *msg)
{
    Unity.current_test_failed = 1;
    printf("  %s:%d: expected %lld, actual %lld %s\n", file, line,
           (long long)expected, (long long)actual, msg ? msg : "");
}

void unity_fail_expected_actual_hex(const char *file, int line,
                                    uint64_t expected, uint64_t actual,
                                    const char *msg)
{
    Unity.current_test_failed = 1;
    printf("  %s:%d: expected 0x%llx, actual 0x%llx %s\n", file, line,
           (unsigned long long)expected, (unsigned long long)actual,
           msg ? msg : "");
}

int test_suite_boot_entropy(void);

int main(void)
{
    return test_suite_boot_entropy() == 0 ? 0 : 1;
}
