/*
 * lockdep_gpu_uart.c - LOCKDEP: UART output under g_gpu_dispatch_lock
 *
 * See kernel/include/lockdep_gpu_uart.h. Compiled to nothing without
 * CONFIG_LOCKDEP.
 */

#include "lockdep_gpu_uart.h"

#ifdef CONFIG_LOCKDEP

#include "fault_dump.h"
#include "kprintf.h"
#include "smp.h"

#define NO_OWNER (-1)

/* CPU holding g_gpu_dispatch_lock, or NO_OWNER. Written only by the
 * holder, with the lock held and IRQs masked; read by every print. Only
 * the holder can find its own id here, so a relaxed load is enough: a
 * CPU that is not the holder sees NO_OWNER or another CPU's id. */
static int32_t g_owner = NO_OWNER;

/* The record of the current hold (and of try-lock holds not yet
 * reported). Written by the holder under the lock. */
static struct lockdep_gpu_uart_report g_pending;

static uint32_t g_total;      /* prints counted since boot */
static uint32_t g_reports;    /* report lines printed since boot */
static struct lockdep_gpu_uart_report g_last;

void lockdep_gpu_uart_acquired(void)
{
    __atomic_store_n(&g_owner, (int32_t)cpu_id(), __ATOMIC_RELAXED);
}

void lockdep_gpu_uart_releasing_keep(void)
{
    __atomic_store_n(&g_owner, NO_OWNER, __ATOMIC_RELAXED);
}

bool lockdep_gpu_uart_releasing(struct lockdep_gpu_uart_report *out)
{
    __atomic_store_n(&g_owner, NO_OWNER, __ATOMIC_RELAXED);
    if (g_pending.prints == 0) {
        return false;
    }
    *out = g_pending;
    out->total = __atomic_load_n(&g_total, __ATOMIC_RELAXED);
    g_pending.prints = 0;
    return true;
}

void lockdep_gpu_uart_report(const struct lockdep_gpu_uart_report *r)
{
    g_last = *r;
    __atomic_add_fetch(&g_reports, 1u, __ATOMIC_RELAXED);
    uart_printf("LOCKDEP: uart-under-gpu-dispatch-lock cpu=%u prints=%u total=%u "
                "site=%p \"%s\"\n",
                (unsigned)r->cpu, (unsigned)r->prints, (unsigned)r->total,
                (void *)r->site, r->text);
}

void lockdep_gpu_uart_note_print(uintptr_t site, const char *text, size_t len)
{
    int32_t owner = __atomic_load_n(&g_owner, __ATOMIC_RELAXED);
    if (owner == NO_OWNER) {
        return;
    }
    if (fault_dump_cpus != 0) {
        return;   /* crash reports print wherever they happen */
    }
    uint32_t me = cpu_id();
    if ((int32_t)me != owner) {
        return;   /* another CPU holds the lock: this print is fine */
    }
    /* This CPU holds the lock, with IRQs masked: g_pending is ours. */
    __atomic_add_fetch(&g_total, 1u, __ATOMIC_RELAXED);
    if (g_pending.prints++ != 0) {
        return;
    }
    g_pending.cpu = me;
    g_pending.site = site;
    size_t n = 0;
    if (text != NULL) {
        size_t cap = len != 0 && len < LOCKDEP_GPU_UART_TEXT - 1
                         ? len : LOCKDEP_GPU_UART_TEXT - 1;
        while (n < cap && text[n] != '\0') {
            char c = text[n];
            g_pending.text[n] = (c == '"') ? '\'' : (c < ' ' || c > '~') ? ' ' : c;
            n++;
        }
    }
    g_pending.text[n] = '\0';
}

uint32_t lockdep_gpu_uart_total(void)
{
    return __atomic_load_n(&g_total, __ATOMIC_RELAXED);
}

uint32_t lockdep_gpu_uart_reports(void)
{
    return __atomic_load_n(&g_reports, __ATOMIC_RELAXED);
}

bool lockdep_gpu_uart_last(struct lockdep_gpu_uart_report *out)
{
    if (lockdep_gpu_uart_reports() == 0) {
        return false;
    }
    *out = g_last;
    return true;
}

#endif /* CONFIG_LOCKDEP */
