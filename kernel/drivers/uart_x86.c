/*
 * uart_x86.c - 16550 UART driver for x86-64
 *
 * Implements the uart.h interface using COM1 (I/O port 0x3F8).
 * Configuration: 115200 baud, 8N1, FIFO enabled.
 */

#include "platform.h"

#if defined(UART_TYPE_16550)

#include <stdbool.h>
#include <stdint.h>
#include "cpuid.h"
#include "input_wait.h"
#include "sched.h"

/* I/O port access */
static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t ret;
    __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

/* 16550 register offsets */
#define UART_RBR    0   /* Receive Buffer (read) */
#define UART_THR    0   /* Transmit Holding (write) */
#define UART_IER    1   /* Interrupt Enable */
#define UART_FCR    2   /* FIFO Control (write) */
#define UART_LCR    3   /* Line Control */
#define UART_MCR    4   /* Modem Control */
#define UART_LSR    5   /* Line Status */
#define UART_DLL    0   /* Divisor Latch Low (DLAB=1) */
#define UART_DLH    1   /* Divisor Latch High (DLAB=1) */

/* Line Status Register bits */
#define LSR_DR      0x01    /* Data Ready */
#define LSR_THRE    0x20    /* Transmit Holding Register Empty */

void uart_init(void)
{
    uint16_t base = (uint16_t)UART_BASE;

    /*
     * x86 `outb` to legacy I/O ports is hardware-serialized — each outb
     * retires before the next is issued. The explicit compiler barriers
     * below (`memory` clobber on an empty asm) exist only to forbid the
     * compiler from reordering these writes relative to each other or
     * to surrounding code. This matters because the sequence is
     * order-dependent: DLAB must be set before writing DLL/DLH, then
     * cleared before writing FCR/MCR.
     */
    outb(base + UART_IER, 0x00);   /* Disable interrupts */
    __asm__ volatile("" ::: "memory");
    outb(base + UART_LCR, 0x80);   /* Enable DLAB */
    __asm__ volatile("" ::: "memory");
    outb(base + UART_DLL, 0x01);   /* Divisor low: 115200 baud */
    __asm__ volatile("" ::: "memory");
    outb(base + UART_DLH, 0x00);   /* Divisor high */
    __asm__ volatile("" ::: "memory");
    outb(base + UART_LCR, 0x03);   /* 8N1, DLAB off */
    __asm__ volatile("" ::: "memory");
    outb(base + UART_FCR, 0xC7);   /* Enable FIFO, clear, 14-byte threshold */
    __asm__ volatile("" ::: "memory");
    outb(base + UART_MCR, 0x0B);   /* DTR + RTS + OUT2 */
}

void uart_putc(char c)
{
    uint16_t base = (uint16_t)UART_BASE;

    while ((inb(base + UART_LSR) & LSR_THRE) == 0) {
        ;
    }
    outb(base + UART_THR, c);
}

/*
 * Receive a single character, waiting until there is one.
 *
 * In a virtual machine the wait yields for a short grace, then sleeps a tick
 * at a time (input_wait.h), so a guest at a quiet prompt does not keep a host
 * core busy; QEMU holds input back while the FIFO is full. A real 16550 does
 * not: its 16 bytes fill in 1.4 ms at 115200 baud and a sleep can last 18 ms,
 * so on hardware the wait only yields.
 */
char uart_getc(void)
{
    uint16_t base = (uint16_t)UART_BASE;

    if ((inb(base + UART_LSR) & LSR_DR) == 0) {
        const bool may_sleep = x86_in_virtual_machine();
        struct input_wait wait = INPUT_WAIT_INIT;
        do {
            if (may_sleep) {
                input_wait_pause(&wait);
            } else {
                yield();
            }
        } while ((inb(base + UART_LSR) & LSR_DR) == 0);
    }
    return (char)inb(base + UART_RBR);
}

int uart_try_getc(void)
{
    uint16_t base = (uint16_t)UART_BASE;
    if ((inb(base + UART_LSR) & LSR_DR) == 0) {
        return -1;
    }
    return (int)inb(base + UART_RBR);
}

#endif /* UART_TYPE_16550 */
