/*
 * wipe_witness.h - Wipe a secret-bearing scratch area, and let a test
 *                  kernel see that it happened (#1400 review round 2, C4).
 *
 * A function that copies key or password-hash material into its own stack
 * frame (a file buffer, a parsed entry, a hash context) calls
 * wipe_scratch() on that area on every way out. It is secure_zero(), so
 * the optimiser cannot drop the stores.
 *
 * A stack frame is gone when the function returns, so a test cannot look
 * at it afterwards. In a test kernel (ENABLE_BOOT_TESTS) wipe_scratch()
 * therefore reports each wipe to a witness, which reads the area back at
 * that moment: it counts the calls and the bytes that were not zero. A
 * test compares the call count before and after one operation with the
 * number of areas that operation must wipe on the path taken, and checks
 * that no byte was left. A return path that skips its wipe changes the
 * count; a wipe that does not clear the area changes the byte count.
 * Production images have no witness: wipe_scratch() is secure_zero().
 */
#ifndef WIPE_WITNESS_H
#define WIPE_WITNESS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(ENABLE_BOOT_TESTS)
/* Defined in kernel/src/string.c. */
void wipe_witness_note(const void *p, size_t n);
/* Wipes reported since boot, and bytes found non-zero by them. */
uint32_t wipe_witness_calls(void);
uint32_t wipe_witness_dirty(void);
#else
static inline void wipe_witness_note(const void *p, size_t n)
{
    (void)p;
    (void)n;
}
#endif

static inline void wipe_scratch(void *p, size_t n)
{
    secure_zero(p, n);
    wipe_witness_note(p, n);
}

#endif /* WIPE_WITNESS_H */
