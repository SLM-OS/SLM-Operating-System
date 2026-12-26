/*
 * kprintf.c - Kernel printf implementation
 *
 * Centralized formatting functions for kernel output. Uses the platform-specific
 * UART driver (uart_putc) for actual character output.
 *
 * Architecture: A common format parser (fmt_vprintf) uses an output abstraction
 * (struct fmt_output) with a putc callback. Two backends exist:
 *   - UART backend: writes characters to the hardware UART
 *   - Buffer backend: writes characters to a memory buffer with bounds checking
 *
 * Thread Safety:
 *   uart_puts() and uart_printf() are synchronized with a spinlock to prevent
 *   interleaved output from multiple CPUs. Use the _unlocked variants for
 *   panic handlers or very early boot before the lock is safe.
 */

#include "kprintf.h"
#include "kprintf_float.h"
#include "uart.h"
#include "spinlock.h"
#include "string.h"
#include "fault_dump.h"
#include "lockdep_gpu_uart.h"
#include "smp.h"
#include <stdbool.h>
#include <stdint.h>

/* UART lock for thread-safe printf: a cacheable spinlock with IRQ
 * save/restore on every platform. It is a real cross-CPU lock once
 * vmm_init sets spinlock_hw_enabled (barrier only before that, when only
 * CPU 0 runs), so secondary CPUs may print. During a fault dump
 * (fault_dump.h) the dumping CPU skips it and holds it for the dump's
 * length, and an ordinary printer stops waiting for it once the dump's
 * holder has printed nothing for FAULT_DUMP_STALL_MS. */
static DEFINE_SPINLOCK(uart_lock);
/* The CPU that holds it (id + 1), 0 for none. Written by the holder only,
 * with IRQs masked, so a CPU always reads its own id or another value. */
static volatile uint32_t uart_lock_owner;

static inline bool uart_lock_try(void)
{
    if (!spin_trylock(&uart_lock)) {
        return false;
    }
    uart_lock_owner = cpu_id() + 1u;
    return true;
}

static inline void uart_lock_drop(void)
{
    uart_lock_owner = 0;
    spin_unlock(&uart_lock);
}

static irq_flags_t uart_lock_ordinary(bool *held);

#define UART_LOCK_IRQSAVE() \
    bool _uart_held; \
    irq_flags_t _uart_flags = uart_lock_ordinary(&_uart_held)

#define UART_UNLOCK_IRQRESTORE() \
    do { \
        if (_uart_held) { \
            uart_lock_drop(); \
        } \
        irq_restore(_uart_flags); \
    } while (0)

/* Every character the kprintf layer prints goes through here, so a CPU
 * inside a fault dump gets its "[cpuN] " line prefix on every path. */
static inline void kputc(char c)
{
    if (fault_dump_cpus != 0) {
        fault_dump_putc(c);
    } else {
        uart_putc(c);
    }
}

/* Hold the UART lock for the length of a fault dump. IRQs are already
 * masked. Gives up after wait_ticks of the counter (or if the counter
 * stops moving), so a holder that faulted cannot block the dump.
 * uart_lock_release_mine() gives the lock back when the dump ends, also
 * when this CPU had it from the print that faulted: the CPU halts next, so
 * that print never does. */
bool uart_lock_try_hold(uint64_t wait_ticks, uint64_t (*now)(void));
void uart_lock_release_mine(void);

bool uart_lock_try_hold(uint64_t wait_ticks, uint64_t (*now)(void))
{
    if (uart_lock_owner == cpu_id() + 1u) {
        return true;    /* this CPU faulted while printing */
    }
    const uint64_t t0 = now();
    uint64_t last = t0;
    uint32_t frozen = 0;
    for (;;) {
        if (uart_lock_try()) {
            return true;
        }
        const uint64_t t = now();
        if (t - t0 >= wait_ticks) {
            return false;
        }
        if (t == last) {
            if (++frozen >= 1000000u) {
                return false;
            }
        } else {
            frozen = 0;
            last = t;
        }
    }
}

void uart_lock_release_mine(void)
{
    if (uart_lock_owner == cpu_id() + 1u) {
        uart_lock_drop();
    }
}

/* Test hook: is the UART lock held right now (by anyone)? */
bool uart_lock_is_held(void);
bool uart_lock_is_held(void)
{
    return spin_is_locked(&uart_lock) != 0;
}

/* Take the UART lock for an ordinary print. With no fault dump in
 * progress this waits as long as it takes, like spin_lock_irqsave. While
 * a dump is in progress:
 *   - the dumping CPU does not take it (its dump may hold it);
 *   - any other CPU waits only while the dump's holder keeps printing: a
 *     holder that stopped mid-dump (hung, or parked without ending the
 *     dump) would otherwise hold the lock for good, and every CPU's next
 *     print would spin forever with IRQs masked. After
 *     FAULT_DUMP_STALL_MS of silence the print goes out without the lock.
 * *held says whether the lock was taken. */
static irq_flags_t uart_lock_ordinary(bool *held)
{
    irq_flags_t flags = irq_save();
    if (fault_dump_cpus == 0) {
        /* The loop below is a blocking acquisition: give it spin_lock's
         * order and recursion checks (#1365; empty with LOCKDEP=OFF). */
        lockdep_spin_wait(&uart_lock);
    }
    for (;;) {
        if (fault_dump_cpus != 0) {
            if (fault_dump_this_cpu() || fault_dump_holder_silent()) {
                *held = false;
                return flags;
            }
        }
        if (uart_lock_try()) {
            *held = true;
            return flags;
        }
#if defined(PLATFORM_X86_64)
        __asm__ volatile("pause" ::: "memory");
#else
        __asm__ volatile("yield" ::: "memory");
#endif
    }
}

/* ========================================================================
 * Output Abstraction
 * ======================================================================== */

/*
 * Output abstraction for format functions.
 *
 * The putc callback writes a single character to the output target.
 * For UART output, it calls uart_putc directly.
 * For buffer output, it writes to the buffer with bounds checking.
 *
 * The crlf flag controls \n -> \r\n conversion for bare text and %s output.
 * This is enabled for UART (terminal needs \r\n) but not for buffer output.
 */
struct fmt_output {
    void (*putc)(struct fmt_output *out, char c);
    char *buf;      /* For buffer output: current write position */
    size_t pos;     /* For buffer output: space remaining (including null) */
    size_t size;    /* For buffer output: original buffer size */
    int count;      /* Total characters written (or that would be written) */
    int crlf;       /* Convert \n to \r\n in bare text and %s output */
};

/* UART backend: write character to hardware UART */
static void uart_out_putc(struct fmt_output *out, char c)
{
    kputc(c);
    out->count++;
}

/* Buffer backend: write character to buffer with bounds checking */
static void buf_out_putc(struct fmt_output *out, char c)
{
    out->count++;
    if (out->pos > 1) {
        *out->buf++ = c;
        out->pos--;
    }
}

/* Initialize output for UART */
static struct fmt_output fmt_output_uart(void)
{
    struct fmt_output out;
    out.putc = uart_out_putc;
    out.buf = NULL;
    out.pos = 0;
    out.size = 0;
    out.count = 0;
    out.crlf = 1;
    return out;
}

/* Initialize output for buffer */
static struct fmt_output fmt_output_buf(char *buf, size_t size)
{
    struct fmt_output out;
    out.putc = buf_out_putc;
    out.buf = buf;
    out.pos = size;
    out.size = size;
    out.count = 0;
    out.crlf = 0;
    return out;
}

/* ========================================================================
 * String Output Functions
 * ======================================================================== */

/*
 * Send a null-terminated string (unlocked version).
 * Use for panic handlers or very early boot.
 * Converts \n to \r\n for proper terminal display.
 */
static void puts_raw(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            kputc('\r');
        }
        kputc(*s++);
    }
}

/* Each public print entry point below tells the LOCKDEP check
 * (lockdep_gpu_uart.h) about the print, once, with its caller's address;
 * internal calls between them go through the _raw helpers so a print is
 * not counted twice. Without CONFIG_LOCKDEP the note is nothing. */
void uart_puts_unlocked(const char *s)
{
    LOCKDEP_GPU_UART_NOTE(s, 0);
    puts_raw(s);
}

/*
 * Send a null-terminated string (synchronized).
 * Acquires lock to prevent interleaved output from multiple CPUs.
 * Converts \n to \r\n for proper terminal display.
 */
void uart_puts(const char *s)
{
    LOCKDEP_GPU_UART_NOTE(s, 0);
    UART_LOCK_IRQSAVE();
    puts_raw(s);
    UART_UNLOCK_IRQRESTORE();
}

/* ========================================================================
 * Common Format Helpers
 * ======================================================================== */

/* Helper: output padding characters */
static void fmt_padding(struct fmt_output *out, char pad_char, int count)
{
    while (count-- > 0) {
        out->putc(out, pad_char);
    }
}

/* Helper: output a single character with width (no \r\n conversion for %c) */
static void fmt_char_width(struct fmt_output *out, char c, int width,
                           int left_justify)
{
    int pad = width > 1 ? width - 1 : 0;

    if (!left_justify && pad > 0) {
        fmt_padding(out, ' ', pad);
    }
    out->putc(out, c);
    if (left_justify && pad > 0) {
        fmt_padding(out, ' ', pad);
    }
}

/* Helper: output a string with width (\r\n conversion if crlf flag is set).
 * `precision` follows C99/C11 rules for %s: -1 means "no precision given,
 * print the full NUL-terminated string"; >= 0 means "print at most
 * `precision` bytes, regardless of NUL termination". This matters for
 * fixed-width device fields (e.g. board_name[32]) that may not be
 * NUL-terminated. */
static void fmt_string_width(struct fmt_output *out, const char *s, int width,
                             int precision, int left_justify)
{
    int len;
    if (precision >= 0) {
        /* Bounded scan: stop at NUL or at `precision` bytes, whichever
         * comes first. */
        len = 0;
        while (len < precision && s[len] != '\0') len++;
    } else {
        len = (int)strlen(s);
    }
    int pad = width > len ? width - len : 0;

    if (!left_justify && pad > 0) {
        fmt_padding(out, ' ', pad);
    }
    for (int i = 0; i < len; i++) {
        if (out->crlf && s[i] == '\n') {
            out->putc(out, '\r');
        }
        out->putc(out, s[i]);
    }
    if (left_justify && pad > 0) {
        fmt_padding(out, ' ', pad);
    }
}

/* Helper: format unsigned integer to temp buffer, return digit count */
static int fmt_format_unsigned(char *buf, uint64_t value, int base,
                               int uppercase)
{
    char *p = buf + 23;  /* Work backwards from end */
    const char *digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    int len = 0;

    *p = '\0';

    if (value == 0) {
        *--p = '0';
        len = 1;
    } else {
        while (value > 0) {
            *--p = digits[value % base];
            value /= base;
            len++;
        }
    }

    /* Move to start of buffer */
    for (int i = 0; i < len; i++) {
        buf[i] = p[i];
    }
    buf[len] = '\0';
    return len;
}

/* Helper: output a string from a temp buffer (no \r\n conversion needed) */
static void fmt_puts_raw(struct fmt_output *out, const char *s)
{
    while (*s) {
        out->putc(out, *s++);
    }
}

/* Helper: output unsigned integer with width and flags */
static void fmt_unsigned_width(struct fmt_output *out, uint64_t value,
                               int base, int uppercase, int width,
                               int left_justify, int zero_pad)
{
    char buf[24];
    int len = fmt_format_unsigned(buf, value, base, uppercase);
    int pad = width > len ? width - len : 0;
    char pad_char = zero_pad ? '0' : ' ';

    if (!left_justify && pad > 0) {
        fmt_padding(out, pad_char, pad);
    }
    fmt_puts_raw(out, buf);
    if (left_justify && pad > 0) {
        fmt_padding(out, ' ', pad);  /* Always space-pad on right */
    }
}

/* Helper: output signed integer with width and flags */
static void fmt_signed_width(struct fmt_output *out, int64_t value,
                             int base, int width, int left_justify,
                             int zero_pad)
{
    char buf[24];
    int negative = value < 0;
    uint64_t abs_val = negative ? (uint64_t)(-value) : (uint64_t)value;
    int len = fmt_format_unsigned(buf, abs_val, base, 0);
    int total_len = len + (negative ? 1 : 0);
    int pad = width > total_len ? width - total_len : 0;

    if (!left_justify) {
        if (zero_pad) {
            /* Sign before zeros */
            if (negative) {
                out->putc(out, '-');
            }
            fmt_padding(out, '0', pad);
        } else {
            /* Spaces before sign */
            fmt_padding(out, ' ', pad);
            if (negative) {
                out->putc(out, '-');
            }
        }
    } else {
        if (negative) {
            out->putc(out, '-');
        }
    }

    fmt_puts_raw(out, buf);

    if (left_justify && pad > 0) {
        fmt_padding(out, ' ', pad);
    }
}

/* ========================================================================
 * Common Format Parser
 * ======================================================================== */

/*
 * Common formatted output with va_list and output abstraction.
 *
 * Supported format: %[flags][width][.precision][length]specifier
 *   Flags:      - (left-justify), 0 (zero-pad)
 *   Width:      minimum field width (decimal number)
 *   Precision:  `.N` decimal digits — affects %f / %F / %e / %E / %g / %G;
 *               ignored for the integer / string specifiers.
 *   Length:     l (long), ll (long long), z (size_t) — collapses to 64-bit
 *               on both kernel targets.
 *   Specifiers: c, s, d, i, u, x, X, p, %, f, F, e, E, g, G.
 *
 * Bare text characters (outside format specifiers) get \r\n conversion
 * when out->crlf is set (UART output). %s strings also get conversion.
 * %c does NOT get \r\n conversion (preserving existing behavior).
 *
 * Float formatting is freestanding (no libc / libm) and uses '.' as the
 * decimal — no locale plumbing. NaN renders as "nan"/"NAN", ±Inf as
 * "inf"/"INF" matching the case of the conversion letter.
 */
static void fmt_vprintf(struct fmt_output *out, const char *fmt, va_list args_in)
{
    /* Work on a local copy so `&args` below is a real `va_list *` on
     * every ABI. On x86-64 `va_list` is an array of one `__va_list_tag`,
     * so a va_list *parameter* decays to `__va_list_tag *`, and taking
     * its address yields a pointer to that pointer, not to the tag.
     * Passing `(va_list *)&args_in` to kprintf_float_emit made x86
     * va_arg(double) read garbage (#237). */
    va_list args;
    va_copy(args, args_in);

    while (*fmt) {
        if (*fmt != '%') {
            if (out->crlf && *fmt == '\n') {
                out->putc(out, '\r');
            }
            out->putc(out, *fmt++);
            continue;
        }

        fmt++;  /* Skip '%' */

        /* Parse flags */
        int left_justify = 0;
        int zero_pad = 0;
        while (*fmt == '-' || *fmt == '0') {
            if (*fmt == '-') left_justify = 1;
            if (*fmt == '0') zero_pad = 1;
            fmt++;
        }
        /* Left-justify overrides zero-pad */
        if (left_justify) zero_pad = 0;

        /* Parse width */
        int width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        /* Parse precision (`.N` or `.*`). -1 means "default for the
         * conversion" (e.g., 6 decimals for %f). 0 is a real value
         * (no fractional part for %f). Float specifiers honor this
         * for fractional digits; %s honors it as a max-bytes cap
         * (useful for fixed-width non-NUL-terminated device fields).
         * %d/%i/%u/%x ignore it for now. */
        int precision = -1;
        if (*fmt == '.') {
            fmt++;
            if (*fmt == '*') {
                precision = va_arg(args, int);
                fmt++;
                /* Negative precision per C99 = "as if precision were
                 * omitted" — undo the `.*` we just parsed. */
                if (precision < 0) precision = -1;
            } else {
                precision = 0;
                while (*fmt >= '0' && *fmt <= '9') {
                    precision = precision * 10 + (*fmt - '0');
                    fmt++;
                }
            }
        }

        /* Parse length modifier. Accept one *or two* 'l's so that %llu /
         * %lld / %llx parse as 64-bit (and don't fall through to the
         * default-case "print literally" path, which previously made
         * `netstat` and other %llu callers print "%lu" + "lu" verbatim).
         * On both kernel targets (aarch64-elf, x86_64-elf) `long` and
         * `long long` are 64-bit, so collapsing them is correct.
         * `z` accepts size_t for the same reason.
         *
         * The flag is named for what it controls — extracting a 64-bit
         * va_arg — rather than the literal `l` modifier, because three
         * paths (%l, %ll, %z) feed into it. */
        int arg_is_64bit = 0;
        if (*fmt == 'l') {
            arg_is_64bit = 1;
            fmt++;
            if (*fmt == 'l') fmt++;  /* consume the second l of `%ll<spec>` */
        } else if (*fmt == 'z') {
            arg_is_64bit = (sizeof(size_t) == sizeof(uint64_t));
            fmt++;
        }

        /* Handle specifier */
        switch (*fmt) {
        case 'c':
            fmt_char_width(out, (char)va_arg(args, int), width, left_justify);
            break;

        case 's': {
            const char *s = va_arg(args, const char *);
            if (s == NULL) s = "(null)";
            fmt_string_width(out, s, width, precision, left_justify);
            break;
        }

        case 'd':
        case 'i':
            if (arg_is_64bit) {
                fmt_signed_width(out, va_arg(args, int64_t), 10, width,
                                 left_justify, zero_pad);
            } else {
                fmt_signed_width(out, va_arg(args, int32_t), 10, width,
                                 left_justify, zero_pad);
            }
            break;

        case 'u':
            if (arg_is_64bit) {
                fmt_unsigned_width(out, va_arg(args, uint64_t), 10, 0,
                                   width, left_justify, zero_pad);
            } else {
                fmt_unsigned_width(out, va_arg(args, uint32_t), 10, 0,
                                   width, left_justify, zero_pad);
            }
            break;

        case 'x':
            if (arg_is_64bit) {
                fmt_unsigned_width(out, va_arg(args, uint64_t), 16, 0,
                                   width, left_justify, zero_pad);
            } else {
                fmt_unsigned_width(out, va_arg(args, uint32_t), 16, 0,
                                   width, left_justify, zero_pad);
            }
            break;

        case 'X':
            if (arg_is_64bit) {
                fmt_unsigned_width(out, va_arg(args, uint64_t), 16, 1,
                                   width, left_justify, zero_pad);
            } else {
                fmt_unsigned_width(out, va_arg(args, uint32_t), 16, 1,
                                   width, left_justify, zero_pad);
            }
            break;

        case 'p':
            out->putc(out, '0');
            out->putc(out, 'x');
            /* Pointers: use width-2 to account for "0x" prefix */
            fmt_unsigned_width(out, (uint64_t)(uintptr_t)va_arg(args, void *),
                               16, 0, width > 2 ? width - 2 : 0,
                               left_justify, zero_pad);
            break;

        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
            /* Float formatting lives in kprintf_float.c, compiled
             * without -mgeneral-regs-only so it can do real `double`
             * arithmetic. We pass our va_list by pointer and let it
             * pull the FP arg off the variadic ABI's FP slot —
             * kprintf.c itself never references `double`.
             *
             * `arg_is_64bit` is parsed from the `l` / `ll` / `z`
             * length modifiers above; for the float specifiers C99
             * defines `L` (long double) and `l` is meaningless. Our
             * helper always reads `double`, so any `l`/`ll`/`z`
             * modifier on a float specifier is a no-op and we
             * deliberately drop the flag. `L` (long double) is
             * NOT supported and would silently format as double —
             * acceptable for our use because the kernel never
             * passes long double anyway, but worth flagging
             * explicitly so a future caller doesn't assume it
             * works. */
            (void)arg_is_64bit;
            /* `args` is the local copy made at function entry, so its
             * address is a genuine `va_list *` on both AArch64 (struct)
             * and x86-64 (array of one `__va_list_tag`). */
            kprintf_float_emit(out, precision, *fmt,
                               width, left_justify, zero_pad,
                               &args);
            break;

        case '%':
            out->putc(out, '%');
            break;

        case '\0':
            /* Trailing % at end of format string */
            va_end(args);
            return;

        default:
            /* Unknown format, print literally */
            out->putc(out, '%');
            out->putc(out, *fmt);
            break;
        }

        fmt++;
    }

    va_end(args);
}

/* ========================================================================
 * Public API - Printf Functions
 * ======================================================================== */

/*
 * Formatted output with va_list.
 *
 * Supported format: %[flags][width][length]specifier
 *   Flags:  - (left-justify), 0 (zero-pad)
 *   Width:  minimum field width (decimal number)
 *   Length: l (long)
 *   Specifiers: c, s, d, i, u, x, X, p, %
 */
static int vprintf_raw(const char *fmt, va_list args)
{
    struct fmt_output out = fmt_output_uart();
    fmt_vprintf(&out, fmt, args);
    return out.count;
}

int uart_vprintf(const char *fmt, va_list args)
{
    LOCKDEP_GPU_UART_NOTE(fmt, 0);
    return vprintf_raw(fmt, args);
}

/*
 * Formatted output (unlocked version).
 * Use for panic handlers or very early boot.
 */
int uart_printf_unlocked(const char *fmt, ...)
{
    va_list args;
    int count;

    LOCKDEP_GPU_UART_NOTE(fmt, 0);
    va_start(args, fmt);
    count = vprintf_raw(fmt, args);
    va_end(args);

    return count;
}

/*
 * Formatted output (synchronized).
 * Acquires lock to prevent interleaved output from multiple CPUs.
 */
int uart_printf(const char *fmt, ...)
{
    va_list args;
    int count;

    LOCKDEP_GPU_UART_NOTE(fmt, 0);
    UART_LOCK_IRQSAVE();
    va_start(args, fmt);
    count = vprintf_raw(fmt, args);
    va_end(args);
    UART_UNLOCK_IRQRESTORE();

    return count;
}

/* ========================================================================
 * Public API - snprintf Functions
 * ======================================================================== */

/*
 * Formatted output to buffer with va_list.
 *
 * Supported format: %[flags][width][length]specifier
 *   Flags:  - (left-justify), 0 (zero-pad)
 *   Width:  minimum field width (decimal number)
 *   Length: l (long)
 *   Specifiers: c, s, d, i, u, x, X, p, %
 */
int uart_vsnprintf(char *buf, size_t size, const char *fmt, va_list args)
{
    if (!buf || size == 0) {
        return -1;
    }

    struct fmt_output out = fmt_output_buf(buf, size);
    fmt_vprintf(&out, fmt, args);

    /* Always null-terminate. The size==0 case is rejected up-front,
     * so the second branch unconditionally has size > 0; drop the
     * redundant `else if (size > 0)` guard. */
    if (out.pos > 0) {
        *out.buf = '\0';
    } else {
        buf[size - 1] = '\0';
    }

    /* out.count is an int; if a pathological format drove it past INT_MAX it
     * would have wrapped to negative. Clamp so callers never see a negative
     * length. __INT_MAX__ is a GCC built-in so this works in the -nostdinc
     * integrated x86 build without pulling in <limits.h>. */
    if (out.count < 0) {
        return __INT_MAX__;
    }
    return out.count;
}

/*
 * Formatted output to buffer.
 */
int uart_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    int count;

    va_start(args, fmt);
    count = uart_vsnprintf(buf, size, fmt, args);
    va_end(args);

    return count;
}
