/*
 * nospec.h - bounds that also hold under speculation (ADR 0019 section 1, #1673).
 *
 * A bounds check is a conditional branch, and a core may run past a
 * mispredicted one. If the code behind it indexes a table with a value a
 * process chose, the out-of-range load happens speculatively and can leave a
 * trace in the cache (Spectre variant 1). The mask below is computed from the
 * comparison without a branch, and CSDB keeps the core from using a predicted
 * value of it, so a misspeculated index is 0 and not the process's value.
 *
 * Rule: every index that comes from a process (a system call number, and from
 * stage 1 part (c) on a handle index) is masked after its bounds check, with
 * array_index_nospec(), before it is used to address memory.
 *
 * x86-64 has no user mode in SLM-OS. The helper exists there so that shared
 * code compiles; it uses the same branch-free comparison.
 */

#ifndef NOSPEC_H
#define NOSPEC_H

#include <stdint.h>

/* All ones if idx < size, else 0, also on a misspeculated path. */
static inline __attribute__((always_inline))
uint64_t array_index_mask_nospec(uint64_t idx, uint64_t size)
{
    uint64_t mask;
#if defined(__aarch64__)
    __asm__ volatile(
        "cmp  %1, %2\n"
        "sbc  %0, xzr, xzr\n"
        "hint #20\n"                /* CSDB */
        : "=r"(mask) : "r"(idx), "r"(size) : "cc");
#elif defined(__x86_64__)
    __asm__ volatile(
        "cmp  %2, %1\n"
        "sbb  %0, %0\n"
        : "=r"(mask) : "r"(idx), "r"(size) : "cc");
#else
    mask = idx < size ? ~(uint64_t)0 : 0;
#endif
    return mask;
}

/*
 * idx if idx < size, else 0. The caller has already checked idx < size and
 * refused the call otherwise; this makes the same true of what a
 * misspeculated path can load with.
 */
static inline __attribute__((always_inline))
uint64_t array_index_nospec(uint64_t idx, uint64_t size)
{
    return idx & array_index_mask_nospec(idx, size);
}

#endif /* NOSPEC_H */
