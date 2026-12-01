/*
 * Internet checksum for lwIP (#25), LWIP_CHKSUM in lwipopts.h.
 *
 * Since the RTL8168 driver offloads only the IP-header checksum, lwIP
 * verifies every received TCP/UDP payload in software on CPU 0, the same
 * CPU that copies frames out of the RX ring. lwIP's default routine
 * (LWIP_CHKSUM_ALGORITHM 2) adds 16-bit words one at a time; this one adds
 * aligned 64-bit words as two 32-bit halves into a 64-bit accumulator,
 * four words per iteration, and folds at the end. The result is the same
 * value: the host-order, non-inverted ones'-complement sum lwIP expects
 * (byte-swapped when the buffer starts at an odd address, as lwIP's
 * routines do). `net chksum ref` switches back to a copy of lwIP's
 * algorithm 2 at run time for A/B measurement; test_slm_chksum.c checks
 * the two agree on every length and alignment.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

uint16_t slm_chksum(const void *dataptr, int len);
uint16_t slm_chksum_ref(const void *dataptr, int len);
uint16_t slm_chksum_fast(const void *dataptr, int len);
void slm_chksum_set_fast(bool fast);
bool slm_chksum_get_fast(void);

static volatile bool use_fast = true;

void slm_chksum_set_fast(bool fast)
{
    use_fast = fast;
}

bool slm_chksum_get_fast(void)
{
    return use_fast;
}

static uint32_t fold32(uint32_t s)
{
    return (s >> 16) + (s & 0xFFFFu);
}

/* lwIP's LWIP_CHKSUM_ALGORITHM 2 (inet_chksum.c), unchanged in effect. */
uint16_t slm_chksum_ref(const void *dataptr, int len)
{
    const uint8_t *pb = (const uint8_t *)dataptr;
    uint16_t t = 0;
    uint32_t sum = 0;
    int odd = (int)((uintptr_t)pb & 1u);

    if (odd && len > 0) {
        ((uint8_t *)&t)[1] = *pb++;
        len--;
    }
    while (len > 1) {
        uint16_t w;
        __builtin_memcpy(&w, pb, 2);
        sum += w;
        pb += 2;
        len -= 2;
    }
    if (len > 0) {
        ((uint8_t *)&t)[0] = *pb;
    }
    sum += t;
    sum = fold32(sum);
    sum = fold32(sum);
    if (odd) {
        sum = ((sum & 0xFFu) << 8) | ((sum >> 8) & 0xFFu);
    }
    return (uint16_t)sum;
}

static inline uint64_t halves(uint64_t w)
{
    return (w & 0xFFFFFFFFu) + (w >> 32);
}

uint16_t slm_chksum_fast(const void *dataptr, int len)
{
    const uint8_t *pb = (const uint8_t *)dataptr;
    uint16_t t = 0;
    uint64_t sum = 0;
    int odd = (int)((uintptr_t)pb & 1u);

    if (odd && len > 0) {
        ((uint8_t *)&t)[1] = *pb++;
        len--;
    }
    /* 2-byte aligned now; walk 16-bit words up to an 8-byte boundary. */
    while (len > 1 && ((uintptr_t)pb & 7u) != 0) {
        uint16_t w;
        __builtin_memcpy(&w, pb, 2);
        sum += w;
        pb += 2;
        len -= 2;
    }
    while (len >= 32) {
        uint64_t a, b, c, d;
        __builtin_memcpy(&a, pb, 8);
        __builtin_memcpy(&b, pb + 8, 8);
        __builtin_memcpy(&c, pb + 16, 8);
        __builtin_memcpy(&d, pb + 24, 8);
        sum += halves(a) + halves(b) + halves(c) + halves(d);
        pb += 32;
        len -= 32;
    }
    while (len >= 8) {
        uint64_t a;
        __builtin_memcpy(&a, pb, 8);
        sum += halves(a);
        pb += 8;
        len -= 8;
    }
    while (len > 1) {
        uint16_t w;
        __builtin_memcpy(&w, pb, 2);
        sum += w;
        pb += 2;
        len -= 2;
    }
    if (len > 0) {
        ((uint8_t *)&t)[0] = *pb;
    }
    sum += t;
    /* Fold 64 -> 32 -> 16; ones'-complement sums are fold-invariant. */
    sum = (sum & 0xFFFFFFFFu) + (sum >> 32);
    sum = (sum & 0xFFFFFFFFu) + (sum >> 32);
    uint32_t s = fold32((uint32_t)sum);
    s = fold32(s);
    if (odd) {
        s = ((s & 0xFFu) << 8) | ((s >> 8) & 0xFFu);
    }
    return (uint16_t)s;
}

uint16_t slm_chksum(const void *dataptr, int len)
{
    return use_fast ? slm_chksum_fast(dataptr, len) : slm_chksum_ref(dataptr, len);
}

/*
 * Copy for network buffers in RAM (#25): lwIP's MEMCPY/SMEMCPY (pbuf_take,
 * pbuf_copy_partial, segment copies) and the bulk store. The kernel's
 * memcpy() (kernel/src/string.c) copies a byte at a time; this one moves
 * 8-byte words (four per iteration) with possibly unaligned loads and
 * stores, which is fine on Normal memory but must never be used on
 * Device (MMIO) mappings. `net memcpy byte` switches back to memcpy for
 * A/B measurement.
 */
static volatile bool use_fast_copy = true;

void slm_memcpy_set_fast(bool fast);
bool slm_memcpy_get_fast(void);
void *slm_memcpy(void *dst, const void *src, size_t n);

void slm_memcpy_set_fast(bool fast)
{
    use_fast_copy = fast;
}

bool slm_memcpy_get_fast(void)
{
    return use_fast_copy;
}

void *slm_memcpy(void *dst, const void *src, size_t n)
{
    if (!use_fast_copy) {
        return memcpy(dst, src, n);
    }
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n >= 32) {
        uint64_t a, b, c, e;
        __builtin_memcpy(&a, s, 8);
        __builtin_memcpy(&b, s + 8, 8);
        __builtin_memcpy(&c, s + 16, 8);
        __builtin_memcpy(&e, s + 24, 8);
        __builtin_memcpy(d, &a, 8);
        __builtin_memcpy(d + 8, &b, 8);
        __builtin_memcpy(d + 16, &c, 8);
        __builtin_memcpy(d + 24, &e, 8);
        d += 32;
        s += 32;
        n -= 32;
    }
    while (n >= 8) {
        uint64_t a;
        __builtin_memcpy(&a, s, 8);
        __builtin_memcpy(d, &a, 8);
        d += 8;
        s += 8;
        n -= 8;
    }
    while (n > 0) {
        *d++ = *s++;
        n--;
    }
    return dst;
}
