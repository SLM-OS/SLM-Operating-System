/*
 * wolf_heap.c - Dedicated byte-level heap for vendored wolfSSL +
 * wolfSSH.
 *
 * Why a separate heap and not the shared `lua_stubs.c` allocator:
 * scrypt at the OWASP / RFC 7914 floor (N=2^15, r=8, p=1) needs a
 * single 32 MB working buffer per derivation. The lua_stubs heap is
 * 1 MB total — wolfssl's XMALLOC redirected there returns
 * MEMORY_E (-125) and `adduser` / `passwd_set` / `passwd_verify`
 * all fail. Discovered on pi-5-2 during the #199e hardware
 * validation (see PR #918 thread).
 *
 * Dedicating a 48 MB BSS pool to wolfssl gives scrypt its working
 * buffer plus headroom for the smaller per-handshake KEX + cipher
 * + hash + hmac state. Gated on `NET_SSHD` so the kernel image
 * doesn't consume the RAM when the SSH daemon is compiled out.
 *
 * The freelist allocator below is a literal port of the design in
 * `kernel/src/lua_stubs.c::malloc/free` — same magic-stamp header,
 * same forward/back merge on free. The implementation is duplicated
 * rather than refactored because:
 *   1. Sharing would require either re-sizing the lua_stubs pool
 *      (affects every platform's BSS footprint) or refactoring
 *      lua_stubs into a generic allocator the rest of the kernel
 *      reuses (out of scope for #199e).
 *   2. Per-subsystem heap isolation prevents wolfssl fragmentation
 *      from starving Lua and vice versa.
 *
 * Concurrency: one spinlock around alloc/free, IRQ-disabled. All
 * SSH-side callers run from task context (the sshd session task
 * during accept / shell, the console shell for adduser/passwd), so
 * the IRQ-disable interval is short relative to scrypt's compute
 * dominance.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wolf_heap.h"

#include "kill_defer.h"
#include "pmm.h"
#include "spinlock.h"
#include "string.h"
#include "task.h"
#include "uart.h"
#include "wolf_heap.h"

/* Sized for scrypt at PASSWD_SCRYPT_LOG2_N=15: 32 MB working
 * buffer + ~16 MB for wolfSSH session state. Allocated
 * lazily from PMM on first use so an `NET_SSHD=ON` build that
 * never calls into wolfssl (e.g. operator never runs `sshd start`
 * + `adduser`) doesn't consume the RAM, and so the kernel image
 * stays under the platform linker caps.
 *
 * 48 MB ÷ 4 KB = 12288 pages. That's order=14 in the buddy
 * allocator. Pi 5 / Jetson / x86-64 all have GB-scale PMM
 * regions; QEMU's 1 GB build has ~700 MB of usable PMM after
 * model memory, comfortably accommodating the request. */
#define WOLF_HEAP_SIZE   (48u * 1024u * 1024u)
#define WOLF_HEAP_PAGES  (WOLF_HEAP_SIZE / 4096u)

/* Two regions, each with its own block list (#1838).
 *
 * The first WOLF_HEAP_LARGE_SIZE bytes are kept for requests of
 * WOLF_HEAP_LARGE_MIN bytes or more: in practice scrypt's working buffer
 * (32 MB at N=2^15; 1 MB at the N=2^10 that tests use). Everything else
 * (session state, keys, packet buffers) comes from the rest and can never
 * be placed in the first region.
 *
 * With one first-fit list for both, a small block allocated while no
 * derivation ran landed at the start of the 32 MB hole the last one left,
 * and blocks allocated during a derivation landed above it. After a few
 * logins no 32 MB run was left, and a password check failed with MEMORY_E
 * although nothing else was using the memory: measured on jetson-nano-1,
 * 3 guessing clients beside one login, 7 of 80 wrong-password attempts and
 * 1 of 20 right-password logins (docs/evidence/sshd-logins-1838/).
 *
 * A large request that does not fit in its region falls back to the other
 * one; a small request never goes the other way. */
#define WOLF_HEAP_LARGE_SIZE (32u * 1024u * 1024u + 4096u)
#define WOLF_HEAP_LARGE_MIN  (1024u * 1024u)

#define WOLF_HEAP_MAGIC 0x57B10C4Bu   /* "WBlOCK" — used for use-after-
                                       * free / wrong-pool detection. */

struct wolf_block {
    uint32_t           magic;     /* WOLF_HEAP_MAGIC when live */
    uint16_t           is_free;
    uint16_t           owner;     /* wolf_heap_own_begin()'s, or 0 */
    size_t             size;     /* user-visible bytes (excludes header) */
    struct wolf_block *prev;
    struct wolf_block *next;
};

static uint8_t          *g_wolf_heap;
static struct wolf_block *g_large_head;  /* region for large requests */
static struct wolf_block *g_head;        /* everything else */
static bool              g_inited;
static DEFINE_SPINLOCK(g_lock);
/* The task that allocates for owner i + 1 now, or 0. A token names one task
 * for good, so one left by a killed task matches no other. */
static uint64_t          g_owner_task[WOLF_HEAP_OWNERS];

static uint16_t current_owner_locked(void)
{
    const uint64_t self = kill_defer_task_token();
    for (uint16_t i = 0; self != KILL_DEFER_NO_TASK && i < WOLF_HEAP_OWNERS; i++) {
        if (g_owner_task[i] == self) {
            return (uint16_t)(i + 1u);
        }
    }
    return 0;
}

static bool wolf_heap_init_locked(void)
{
    if (g_inited) return true;
    g_wolf_heap = (uint8_t *)pmm_alloc_pages(WOLF_HEAP_PAGES);
    if (g_wolf_heap == NULL) {
        uart_printf("[WOLFHEAP] pmm_alloc_pages(%u) failed — "
                    "SSH crypto operations will fail with MEMORY_E\r\n",
                    (unsigned)WOLF_HEAP_PAGES);
        return false;
    }
    /* The two lists are never linked to each other, so a free never
     * merges a block across the boundary. */
    g_large_head = (struct wolf_block *)g_wolf_heap;
    g_large_head->magic   = WOLF_HEAP_MAGIC;
    g_large_head->is_free = 1u;
    g_large_head->size    = WOLF_HEAP_LARGE_SIZE - sizeof(struct wolf_block);
    g_large_head->prev    = NULL;
    g_large_head->next    = NULL;
    g_head = (struct wolf_block *)(g_wolf_heap + WOLF_HEAP_LARGE_SIZE);
    g_head->magic   = WOLF_HEAP_MAGIC;
    g_head->is_free = 1u;
    g_head->size    = WOLF_HEAP_SIZE - WOLF_HEAP_LARGE_SIZE
                      - sizeof(struct wolf_block);
    g_head->prev    = NULL;
    g_head->next    = NULL;
    g_inited        = true;
    uart_printf("[WOLFHEAP] %u MB wolfssl heap online at %p\r\n",
                (unsigned)(WOLF_HEAP_SIZE / (1024u * 1024u)),
                (void *)g_wolf_heap);
    return true;
}

/* Round up to 16 bytes so the returned pointer is 16-byte aligned
 * (wolfcrypt SIMD-y paths assume it). */
static size_t align_up(size_t n)
{
    return (n + 15u) & ~(size_t)15u;
}

/* First fit in one region's list; `size` is already aligned. */
static void *alloc_from(struct wolf_block *head, size_t size)
{
    struct wolf_block *b = head;
    while (b != NULL) {
        if (b->is_free && b->size >= size) {
            /* Split if the slack would hold another header + 16 B
             * payload — otherwise hand over the whole block. */
            if (b->size >= size + sizeof(struct wolf_block) + 16u) {
                struct wolf_block *rest = (struct wolf_block *)
                    ((uint8_t *)b + sizeof(struct wolf_block) + size);
                rest->magic   = WOLF_HEAP_MAGIC;
                rest->is_free = 1u;
                rest->size    = b->size - size - sizeof(struct wolf_block);
                rest->prev    = b;
                rest->next    = b->next;
                if (b->next) b->next->prev = rest;
                b->next       = rest;
                b->size       = size;
            }
            b->is_free = 0u;
            b->owner = current_owner_locked();
            return (void *)((uint8_t *)b + sizeof(struct wolf_block));
        }
        b = b->next;
    }
    return NULL;   /* OOM */
}

#if defined(ENABLE_BOOT_TESTS)
/* Tests: the requests of one task, in order, and one of them refused. */
#define WOLF_HEAP_TEST_SIZES 16u
static const struct task *g_test_task;
static uint32_t           g_test_fail_nth;   /* 1-based; 0: none */
static uint32_t           g_test_seen;
static size_t             g_test_sizes[WOLF_HEAP_TEST_SIZES];

/* True if this request is the one the test wants refused. g_lock held. */
static bool test_refuses_locked(size_t size)
{
    if (g_test_task == NULL || g_test_task != task_current()) return false;
    if (g_test_seen < WOLF_HEAP_TEST_SIZES) {
        g_test_sizes[g_test_seen] = size;
    }
    g_test_seen++;
    return g_test_seen == g_test_fail_nth;
}

void wolf_heap_test_watch(const struct task *t, uint32_t fail_nth)
{
    irq_flags_t flags = spin_lock_irqsave(&g_lock);
    g_test_task     = t;
    g_test_fail_nth = fail_nth;
    g_test_seen     = 0u;
    spin_unlock_irqrestore(&g_lock, flags);
}

uint32_t wolf_heap_test_seen(size_t *sizes, uint32_t cap)
{
    irq_flags_t flags = spin_lock_irqsave(&g_lock);
    uint32_t n = g_test_seen;
    for (uint32_t i = 0; i < n && i < cap && i < WOLF_HEAP_TEST_SIZES; i++) {
        sizes[i] = g_test_sizes[i];
    }
    spin_unlock_irqrestore(&g_lock, flags);
    return n;
}
#endif

static void *alloc_locked(size_t size)
{
    if (!g_inited && !wolf_heap_init_locked()) return NULL;
    if (size == 0u) return NULL;
#if defined(ENABLE_BOOT_TESTS)
    if (test_refuses_locked(size)) return NULL;
#endif
    /* By the size asked for, before rounding: a request of 1 to 15 bytes
     * under WOLF_HEAP_LARGE_MIN rounds up to it and is still a small one. */
    const bool large = (size >= WOLF_HEAP_LARGE_MIN);
    size = align_up(size);

    if (!large) {
        return alloc_from(g_head, size);
    }
    void *p = alloc_from(g_large_head, size);
    return (p != NULL) ? p : alloc_from(g_head, size);
}

/* Whether a live block lies in the region kept for large requests. */
static bool in_large_region(const struct wolf_block *b)
{
    return (const uint8_t *)b < g_wolf_heap + WOLF_HEAP_LARGE_SIZE;
}

static void free_locked(void *p)
{
    if (p == NULL) return;
    struct wolf_block *b = (struct wolf_block *)
        ((uint8_t *)p - sizeof(struct wolf_block));
    if (b->magic != WOLF_HEAP_MAGIC) {
        uart_printf("[WOLFHEAP] free of non-wolf-heap pointer %p (magic=0x%x)\r\n",
                    p, (unsigned)b->magic);
        return;
    }
    /* Double-free detection: the header carries WOLF_HEAP_MAGIC even
     * after the first free (the freelist treats it as a sentinel), so
     * the magic check above passes. Without this guard a second free
     * would re-merge with already-merged neighbours and corrupt the
     * freelist, potentially aliasing one wolfssl allocation onto
     * another's working buffer — a key-material leak vector. */
    if (b->is_free) {
        uart_printf("[WOLFHEAP] double-free at %p\r\n", p);
        return;
    }
    b->is_free = 1u;

    /* Merge with successor + predecessor where possible. */
    if (b->next && b->next->is_free) {
        b->size += sizeof(struct wolf_block) + b->next->size;
        b->next = b->next->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && b->prev->is_free) {
        b->prev->size += sizeof(struct wolf_block) + b->size;
        b->prev->next = b->next;
        if (b->next) b->next->prev = b->prev;
    }
}

void *wolf_heap_alloc(size_t size)
{
    irq_flags_t flags = spin_lock_irqsave(&g_lock);
    void *p = alloc_locked(size);
    spin_unlock_irqrestore(&g_lock, flags);
    return p;
}

size_t wolf_heap_used_for_test(void)
{
    size_t used = 0;
    irq_flags_t flags = spin_lock_irqsave(&g_lock);
    /* Both regions (#1838): the one for large requests, then the rest. */
    for (const struct wolf_block *b = g_large_head; b != NULL; b = b->next) {
        used += b->is_free ? 0u : b->size;
    }
    for (const struct wolf_block *b = g_head; b != NULL; b = b->next) {
        used += b->is_free ? 0u : b->size;
    }
    spin_unlock_irqrestore(&g_lock, flags);
    return used;
}

void wolf_heap_free(void *p)
{
    irq_flags_t flags = spin_lock_irqsave(&g_lock);
    free_locked(p);
    spin_unlock_irqrestore(&g_lock, flags);
}

static void set_owner_task(uint16_t owner, uint64_t token)
{
    if (owner == 0u || owner > WOLF_HEAP_OWNERS) return;
    irq_flags_t flags = spin_lock_irqsave(&g_lock);
    g_owner_task[owner - 1u] = token;
    spin_unlock_irqrestore(&g_lock, flags);
}

void wolf_heap_own_begin(uint16_t owner)
{
    set_owner_task(owner, kill_defer_task_token());
}

void wolf_heap_own_end(uint16_t owner)
{
    set_owner_task(owner, 0u);
}

void wolf_heap_free_owner(uint16_t owner)
{
    if (owner == 0u) return;
    wolf_heap_own_end(owner);
    for (;;) {
        irq_flags_t flags = spin_lock_irqsave(&g_lock);
        /* Both regions (#1838): scrypt's buffer is in the large one. */
        struct wolf_block *b = g_large_head;
        while (b != NULL && (b->is_free || b->owner != owner)) {
            b = b->next;
        }
        for (struct wolf_block *s = g_head; b == NULL && s != NULL; s = s->next) {
            if (!s->is_free && s->owner == owner) b = s;
        }
        spin_unlock_irqrestore(&g_lock, flags);
        if (b == NULL) return;
        /* Keys, or up to 32 MB of a password hash: wiped without the lock.
         * The block is live and its owner is gone, so it stays as it is. */
        void *p = (uint8_t *)b + sizeof(struct wolf_block);
        secure_zero(p, b->size);
        wolf_heap_free(p);
    }
}

void *wolf_heap_realloc(void *p, size_t size)
{
    if (p == NULL)  return wolf_heap_alloc(size);
    if (size == 0u) { wolf_heap_free(p); return NULL; }

    irq_flags_t flags = spin_lock_irqsave(&g_lock);
    struct wolf_block *b = (struct wolf_block *)
        ((uint8_t *)p - sizeof(struct wolf_block));
    if (b->magic != WOLF_HEAP_MAGIC) {
        spin_unlock_irqrestore(&g_lock, flags);
        uart_printf("[WOLFHEAP] realloc of non-wolf-heap pointer %p\r\n", p);
        return NULL;
    }

    /* In-place shrink/keep is fine, except for a block in the large region
     * that becomes a small one: left there it would be a small block in
     * the run scrypt needs, and every password check would fail for want
     * of memory until its owner freed it. It moves to the other region.
     * If that has no room the call fails: NULL, the block untouched and
     * still its old size, as after any realloc that fails, so the caller
     * reports no memory and the large region keeps no small block. */
    if (b->size >= size) {
        if (size < WOLF_HEAP_LARGE_MIN && in_large_region(b)) {
            void *moved = alloc_from(g_head, align_up(size));
            if (moved != NULL) {
                memcpy(moved, p, size);
                free_locked(p);
            }
            p = moved;
        }
        spin_unlock_irqrestore(&g_lock, flags);
        return p;
    }

    /* Grow: allocate fresh, copy, free old. */
    void *np = alloc_locked(size);
    if (np != NULL) {
        memcpy(np, p, b->size);
        free_locked(p);
    }
    spin_unlock_irqrestore(&g_lock, flags);
    return np;
}
