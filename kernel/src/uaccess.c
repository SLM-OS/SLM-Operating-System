/*
 * uaccess.c - copy_from_user() and copy_to_user() (ADR 0019 section 3.2,
 * #1673). See kernel/include/uaccess.h for the contract and
 * kernel/arch/arm64/user_copy.S for the accesses themselves.
 */

#include "uaccess.h"
#include "nospec.h"
#include "smp.h"
#include "string.h"
#include "vmm.h"
#include <stdint.h>

#if defined(ENABLE_BOOT_TESTS)
static struct uaccess_stats ua_stats;
uint64_t uaccess_test_fault_spsr[MAX_CPUS];
#define UA_COUNT(what)  ((void)__atomic_fetch_add(&ua_stats.what, 1u, __ATOMIC_RELAXED))

struct uaccess_stats uaccess_stats_get(void)
{
    struct uaccess_stats s;
    s.range_refused = __atomic_load_n(&ua_stats.range_refused, __ATOMIC_RELAXED);
    s.faults_fixed = __atomic_load_n(&ua_stats.faults_fixed, __ATOMIC_RELAXED);
    s.last_esr = __atomic_load_n(&ua_stats.last_esr, __ATOMIC_RELAXED);
    s.last_far = __atomic_load_n(&ua_stats.last_far, __ATOMIC_RELAXED);
    return s;
}
#else
#define UA_COUNT(what)  ((void)0)
#endif

#include "trap.h"

#define USER_WINDOW     (USER_VA_LIMIT - USER_VA_BASE)

int __user_copy_in(void *dst, uint64_t usrc, size_t len);
int __user_copy_out(uint64_t udst, const void *src, size_t len);
long __user_strncpy_in(char *dst, uint64_t usrc, size_t max);

struct user_copy_extable_entry {
    uint64_t insn;      /* an unprivileged access in user_copy.S */
    uint64_t fixup;     /* where it continues after a fault */
};
extern const struct user_copy_extable_entry user_copy_extable[];
extern const struct user_copy_extable_entry user_copy_extable_end[];

bool user_range_ok(uint64_t va, uint64_t len)
{
    return len <= USER_WINDOW && va >= USER_VA_BASE && va <= USER_VA_LIMIT - len;
}

/*
 * The address the copy uses: va itself for a range that user_range_ok()
 * accepted. On a path that ran past that check by misprediction it is the
 * base of the user window, so the unprivileged access cannot be steered to a
 * kernel address speculatively either (ADR 0019 section 1).
 */
static inline uint64_t user_va_nospec(uint64_t va, uint64_t len)
{
    const uint64_t off = va - USER_VA_BASE;

    return USER_VA_BASE + array_index_nospec(off, USER_WINDOW - len + 1u);
}

int copy_from_user(void *dst, const void *usrc, size_t len)
{
    const uint64_t va = (uint64_t)(uintptr_t)usrc;

    if (!user_range_ok(va, len)) {
        UA_COUNT(range_refused);
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    return __user_copy_in(dst, user_va_nospec(va, len), len) == 0 ? 0 : -1;
}

int copy_to_user(void *udst, const void *src, size_t len)
{
    const uint64_t va = (uint64_t)(uintptr_t)udst;

    if (!user_range_ok(va, len)) {
        UA_COUNT(range_refused);
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    return __user_copy_out(user_va_nospec(va, len), src, len) == 0 ? 0 : -1;
}

long strncpy_from_user(char *dst, const char *usrc, size_t max)
{
    const uint64_t va = (uint64_t)(uintptr_t)usrc;

    /* The string may end before va + max does, so only its first byte must
     * be inside the window; the count is cut at the window's end. */
    if (!user_range_ok(va, 1)) {
        UA_COUNT(range_refused);
        return -1;
    }
    const uint64_t room = USER_VA_LIMIT - va;
    const bool cut = max > room;
    long n = __user_strncpy_in(dst, user_va_nospec(va, 1), cut ? room : max);
    if (n == -2 && cut) {
        UA_COUNT(range_refused);    /* it ran into the end of the window */
        return -1;
    }
    return n;
}

bool user_copy_fixup(struct trap_frame *frame, uint64_t esr, uint64_t far)
{
    /* A data abort taken at the kernel's own level... */
    if (((esr >> 26) & 0x3Fu) != 0x25u) {
        return false;
    }
    /* ...that the page tables raised: translation (0b0001xx), access flag
     * (0b0010xx) or permission (0b0011xx). An external abort or any other
     * status in a copy routine is a kernel or hardware fault and stays one. */
    const uint32_t fsc = (uint32_t)esr & 0x3Cu;
    if (fsc != 0x04u && fsc != 0x08u && fsc != 0x0Cu) {
        return false;
    }
    for (const struct user_copy_extable_entry *e = user_copy_extable;
         e < user_copy_extable_end; e++) {
        if (e->insn == frame->elr) {
            frame->elr = e->fixup;
#if defined(ENABLE_BOOT_TESTS)
            __atomic_store_n(&ua_stats.last_esr, esr, __ATOMIC_RELAXED);
            __atomic_store_n(&ua_stats.last_far, far, __ATOMIC_RELAXED);
            {
                const uint32_t cpu = cpu_id();
                if (cpu < MAX_CPUS) {
                    __atomic_store_n(&uaccess_test_fault_spsr[cpu], frame->spsr,
                                     __ATOMIC_RELAXED);
                }
            }
            UA_COUNT(faults_fixed);
#else
            (void)far;
#endif
            return true;
        }
    }
    return false;
}
