/*
 * wolf_heap.h - Public surface of the dedicated wolfssl heap.
 *
 * See `kernel/net/ssh/wolf_heap.c` for the rationale (scrypt at the
 * RFC 7914 floor needs a 32 MB working buffer that the shared
 * lua_stubs allocator can't satisfy).
 *
 * `wolf_os.c` routes XMALLOC / XFREE / XREALLOC through these.
 * Nothing else in the kernel should call them directly — the wolfssl
 * heap is intentionally isolated from the rest of the kernel's
 * byte-level allocations to keep fragmentation in one subsystem from
 * starving another.
 */

#ifndef SLMOS_WOLF_HEAP_H
#define SLMOS_WOLF_HEAP_H

#include <stddef.h>
#include <stdint.h>

void *wolf_heap_alloc(size_t size);
void  wolf_heap_free(void *p);
void *wolf_heap_realloc(void *p, size_t size);

#if defined(ENABLE_BOOT_TESTS)
#include <stdint.h>
struct task;
/* Tests: watch the requests task `t` makes from now on (wolf_heap_alloc,
 * and a wolf_heap_realloc that needs a new block), and refuse the
 * `fail_nth` of them (1 is the next; 0: none). t == NULL: stop. */
void     wolf_heap_test_watch(const struct task *t, uint32_t fail_nth);
/* How many requests the watched task made, and the sizes of the first
 * `cap` (16 at most are kept). */
uint32_t wolf_heap_test_seen(size_t *sizes, uint32_t cap);
#endif

/* Whose memory it is, for an SSH session killed inside wolfSSH: its object may
 * be half changed, so nothing can walk it to free what it holds (#1802).
 * What the calling task allocates between begin and end belongs to `owner`
 * (1 to WOLF_HEAP_OWNERS); one begin at a time per owner. free_owner() wipes
 * and frees all of it. Only when no task uses it any more; a second run after
 * a kill in the middle finishes the first. */
#define WOLF_HEAP_OWNERS  8u
void  wolf_heap_own_begin(uint16_t owner);
void  wolf_heap_own_end(uint16_t owner);
void  wolf_heap_free_owner(uint16_t owner);

/* Bytes in live blocks, headers not counted. For tests: walks the list. */
size_t wolf_heap_used_for_test(void);

#endif /* SLMOS_WOLF_HEAP_H */
