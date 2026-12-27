/*
 * test_wolf_heap.c — dedicated wolfssl heap regression coverage.
 *
 * `kernel/net/ssh/wolf_heap.c` is the 48 MB PMM-backed allocator
 * behind wolfssl's XMALLOC / XFREE / XREALLOC. The freelist-with-
 * magic-stamp design ports from `lua_stubs.c`'s allocator and adds
 * a double-free guard introduced during the #916 review.
 *
 * The init path (`pmm_alloc_pages(12288)` for 48 MB) only runs once
 * per boot; the test suite reuses whatever state the daemon (or a
 * prior test) has already left behind. Allocations made here are
 * released before each test returns so a long sequence of tests
 * doesn't drift the heap toward exhaustion.
 *
 * Gated on NET_SSHD (the daemon owns the heap; the placeholder
 * typedef in the !NET_SSHD branch keeps -Wpedantic happy).
 */

#if defined(NET_SSHD)

#include "wolf_heap.h"
#include "uart.h"
#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static void test_alloc_returns_writable_pointer(void)
{
    uint8_t *p = wolf_heap_alloc(256);
    TEST_ASSERT_NOT_NULL(p);
    /* Write a pattern + read it back — confirms the returned region
     * is actually writable kernel memory, not a stale stamp. */
    for (size_t i = 0; i < 256; i++) {
        p[i] = (uint8_t)(i ^ 0xA5u);
    }
    for (size_t i = 0; i < 256; i++) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(i ^ 0xA5u), p[i]);
    }
    wolf_heap_free(p);
}

static void test_alloc_zero_returns_null(void)
{
    /* Matches malloc(0) semantics: returns NULL rather than handing
     * out a header-only block. */
    void *p = wolf_heap_alloc(0);
    TEST_ASSERT_NULL(p);
}

static void test_alignment_is_at_least_16(void)
{
    /* wolfcrypt's SIMD-y paths assume 16-byte alignment; the
     * allocator's `align_up(n)` should ensure every returned pointer
     * satisfies that. */
    void *a = wolf_heap_alloc(1);
    void *b = wolf_heap_alloc(17);
    void *c = wolf_heap_alloc(257);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_EQUAL_UINT(0, (uintptr_t)a & 0xFu);
    TEST_ASSERT_EQUAL_UINT(0, (uintptr_t)b & 0xFu);
    TEST_ASSERT_EQUAL_UINT(0, (uintptr_t)c & 0xFu);
    wolf_heap_free(a);
    wolf_heap_free(b);
    wolf_heap_free(c);
}

static void test_free_null_is_safe(void)
{
    /* malloc.h convention. Catches a buggy guard that fires only on
     * non-NULL paths. */
    wolf_heap_free(NULL);
    TEST_PASS();
}

static void test_realloc_null_acts_as_alloc(void)
{
    void *p = wolf_heap_realloc(NULL, 128);
    TEST_ASSERT_NOT_NULL(p);
    wolf_heap_free(p);
}

static void test_realloc_size_zero_acts_as_free(void)
{
    void *p = wolf_heap_alloc(64);
    TEST_ASSERT_NOT_NULL(p);
    void *r = wolf_heap_realloc(p, 0);
    TEST_ASSERT_NULL(r);
    /* p is freed by the realloc; no further wolf_heap_free needed. */
}

static void test_realloc_shrink_returns_same_block(void)
{
    /* The realloc-shrink path documented in wolf_heap.c keeps the
     * existing block (slack-compact deferred per the #916 review).
     * The user-visible pointer must remain valid and the contents
     * must be preserved up to the new size. */
    uint8_t *p = wolf_heap_alloc(512);
    TEST_ASSERT_NOT_NULL(p);
    for (size_t i = 0; i < 512; i++) {
        p[i] = (uint8_t)i;
    }

    uint8_t *q = wolf_heap_realloc(p, 64);
    TEST_ASSERT_NOT_NULL(q);
    for (size_t i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)i, q[i]);
    }
    wolf_heap_free(q);
}

static void test_realloc_grow_copies_payload(void)
{
    uint8_t *p = wolf_heap_alloc(64);
    TEST_ASSERT_NOT_NULL(p);
    for (size_t i = 0; i < 64; i++) {
        p[i] = (uint8_t)(0xFFu - i);
    }

    uint8_t *q = wolf_heap_realloc(p, 4096);
    TEST_ASSERT_NOT_NULL(q);
    /* The grow path memcpys b->size bytes; the bytes beyond the
     * original 64 are uninitialised so we only check the prefix. */
    for (size_t i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(0xFFu - i), q[i]);
    }
    wolf_heap_free(q);
}

static void test_alloc_after_free_reuses_block(void)
{
    /* The freelist coalesces on free; an immediate same-size alloc
     * after a free should pick the same block back up. This is the
     * "no fragmentation under repeat alloc/free of the same size"
     * invariant — important for wolfssl's per-handshake allocation
     * pattern. */
    void *p = wolf_heap_alloc(128);
    TEST_ASSERT_NOT_NULL(p);
    wolf_heap_free(p);
    void *q = wolf_heap_alloc(128);
    TEST_ASSERT_NOT_NULL(q);
    TEST_ASSERT_EQUAL_PTR(p, q);
    wolf_heap_free(q);
}

static void test_many_small_alloc_free_roundtrip(void)
{
    /* Stress the freelist's split+merge logic. 64 allocations,
     * release in reverse order, allocate again — the heap should
     * end in the same coalesced state. */
    void *blocks[64];
    for (size_t i = 0; i < 64; i++) {
        blocks[i] = wolf_heap_alloc(64);
        TEST_ASSERT_NOT_NULL(blocks[i]);
    }
    for (size_t i = 64; i > 0; i--) {
        wolf_heap_free(blocks[i - 1]);
    }
    /* If coalescing is correct, a single 64 * 80B allocation should
     * succeed afterward (covers the slab we just released). */
    size_t round_up = 64u * 80u;
    void *big = wolf_heap_alloc(round_up);
    TEST_ASSERT_NOT_NULL(big);
    wolf_heap_free(big);
}

/*
 * #1838: scrypt's 32 MB buffer must still fit after small blocks have come
 * and gone around earlier ones. With one first-fit list, `during` (a block
 * allocated while a derivation runs) sat above the 32 MB run and `after`
 * (allocated once it was freed) at its start, so the next 32 MB request
 * failed with the heap nearly empty; the client was then told the password
 * was wrong. Large requests have their own region now.
 */
static void test_large_block_fits_after_small_blocks_come_and_go(void)
{
    const size_t kdf = 32u * 1024u * 1024u;   /* 128 * r * N, N=2^15 r=8 */
    void *first = wolf_heap_alloc(kdf);
    TEST_ASSERT_NOT_NULL(first);
    void *during = wolf_heap_alloc(4096);
    TEST_ASSERT_NOT_NULL(during);
    wolf_heap_free(first);
    void *after = wolf_heap_alloc(4096);
    TEST_ASSERT_NOT_NULL(after);

    void *second = wolf_heap_alloc(kdf);
    uart_printf("  32 MB again with two 4 KB blocks live: %s\n",
                second != NULL ? "fits" : "does not fit");
    wolf_heap_free(second);
    wolf_heap_free(during);
    wolf_heap_free(after);
    TEST_ASSERT_NOT_NULL_MESSAGE(second,
        "no 32 MB block although only 8 KB of the heap is in use");
}

/* A second large block still gets memory when the first holds the large
 * region (16 MB fits nowhere else; 8 MB does), and a small request is never
 * placed in the large region. */
static void test_large_request_falls_back_small_one_does_not(void)
{
    void *kdf = wolf_heap_alloc(32u * 1024u * 1024u);
    TEST_ASSERT_NOT_NULL(kdf);
    void *other = wolf_heap_alloc(8u * 1024u * 1024u);
    TEST_ASSERT_NOT_NULL(other);
    wolf_heap_free(other);
    wolf_heap_free(kdf);

    uint8_t *large = wolf_heap_alloc(1024u * 1024u);
    uint8_t *small = wolf_heap_alloc(1024u * 1024u - 16u);
    TEST_ASSERT_NOT_NULL(large);
    TEST_ASSERT_NOT_NULL(small);
    /* The large region is the first 32 MB + 4 KB of the heap. */
    bool apart = small > large &&
                 (size_t)(small - large) >= 32u * 1024u * 1024u;
    wolf_heap_free(large);
    wolf_heap_free(small);
    TEST_ASSERT_TRUE_MESSAGE(apart,
        "a request under 1 MB was placed in the large-block region");
}

/* The large region is the first 32 MB + 4 KB of the heap; `base` is a block
 * known to lie in it. */
static bool in_large_region_of(const uint8_t *base, const uint8_t *p)
{
    return p >= base && (size_t)(p - base) < 32u * 1024u * 1024u;
}

/*
 * The boundary between small and large is the size asked for, not the size
 * after rounding up to 16 bytes: 1 MB - 1 (which rounds up to 1 MB) and
 * 1 MB - 15 are small, 1 MB is large. And a large block that realloc makes
 * small does not stay in the large region.
 */
static void test_large_region_boundary_is_the_requested_size(void)
{
    const size_t mb = 1024u * 1024u;
    uint8_t *large = wolf_heap_alloc(mb);
    uint8_t *one_less = wolf_heap_alloc(mb - 1u);
    uint8_t *fifteen_less = wolf_heap_alloc(mb - 15u);
    TEST_ASSERT_NOT_NULL(large);
    TEST_ASSERT_NOT_NULL(one_less);
    TEST_ASSERT_NOT_NULL(fifteen_less);
    bool one_less_small = !in_large_region_of(large, one_less);
    bool fifteen_less_small = !in_large_region_of(large, fifteen_less);

    /* A 2 MB block (large), filled, shrunk to 4 KB. */
    uint8_t *big = wolf_heap_alloc(2u * mb);
    TEST_ASSERT_NOT_NULL(big);
    bool big_large = in_large_region_of(large, big);
    for (size_t i = 0; i < 4096u; i++) {
        big[i] = (uint8_t)(i * 7u + 3u);
    }
    uint8_t *shrunk = wolf_heap_realloc(big, 4096u);
    TEST_ASSERT_NOT_NULL(shrunk);
    bool shrunk_small = !in_large_region_of(large, shrunk);
    bool kept = true;
    for (size_t i = 0; i < 4096u; i++) {
        kept = kept && shrunk[i] == (uint8_t)(i * 7u + 3u);
    }
    /* Shrunk but still large: stays where it is. */
    uint8_t *big2 = wolf_heap_alloc(4u * mb);
    TEST_ASSERT_NOT_NULL(big2);
    uint8_t *still = wolf_heap_realloc(big2, 2u * mb);

    uart_printf("  1 MB - 1 small: %d, 1 MB - 15 small: %d, 2 MB large: %d, "
                "shrunk to 4 KB small: %d (bytes kept: %d), 4 MB shrunk to "
                "2 MB in place: %d\n", (int)one_less_small,
                (int)fifteen_less_small, (int)big_large, (int)shrunk_small,
                (int)kept, (int)(still == big2));
    wolf_heap_free(still);
    wolf_heap_free(shrunk);
    wolf_heap_free(fifteen_less);
    wolf_heap_free(one_less);
    wolf_heap_free(large);
    TEST_ASSERT_TRUE_MESSAGE(one_less_small,
        "a request of 1 MB - 1 was placed in the large-block region");
    TEST_ASSERT_TRUE_MESSAGE(fifteen_less_small,
        "a request of 1 MB - 15 was placed in the large-block region");
    TEST_ASSERT_TRUE(big_large);
    TEST_ASSERT_TRUE_MESSAGE(shrunk_small,
        "a large block shrunk to 4 KB stayed in the large-block region");
    TEST_ASSERT_TRUE(kept);
    TEST_ASSERT_TRUE(still == big2);
}

/*
 * A large block that realloc makes small has to leave the large region,
 * and the region for small blocks may have no room for it. The call then
 * fails and leaves the block as it was. It used to "succeed" in place: a
 * block of a few KB then sat in the run scrypt needs, and every 32 MB
 * request failed until its owner freed it. Here the caller of the failed
 * call still holds a large block, as it did before the call; once it frees
 * the block the 32 MB request fits.
 */
static void test_shrink_that_cannot_leave_the_large_region_fails(void)
{
    const size_t mb = 1024u * 1024u;
    static void *held[160];
    unsigned n = 0;

    uint8_t *big = wolf_heap_alloc(2u * mb);
    TEST_ASSERT_NOT_NULL(big);
    for (size_t i = 0; i < 4096u; i++) {
        big[i] = (uint8_t)(i * 5u + 1u);
    }
    /* Take the whole region for small blocks, largest pieces first. */
    for (size_t size = mb - 16u; size >= 16u; size /= 2u) {
        void *p;
        while (n < 160u && (p = wolf_heap_alloc(size)) != NULL) {
            held[n++] = p;
        }
    }
    void *more = wolf_heap_alloc(4096u);    /* what the shrink will need */
    bool small_full = (more == NULL);
    wolf_heap_free(more);

    uint8_t *shrunk = wolf_heap_realloc(big, 4096u);
    bool kept = true;
    for (size_t i = 0; i < 4096u; i++) {
        kept = kept && big[i] == (uint8_t)(i * 5u + 1u);
    }
    /* The block is still the caller's 2 MB block: all of it can be used. */
    if (shrunk == NULL) {
        big[2u * mb - 1u] = 0x5Au;
    }
    /* The caller gives up, as after any realloc that fails. */
    wolf_heap_free(shrunk != NULL ? shrunk : big);
    void *kdf = wolf_heap_alloc(32u * mb);
    bool kdf_fits = (kdf != NULL);
    wolf_heap_free(kdf);

    /* With room for small blocks again the same shrink moves the block. */
    for (unsigned i = 0; i < n; i++) {
        wolf_heap_free(held[i]);
    }
    uint8_t *big2 = wolf_heap_alloc(2u * mb);
    TEST_ASSERT_NOT_NULL(big2);
    uint8_t *moved = wolf_heap_realloc(big2, 4096u);
    bool moved_out = (moved != NULL) && !in_large_region_of(big2, moved);
    wolf_heap_free(moved != NULL ? moved : big2);

    uart_printf("  small-block region full (%u blocks held, 4 KB more "
                "refused: %d): shrink of a 2 MB block to 4 KB %s, bytes kept "
                "%d; 32 MB after its owner freed it: %s; the same shrink "
                "with room again moved the block out: %d\n", n,
                (int)small_full,
                shrunk == NULL ? "failed" : "returned a block", (int)kept,
                kdf_fits ? "fits" : "does not fit", (int)moved_out);
    TEST_ASSERT_TRUE(small_full);
    TEST_ASSERT_TRUE_MESSAGE(shrunk == NULL,
        "a large block was made small inside the large-block region");
    TEST_ASSERT_TRUE(kept);
    TEST_ASSERT_TRUE(kdf_fits);
    TEST_ASSERT_TRUE(moved_out);
}

/*
 * wolf_heap_free_owner() (#1918) finds an owner's blocks in both regions
 * (#1838): a session killed inside a wolfSSH call during its password check
 * can own a large block, and one left behind keeps the large region from
 * the next scrypt for the rest of the boot. A block of another owner, and
 * one without an owner, stay.
 */
static void test_free_owner_frees_large_region_blocks_too(void)
{
    const uint16_t owner = (uint16_t)WOLF_HEAP_OWNERS;
    const size_t used0 = wolf_heap_used_for_test();

    uint8_t *mine_not = wolf_heap_alloc(2u * 1024u * 1024u);    /* no owner */
    wolf_heap_own_begin(owner);
    uint8_t *large = wolf_heap_alloc(2u * 1024u * 1024u);
    uint8_t *small = wolf_heap_alloc(256u);
    wolf_heap_own_end(owner);
    const bool got = mine_not != NULL && large != NULL && small != NULL;
    const bool large_is_large = got && in_large_region_of(mine_not, large);
    const size_t used_held = wolf_heap_used_for_test();

    wolf_heap_free_owner(owner);
    const size_t used_after = wolf_heap_used_for_test();
    /* The large region has room again: 29 MB fit beside the 2 MB block
     * without an owner only if the owner's 2 MB are gone (the region is
     * 32 MB + 4 KB, and the rest of the heap is too small for 29 MB). */
    void *kdf = wolf_heap_alloc(29u * 1024u * 1024u);
    const bool kdf_fits = (kdf != NULL);
    wolf_heap_free(kdf);
    wolf_heap_free(mine_not);
    if (used_after != used_held - (2u * 1024u * 1024u + 256u)) {
        /* Not freed by owner: give the blocks back for the next tests. */
        if (used_after == used_held) {
            wolf_heap_free(large);
            wolf_heap_free(small);
        } else if (used_after == used_held - 256u) {
            wolf_heap_free(large);
        }
    }
    const size_t used_end = wolf_heap_used_for_test();

    uart_printf("  free_owner: in use %u -> %u with a 2 MB and a 256 B block "
                "of the owner and a 2 MB block of none -> %u after "
                "free_owner; large block in the large region %d\n",
                (unsigned)used0, (unsigned)used_held, (unsigned)used_after,
                (int)large_is_large);
    TEST_ASSERT_TRUE(got);
    TEST_ASSERT_TRUE_MESSAGE(large_is_large,
        "the owner's 2 MB block was not placed in the large region");
    TEST_ASSERT_TRUE_MESSAGE(
        used_after == used_held - (2u * 1024u * 1024u + 256u),
        "free_owner did not free exactly the owner's blocks in both regions");
    TEST_ASSERT_TRUE(kdf_fits);
    TEST_ASSERT_TRUE(used_end == used0);
}

static void test_realloc_of_non_wolf_pointer_returns_null(void)
{
    /* The magic-stamp check in wolf_heap_realloc rejects pointers
     * the wolf heap didn't issue. Stamp a deliberately-bad magic at
     * the location the function will probe (one struct-wolf-block
     * before the user pointer), and confirm the function returns
     * NULL without touching anything else.
     *
     * `_Alignas(16)` matches wolf_heap's alignment guarantee so the
     * dereference at `fake.pad - sizeof(struct wolf_block)` lands
     * on the header we control instead of straddling object
     * boundaries. The header layout — `uint32_t magic` first — is
     * pinned in wolf_heap.c; if that ever changes, the static_assert
     * inside that file's struct definition would fire first. */
    static struct {
        uint32_t magic;
        uint32_t is_free;
        size_t   size;
        void    *prev;
        void    *next;
        _Alignas(16) uint8_t pad[64];
    } fake = {
        .magic = 0xBADBADBAu,   /* known-bad, distinct from WOLF_HEAP_MAGIC */
    };

    void *r = wolf_heap_realloc(fake.pad, 64);
    TEST_ASSERT_NULL(r);
    /* The bogus pointer wasn't accepted; the magic field is still
     * the bad value we stamped (the function logged the violation
     * but didn't mutate). */
    TEST_ASSERT_EQUAL_UINT32(0xBADBADBAu, fake.magic);
}

int test_suite_wolf_heap(void)
{
    UnityBegin("wolf_heap (dedicated wolfssl allocator)");

    RUN_TEST(test_alloc_returns_writable_pointer);
    RUN_TEST(test_alloc_zero_returns_null);
    RUN_TEST(test_alignment_is_at_least_16);
    RUN_TEST(test_free_null_is_safe);
    RUN_TEST(test_realloc_null_acts_as_alloc);
    RUN_TEST(test_realloc_size_zero_acts_as_free);
    RUN_TEST(test_realloc_shrink_returns_same_block);
    RUN_TEST(test_realloc_grow_copies_payload);
    RUN_TEST(test_alloc_after_free_reuses_block);
    RUN_TEST(test_many_small_alloc_free_roundtrip);
    RUN_TEST(test_large_block_fits_after_small_blocks_come_and_go);
    RUN_TEST(test_large_request_falls_back_small_one_does_not);
    RUN_TEST(test_large_region_boundary_is_the_requested_size);
    RUN_TEST(test_shrink_that_cannot_leave_the_large_region_fails);
    RUN_TEST(test_free_owner_frees_large_region_blocks_too);
    RUN_TEST(test_realloc_of_non_wolf_pointer_returns_null);

    return UnityEnd();
}

#else  /* !NET_SSHD */

typedef int test_wolf_heap_placeholder_t;

#endif /* NET_SSHD */
