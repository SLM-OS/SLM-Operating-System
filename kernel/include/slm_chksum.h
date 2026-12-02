/*
 * Network checksum and copy routines (#25), kernel/net/slm_chksum.c.
 *
 * slm_chksum is lwIP's LWIP_CHKSUM and slm_memcpy its MEMCPY/SMEMCPY
 * (lwipopts.h). Tests: kernel/tests/test_tcp_paws.c.
 */
#ifndef SLM_CHKSUM_H
#define SLM_CHKSUM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Host-order, non-inverted ones'-complement sum, as lwip_standard_chksum
 * returns it. slm_chksum dispatches to the fast or the reference routine. */
uint16_t slm_chksum(const void *dataptr, int len);
uint16_t slm_chksum_ref(const void *dataptr, int len);    /* lwIP algorithm 2 */
uint16_t slm_chksum_fast(const void *dataptr, int len);   /* 64-bit words */
void slm_chksum_set_fast(bool fast);
bool slm_chksum_get_fast(void);

/* RAM-to-RAM copy in 8-byte words (never MMIO); with fast off it is the
 * kernel memcpy. */
void *slm_memcpy(void *dst, const void *src, size_t n);
void slm_memcpy_set_fast(bool fast);
bool slm_memcpy_get_fast(void);

#endif /* SLM_CHKSUM_H */
