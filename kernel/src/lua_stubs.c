/**
 * lua_stubs.c - Libc Stub Implementations for Lua
 *
 * Provides minimal implementations of libc functions required by Lua
 * for operation in a freestanding kernel environment.
 *
 * We don't include most system headers because newlib defines things
 * like stdin/stdout/stderr as macros that conflict with our stubs.
 * Instead we provide minimal declarations inline.
 */

/* Safe freestanding headers */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

/* Our kernel headers */
#include "pmm.h"
#include "timer.h"
#include "debug.h"
#include "sched.h"
#include "string.h"  /* Our kernel string functions */
#include "spinlock.h"  /* heap lock for concurrent lua_States (#208) */
#include "lua_slm.h"   /* lua_heap_realloc / lua_heap_free_owner */
#include "shell.h"     /* shell_printf / shell_putc / shell_getc — libc stdout path routes to current session */

/* === CORE-C3 regression guard ==============================================
 * Do NOT redefine these 13 canonical string/mem functions in this file.
 * They live in kernel/src/string.c and are declared in kernel/include/string.h
 * above. Adding a duplicate definition here would create a linker symbol
 * collision (or worse, silently replace the kernel's implementation if the
 * link order changes). lua_stubs.c may define additional helpers that
 * string.c does not (strrchr, strcat, strstr, etc.) — those are fine.
 *
 *   strlen   strcmp   strcpy   strncpy   strchr
 *   strspn   strcspn  strncmp  atoi
 *   memcpy   memset   memcmp   memmove
 * ========================================================================= */

/* Forward declare FILE type for our stubs */
typedef struct __slm_file {
    int fd;
} FILE;

/* Our stdio variables (not macros) */
static FILE stdin_file = {0};
static FILE stdout_file = {1};
static FILE stderr_file = {2};

FILE *__slm_stdin = &stdin_file;
FILE *__slm_stdout = &stdout_file;
FILE *__slm_stderr = &stderr_file;

#if defined(PLATFORM_X86_64)
/* x86-64 ABI: Lua references stdin/stderr/stdout as direct symbols */
FILE *stdin = &stdin_file;
FILE *stdout = &stdout_file;
FILE *stderr = &stderr_file;
#endif

/* Errno storage */
static int __slm_errno = 0;

#if defined(PLATFORM_X86_64)
/* x86-64 glibc ABI: errno accessed via __errno_location() */
int *__errno_location(void) {
    return &__slm_errno;
}
#endif

int *__errno(void) {
    return &__slm_errno;
}

#if defined(PLATFORM_X86_64)
/*
 * x86-64 glibc ABI: ctype macros (isspace, isdigit, etc.) use __ctype_b_loc().
 * Provide a static ctype table compatible with the glibc classification bits.
 */
static const unsigned short __ctype_table[384] = {
    /* -128 to -1: all zero (non-ASCII) */
    [128 + 0] = 0x0200,   /* \0: cntrl */
    [128 + 9] = 0x2001,   /* \t: space|blank */
    [128 + 10] = 0x2000,  /* \n: space */
    [128 + 11] = 0x2000,  /* \v: space */
    [128 + 12] = 0x2000,  /* \f: space */
    [128 + 13] = 0x2000,  /* \r: space */
    [128 + 32] = 0x2001,  /* ' ': space|blank */
    /* '0'-'9': digit|xdigit */
    [128 + '0'] = 0x0808, [128 + '1'] = 0x0808, [128 + '2'] = 0x0808,
    [128 + '3'] = 0x0808, [128 + '4'] = 0x0808, [128 + '5'] = 0x0808,
    [128 + '6'] = 0x0808, [128 + '7'] = 0x0808, [128 + '8'] = 0x0808,
    [128 + '9'] = 0x0808,
    /* 'A'-'F': upper|xdigit|alpha */
    [128 + 'A'] = 0x0508, [128 + 'B'] = 0x0508, [128 + 'C'] = 0x0508,
    [128 + 'D'] = 0x0508, [128 + 'E'] = 0x0508, [128 + 'F'] = 0x0508,
    /* 'G'-'Z': upper|alpha */
    [128 + 'G'] = 0x0500, [128 + 'H'] = 0x0500, [128 + 'I'] = 0x0500,
    [128 + 'J'] = 0x0500, [128 + 'K'] = 0x0500, [128 + 'L'] = 0x0500,
    [128 + 'M'] = 0x0500, [128 + 'N'] = 0x0500, [128 + 'O'] = 0x0500,
    [128 + 'P'] = 0x0500, [128 + 'Q'] = 0x0500, [128 + 'R'] = 0x0500,
    [128 + 'S'] = 0x0500, [128 + 'T'] = 0x0500, [128 + 'U'] = 0x0500,
    [128 + 'V'] = 0x0500, [128 + 'W'] = 0x0500, [128 + 'X'] = 0x0500,
    [128 + 'Y'] = 0x0500, [128 + 'Z'] = 0x0500,
    /* 'a'-'f': lower|xdigit|alpha */
    [128 + 'a'] = 0x0608, [128 + 'b'] = 0x0608, [128 + 'c'] = 0x0608,
    [128 + 'd'] = 0x0608, [128 + 'e'] = 0x0608, [128 + 'f'] = 0x0608,
    /* 'g'-'z': lower|alpha */
    [128 + 'g'] = 0x0600, [128 + 'h'] = 0x0600, [128 + 'i'] = 0x0600,
    [128 + 'j'] = 0x0600, [128 + 'k'] = 0x0600, [128 + 'l'] = 0x0600,
    [128 + 'm'] = 0x0600, [128 + 'n'] = 0x0600, [128 + 'o'] = 0x0600,
    [128 + 'p'] = 0x0600, [128 + 'q'] = 0x0600, [128 + 'r'] = 0x0600,
    [128 + 's'] = 0x0600, [128 + 't'] = 0x0600, [128 + 'u'] = 0x0600,
    [128 + 'v'] = 0x0600, [128 + 'w'] = 0x0600, [128 + 'x'] = 0x0600,
    [128 + 'y'] = 0x0600, [128 + 'z'] = 0x0600,
};

static const unsigned short *__ctype_ptr = &__ctype_table[128];

const unsigned short **__ctype_b_loc(void) {
    return &__ctype_ptr;
}

/*
 * x86-64 glibc ABI: `toupper(c)` / `tolower(c)` macros expand to
 * `(*__ctype_toupper_loc())[c]` / `(*__ctype_tolower_loc())[c]`. The
 * tables are indexed in [-128, 256), with the returned pointer offset
 * by CTYPE_NEG_OFFSET entries. Lua's lstrlib + lbaselib pull this in
 * for `string.upper`, `string.lower`, and pattern-class matching.
 * Identity outside the letter range, paired conversion for ASCII
 * letters.
 *
 * Concurrency: the lazy init below is safe under SMP via __atomic_
 * builtins. A reader that observes `__ctype_to_inited == true` after
 * an acquire load is guaranteed to see all the table + pointer writes
 * that happened before the matching release store. Two CPUs racing
 * the first call may both run the fill loop — the writes are
 * idempotent, so the worst case is duplicate work, never partial
 * state.
 */
#define CTYPE_TABLE_SIZE 384
#define CTYPE_NEG_OFFSET 128

static int __ctype_toupper_table[CTYPE_TABLE_SIZE];
static int __ctype_tolower_table[CTYPE_TABLE_SIZE];
static const int *__ctype_toupper_ptr;
static const int *__ctype_tolower_ptr;
static bool __ctype_to_inited;

static void __ctype_to_init(void) {
    for (int i = 0; i < CTYPE_TABLE_SIZE; i++) {
        int c = i - CTYPE_NEG_OFFSET;
        __ctype_toupper_table[i] = c;
        __ctype_tolower_table[i] = c;
    }
    for (int c = 'a'; c <= 'z'; c++) {
        __ctype_toupper_table[CTYPE_NEG_OFFSET + c] = c - 32;
    }
    for (int c = 'A'; c <= 'Z'; c++) {
        __ctype_tolower_table[CTYPE_NEG_OFFSET + c] = c + 32;
    }
    __ctype_toupper_ptr = &__ctype_toupper_table[CTYPE_NEG_OFFSET];
    __ctype_tolower_ptr = &__ctype_tolower_table[CTYPE_NEG_OFFSET];
    __atomic_store_n(&__ctype_to_inited, true, __ATOMIC_RELEASE);
}

const int **__ctype_toupper_loc(void) {
    if (!__atomic_load_n(&__ctype_to_inited, __ATOMIC_ACQUIRE)) {
        __ctype_to_init();
    }
    return &__ctype_toupper_ptr;
}

const int **__ctype_tolower_loc(void) {
    if (!__atomic_load_n(&__ctype_to_inited, __ATOMIC_ACQUIRE)) {
        __ctype_to_init();
    }
    return &__ctype_tolower_ptr;
}
#endif

/* Define these so Lua's headers can find them */
#define stdin   __slm_stdin
#define stdout  __slm_stdout
#define stderr  __slm_stderr
#define errno   (*__errno())

#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define BUFSIZ 256
#define CLOCKS_PER_SEC 1000
#define L_tmpnam 20

#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2

/* Signal handling constants */
#define SIG_DFL ((void (*)(int))0)
#define SIG_IGN ((void (*)(int))1)
#define SIG_ERR ((void (*)(int))-1)

/* Time types */
typedef long time_t;
typedef long clock_t;

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
};

/* Locale structure */
struct lconv {
    char *decimal_point;
    char *thousands_sep;
    char *grouping;
    char *int_curr_symbol;
    char *currency_symbol;
    char *mon_decimal_point;
    char *mon_thousands_sep;
    char *mon_grouping;
    char *positive_sign;
    char *negative_sign;
    char int_frac_digits;
    char frac_digits;
    char p_cs_precedes;
    char p_sep_by_space;
    char n_cs_precedes;
    char n_sep_by_space;
    char p_sign_posn;
    char n_sign_posn;
};

#define LC_ALL      0
#define LC_COLLATE  1
#define LC_CTYPE    2
#define LC_MONETARY 3
#define LC_NUMERIC  4
#define LC_TIME     5

/* jmp_buf for setjmp/longjmp (we have assembly implementation)
 * Layout: x19-x28 (10), x29 (1), x30 (1), sp (1), d8-d15 (8), fpcr (1) = 22 values
 * This matches the ARM toolchain's jmp_buf size (176 bytes) */
typedef uint64_t jmp_buf[22];

/* Forward declarations for math functions (they call each other) */
double exp(double x);
double log(double x);
double fabs(double x);
double floor(double x);
double sin(double x);
double cos(double x);

/* vsnprintf from our kernel's kprintf */
int vsnprintf(char *str, size_t size, const char *format, va_list ap);
int snprintf(char *str, size_t size, const char *format, ...);

/* Helper: get milliseconds since boot */
static inline uint64_t get_ms(void) {
    uint64_t count = timer_get_count();
    uint64_t freq = timer_get_frequency();
    return count / (freq / 1000);
}

/* ============================================================================
 * Simple Heap Allocator
 * ============================================================================
 * Uses a dedicated memory region for Lua allocations.
 */

#define LUA_HEAP_SIZE   (1024 * 1024)  /* 1MB heap for Lua */
#define ALIGN_SIZE      16
#define BLOCK_MAGIC     0xABCD1234

/* Block header for tracking allocations */
struct heap_block {
    uint32_t magic;
    uint32_t size;      /* Size of user data (not including header) */
    uint32_t is_free;   /* 1 if free, 0 if allocated */
    uint32_t owner;     /* lua_heap_realloc() tag; LUA_HEAP_NO_OWNER else */
    struct heap_block *next;
    struct heap_block *prev;
};

static uint8_t lua_heap[LUA_HEAP_SIZE] __attribute__((aligned(16)));
static struct heap_block *heap_head = NULL;
static int heap_initialized = 0;

/* Serialize malloc/free/realloc across concurrent lua_States (#208).
 * Before Lua-defined tasks there was exactly one state and the shell
 * task was the only mutator; now a Lua task spawned via slm.task_create
 * runs its own state on another CPU and would otherwise race on heap
 * metadata. IRQ-disabling so we stay safe against an IRQ handler
 * triggering a free() via Rust's deallocator during a critical section. */
static spinlock_t heap_lock;

static void heap_init(void) {
    if (heap_initialized) return;

    heap_head = (struct heap_block *)lua_heap;
    heap_head->magic = BLOCK_MAGIC;
    heap_head->size = LUA_HEAP_SIZE - sizeof(struct heap_block);
    heap_head->is_free = 1;
    heap_head->next = NULL;
    heap_head->prev = NULL;
    heap_initialized = 1;
}

/**
 * Reset the heap to a single free block.
 *
 * Called by lua_slm.c under lua_state_slots_lock when the count of live
 * Lua states reaches 0. A new state is counted under that lock before its
 * first allocation, so nothing of a live state is in the heap here (#1555).
 */
void heap_reset(void) {
    heap_head = (struct heap_block *)lua_heap;
    heap_head->magic = BLOCK_MAGIC;
    heap_head->size = LUA_HEAP_SIZE - sizeof(struct heap_block);
    heap_head->is_free = 1;
    heap_head->next = NULL;
    heap_head->prev = NULL;
    heap_initialized = 1;
}

/* Internal: allocate `size` (aligned) bytes out of the free block `block`,
 * splitting off what is left (caller holds heap_lock). */
static void *heap_take_locked(struct heap_block *block, size_t size,
                              uint32_t owner) {
    size_t min_split_size = size + sizeof(struct heap_block) + ALIGN_SIZE;
    if (block->size >= min_split_size) {
        size_t remaining = block->size - size - sizeof(struct heap_block);
        struct heap_block *new_block = (struct heap_block *)
            ((uint8_t *)block + sizeof(struct heap_block) + size);
        new_block->magic = BLOCK_MAGIC;
        new_block->size = remaining;
        new_block->is_free = 1;
        new_block->owner = LUA_HEAP_NO_OWNER;
        new_block->next = block->next;
        new_block->prev = block;
        if (block->next) block->next->prev = new_block;
        block->next = new_block;
        block->size = size;
    }

    block->is_free = 0;
    block->owner = owner;
    return (void *)((uint8_t *)block + sizeof(struct heap_block));
}

/* Internal: malloc body (caller holds heap_lock). */
static void *malloc_locked(size_t size, uint32_t owner) {
    if (!heap_initialized) heap_init();
    if (size == 0) return NULL;

    size = (size + ALIGN_SIZE - 1) & ~(ALIGN_SIZE - 1);

    struct heap_block *block = heap_head;
    while (block != NULL) {
        if (block->is_free && block->size >= size) {
            return heap_take_locked(block, size, owner);
        }
        block = block->next;
    }

    return NULL;
}

/* Internal: free body (caller holds heap_lock). */
static void free_locked(void *ptr) {
    if (ptr == NULL) return;

    struct heap_block *block = (struct heap_block *)
        ((uint8_t *)ptr - sizeof(struct heap_block));

    if (block->magic != BLOCK_MAGIC) {
        extern int uart_printf(const char *fmt, ...);
        uart_printf("[HEAP] Corruption detected in free() at %p\n", ptr);
        return;
    }

    block->is_free = 1;

    if (block->next && block->next->is_free) {
        block->size += sizeof(struct heap_block) + block->next->size;
        block->next = block->next->next;
        if (block->next) block->next->prev = block;
    }

    if (block->prev && block->prev->is_free) {
        block->prev->size += sizeof(struct heap_block) + block->size;
        block->prev->next = block->next;
        if (block->next) block->next->prev = block->prev;
    }
}

#if defined(ENABLE_BOOT_TESTS)
/* Kernel-test hook (kernel/tests/test_lua_task_kill.c, #1555): bytes in
 * allocated blocks, headers included. Boot-test builds only. */
size_t lua_heap_used_for_test(void) {
    size_t used = 0;
    irq_flags_t flags = spin_lock_irqsave(&heap_lock);
    for (struct heap_block *b = heap_head; b != NULL; b = b->next) {
        if (!b->is_free) used += sizeof(struct heap_block) + b->size;
    }
    spin_unlock_irqrestore(&heap_lock, flags);
    return used;
}

/* Split all free space into blocks of `size` bytes tagged `owner`; returns
 * how many. The longest block list the heap can have, without the quadratic
 * cost of first-fit calls. */
size_t lua_heap_fill_for_test(size_t size, uint32_t owner) {
    size_t n = 0;
    size = (size + ALIGN_SIZE - 1) & ~(size_t)(ALIGN_SIZE - 1);
    irq_flags_t flags = spin_lock_irqsave(&heap_lock);
    if (!heap_initialized) heap_init();
    for (struct heap_block *b = heap_head; b != NULL; b = b->next) {
        if (b->is_free && b->size >= size) {
            (void)heap_take_locked(b, size, owner);
            n++;
        }
    }
    spin_unlock_irqrestore(&heap_lock, flags);
    return n;
}
#endif

/*
 * Free every block tagged `owner`; returns how many. For a Lua state whose
 * task was killed (#1555): Lua cannot close it (the kill can land between an
 * allocation and the store of its pointer, and lua_close() runs script
 * finalizers), so its memory is found by tag instead of through its objects.
 *
 * One pass over the block list under heap_lock, IRQs masked, like a malloc()
 * that finds no fit. The list has at most LUA_HEAP_SIZE / (header + 16) =
 * 21845 blocks, which bounds the time (docs/lua.md, "Memory").
 */
size_t lua_heap_free_owner(uint32_t owner) {
    if (owner == LUA_HEAP_NO_OWNER) return 0;

    size_t freed = 0;
    const void *bad = NULL;
    irq_flags_t flags = spin_lock_irqsave(&heap_lock);
    for (struct heap_block *b = heap_initialized ? heap_head : NULL; b != NULL;
         b = b->next) {
        if (b->magic != BLOCK_MAGIC) {
            bad = b;
            break;
        }
        if (!b->is_free && b->owner == owner) {
            b->is_free = 1;
            freed++;
        }
        if (b->is_free && b->prev && b->prev->is_free) {
            struct heap_block *prev = b->prev;
            prev->size += sizeof(struct heap_block) + b->size;
            prev->next = b->next;
            if (b->next) b->next->prev = prev;
            b = prev;
        }
    }
    spin_unlock_irqrestore(&heap_lock, flags);
    if (bad) {
        extern int uart_printf(const char *fmt, ...);
        uart_printf("[HEAP] Corruption detected at %p freeing owner %u\n",
                    bad, (unsigned)owner);
    }
    return freed;
}

void *malloc(size_t size) {
    irq_flags_t flags = spin_lock_irqsave(&heap_lock);
    void *p = malloc_locked(size, LUA_HEAP_NO_OWNER);
    spin_unlock_irqrestore(&heap_lock, flags);
    return p;
}

void free(void *ptr) {
    irq_flags_t flags = spin_lock_irqsave(&heap_lock);
    free_locked(ptr);
    spin_unlock_irqrestore(&heap_lock, flags);
}

void *lua_heap_realloc(void *ptr, size_t size, uint32_t owner) {
    if (size == 0) { free(ptr); return NULL; }

    irq_flags_t flags = spin_lock_irqsave(&heap_lock);
    if (ptr == NULL) {
        void *p = malloc_locked(size, owner);
        spin_unlock_irqrestore(&heap_lock, flags);
        return p;
    }

    struct heap_block *block = (struct heap_block *)
        ((uint8_t *)ptr - sizeof(struct heap_block));

    if (block->magic != BLOCK_MAGIC) {
        spin_unlock_irqrestore(&heap_lock, flags);
        extern int uart_printf(const char *fmt, ...);
        uart_printf("[HEAP] Corruption detected in realloc() at %p\n", ptr);
        return NULL;
    }

    if (block->size >= size) {
        spin_unlock_irqrestore(&heap_lock, flags);
        return ptr;
    }

    void *new_ptr = malloc_locked(size, owner);
    if (new_ptr == NULL) {
        spin_unlock_irqrestore(&heap_lock, flags);
        return NULL;
    }

    memcpy(new_ptr, ptr, block->size);
    free_locked(ptr);
    spin_unlock_irqrestore(&heap_lock, flags);
    return new_ptr;
}

void *realloc(void *ptr, size_t size) {
    return lua_heap_realloc(ptr, size, LUA_HEAP_NO_OWNER);
}

void *calloc(size_t nmemb, size_t size) {
    /* Check for multiplication overflow */
    if (nmemb != 0 && size > (size_t)-1 / nmemb) {
        return NULL;
    }
    size_t total = nmemb * size;
    void *ptr = malloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

/* ============================================================================
 * String Functions (some may already be in kernel, but provide stubs)
 * ============================================================================ */

char *strrchr(const char *s, int c) {
    const char *last = NULL;
    while (*s) {
        if (*s == (char)c) last = s;
        s++;
    }
    if ((char)c == '\0') return (char *)s;
    return (char *)last;
}

char *strcat(char *dest, const char *src) {
    char *d = dest;
    while (*d) d++;
    while ((*d++ = *src++));
    return dest;
}

char *strncat(char *dest, const char *src, size_t n) {
    char *d = dest;
    while (*d) d++;
    while (n-- && (*d++ = *src++));
    *d = '\0';
    return dest;
}

char *strstr(const char *haystack, const char *needle) {
    if (!*needle) return (char *)haystack;
    for (; *haystack; haystack++) {
        const char *h = haystack, *n = needle;
        while (*h && *n && *h == *n) { h++; n++; }
        if (!*n) return (char *)haystack;
    }
    return NULL;
}

char *strdup(const char *s) {
    size_t len = strlen(s) + 1;
    char *dup = malloc(len);
    if (dup) memcpy(dup, s, len);
    return dup;
}

int strcoll(const char *s1, const char *s2) {
    return strcmp(s1, s2);  /* No locale support */
}

/* strspn and strcspn are in kernel/src/string.c */

char *strpbrk(const char *s, const char *accept) {
    while (*s) {
        const char *a = accept;
        while (*a) {
            if (*s == *a) return (char *)s;
            a++;
        }
        s++;
    }
    return NULL;
}

char *strerror(int errnum) {
    (void)errnum;
    return "error";
}

/* ============================================================================
 * Number Conversion
 * ============================================================================ */

long strtol(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    long result = 0;
    int negative = 0;

    /* Skip whitespace */
    while (*s == ' ' || *s == '\t' || *s == '\n') s++;

    /* Handle sign */
    if (*s == '-') {
        negative = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }

    /* Handle base prefix */
    if (base == 0 || base == 16) {
        if (*s == '0') {
            s++;
            if (*s == 'x' || *s == 'X') {
                base = 16;
                s++;
            } else if (base == 0) {
                base = 8;
            }
        } else if (base == 0) {
            base = 10;
        }
    }

    /* Parse digits */
    while (*s) {
        int digit;
        if (*s >= '0' && *s <= '9') {
            digit = *s - '0';
        } else if (*s >= 'a' && *s <= 'z') {
            digit = *s - 'a' + 10;
        } else if (*s >= 'A' && *s <= 'Z') {
            digit = *s - 'A' + 10;
        } else {
            break;
        }

        if (digit >= base) break;

        result = result * base + digit;
        s++;
    }

    if (endptr) *endptr = (char *)s;
    return negative ? -result : result;
}

/* C23 ABI alias for strtol. GCC compiling lwIP's netif.c with -std=c23
 * on x86-64 emits calls to __isoc23_strtol (glibc-specific symbol) in
 * netif_find/netif_name_to_index. Provide it as an alias so freestanding
 * builds link. ARM64 bare-metal GCC still emits the plain strtol symbol,
 * so this alias is harmless there. */
long __isoc23_strtol(const char *nptr, char **endptr, int base)
    __attribute__((alias("strtol")));

unsigned long strtoul(const char *nptr, char **endptr, int base) {
    return (unsigned long)strtol(nptr, endptr, base);
}

double strtod(const char *nptr, char **endptr) {
    const char *s = nptr;
    double result = 0.0;
    double fraction = 0.1;
    int negative = 0;
    int in_fraction = 0;
    int exp_negative = 0;
    int exponent = 0;

    /* Skip whitespace */
    while (*s == ' ' || *s == '\t' || *s == '\n') s++;

    /* Handle sign */
    if (*s == '-') {
        negative = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }

    /* Parse integer and fraction parts */
    while (*s) {
        if (*s >= '0' && *s <= '9') {
            if (in_fraction) {
                result += (*s - '0') * fraction;
                fraction *= 0.1;
            } else {
                result = result * 10.0 + (*s - '0');
            }
        } else if (*s == '.' && !in_fraction) {
            in_fraction = 1;
        } else if (*s == 'e' || *s == 'E') {
            s++;
            if (*s == '-') {
                exp_negative = 1;
                s++;
            } else if (*s == '+') {
                s++;
            }
            while (*s >= '0' && *s <= '9') {
                exponent = exponent * 10 + (*s - '0');
                s++;
            }
            break;
        } else {
            break;
        }
        s++;
    }

    /* Apply exponent */
    while (exponent-- > 0) {
        if (exp_negative) {
            result /= 10.0;
        } else {
            result *= 10.0;
        }
    }

    if (endptr) *endptr = (char *)s;
    return negative ? -result : result;
}

/* atoi is in kernel/src/string.c */

long atol(const char *nptr) {
    return strtol(nptr, NULL, 10);
}

double atof(const char *nptr) {
    return strtod(nptr, NULL);
}

/* ============================================================================
 * Character Classification
 * ============================================================================ */

int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int iscntrl(int c) { return (c >= 0 && c <= 31) || c == 127; }
int ispunct(int c) { return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126); }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isprint(int c) { return c >= 32 && c <= 126; }
int isgraph(int c) { return c >= 33 && c <= 126; }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }

/* ============================================================================
 * Locale Stubs
 * ============================================================================ */

/* Marked const so it lands in .rodata (read-only) instead of .data.
 * A prior crash report had `default_lconv.decimal_point` overwritten
 * with a bogus pointer at runtime, hard-faulting Lua's float-to-string
 * locale path. With the storage in .rodata, any rogue write to this
 * symbol now faults at the write rather than silently corrupting the
 * struct — turning an "occasional Lua page fault" into a deterministic
 * crash that points at the culprit. The Lua-side dereference is also
 * eliminated via -Dlua_getlocaledecpoint()=46 in CMakeLists.txt, so
 * the readers no longer touch this struct anyway. */
static const struct lconv default_lconv = {
    .decimal_point = ".",
    .thousands_sep = "",
};

struct lconv *localeconv(void) {
    /* Cast away const at the API boundary. The POSIX prototype is
     * non-const, but no caller in the freestanding build writes to
     * the returned struct. */
    return (struct lconv *)&default_lconv;
}

char *setlocale(int category, const char *locale) {
    (void)category;
    (void)locale;
    return "C";  /* Always C locale */
}

/* ============================================================================
 * Time Stubs
 * ============================================================================ */

static struct tm static_tm;

time_t time(time_t *tloc) {
    /* Return seconds since boot as time */
    time_t t = (time_t)(get_ms() / 1000);
    if (tloc) *tloc = t;
    return t;
}

struct tm *localtime(const time_t *timep) {
    /* Simple implementation - just return a zeroed struct */
    (void)timep;
    memset(&static_tm, 0, sizeof(static_tm));
    static_tm.tm_mday = 1;  /* Day must be >= 1 */
    return &static_tm;
}

struct tm *gmtime(const time_t *timep) {
    return localtime(timep);  /* Same as localtime for us */
}

size_t strftime(char *s, size_t max, const char *format, const struct tm *tm) {
    (void)tm;
    (void)format;
    if (max > 0) s[0] = '\0';
    return 0;
}

time_t mktime(struct tm *tm) {
    (void)tm;
    return 0;
}

double difftime(time_t time1, time_t time0) {
    return (double)(time1 - time0);
}

clock_t clock(void) {
    return (clock_t)(get_ms());
}

/* ============================================================================
 * Math Functions (basic implementations)
 * ============================================================================ */

double floor(double x) {
    if (x >= 0) return (double)(long long)x;
    double trunc = (double)(long long)x;
    return (trunc == x) ? x : trunc - 1.0;
}

double ceil(double x) {
    if (x <= 0) return (double)(long long)x;
    double trunc = (double)(long long)x;
    return (trunc == x) ? x : trunc + 1.0;
}

double fmod(double x, double y) {
    if (y == 0.0) return 0.0;
    return x - floor(x / y) * y;
}

double fabs(double x) {
    return x < 0 ? -x : x;
}

double sqrt(double x) {
    if (x < 0) return 0.0;
    if (x == 0) return 0.0;
    double guess = x / 2.0;
    for (int i = 0; i < 20; i++) {
        guess = (guess + x / guess) / 2.0;
    }
    return guess;
}

double pow(double x, double y) {
    if (y == 0.0) return 1.0;
    if (x == 0.0) return 0.0;

    /* Handle integer powers */
    if (y == floor(y) && y >= 0) {
        double result = 1.0;
        int n = (int)y;
        while (n-- > 0) result *= x;
        return result;
    }
    if (y == floor(y) && y < 0) {
        return 1.0 / pow(x, -y);
    }

    /* For non-integer powers, use exp(y * log(x)) */
    return exp(y * log(x));
}

double exp(double x) {
    /* Taylor series: e^x = 1 + x + x^2/2! + x^3/3! + ... */
    double result = 1.0;
    double term = 1.0;
    for (int i = 1; i < 30; i++) {
        term *= x / i;
        result += term;
        if (fabs(term) < 1e-15) break;
    }
    return result;
}

double log(double x) {
    if (x <= 0) return -1e308;  /* -inf approximation */

    /* Reduce to [1, 2) range and use series */
    int exp_val = 0;
    while (x >= 2.0) { x /= 2.0; exp_val++; }
    while (x < 1.0) { x *= 2.0; exp_val--; }

    /* log(x) = log(m * 2^e) = log(m) + e*log(2) */
    /* For m in [1, 2), use log(1+y) = y - y^2/2 + y^3/3 - ... where y = m-1 */
    double y = x - 1.0;
    double result = 0.0;
    double term = y;
    for (int i = 1; i < 50; i++) {
        result += term / i;
        term *= -y;
    }
    return result + exp_val * 0.693147180559945;  /* log(2) */
}

double log10(double x) {
    return log(x) / 2.302585092994046;  /* log(10) */
}

double sin(double x) {
    /* Reduce to [-pi, pi] */
    while (x > 3.14159265358979) x -= 6.28318530717959;
    while (x < -3.14159265358979) x += 6.28318530717959;

    /* Taylor series */
    double result = 0.0;
    double term = x;
    for (int i = 0; i < 15; i++) {
        result += term;
        term *= -x * x / ((2*i + 2) * (2*i + 3));
    }
    return result;
}

double cos(double x) {
    return sin(x + 1.5707963267949);  /* cos(x) = sin(x + pi/2) */
}

double tan(double x) {
    double c = cos(x);
    if (fabs(c) < 1e-15) return 1e308;  /* inf approximation */
    return sin(x) / c;
}

/* Inverse-trig stubs: capstone-scope placeholder.
 *
 * Returning 0.0 silently masks bugs in Lua code that relies on real inverse-
 * trig values. Each wrapper warns once on first call so any accidental use
 * surfaces in the log. See docs/lua.md for limitations. */
static void warn_trig_stub_once(const char *name)
{
    static int warned_asin, warned_acos, warned_atan, warned_atan2;
    int *flag = 0;
    if (name[0] == 's') {
        flag = &warned_asin; /* asin */
    } else if (name[0] == 'c') {
        flag = &warned_acos; /* acos */
    } else if (name[1] == 't' && name[4] == 0) {
        flag = &warned_atan;                       /* atan */
    } else {
        flag = &warned_atan2; /* atan2 */
    }
    if (flag && !*flag) {
        *flag = 1;
        extern int uart_printf(const char *fmt, ...);
        uart_printf("[WARN] %s() is a stub returning 0.0; see docs/lua.md\n", name);
    }
}

double asin(double x)  { (void)x; warn_trig_stub_once("asin");  return 0.0; }
double acos(double x)  { (void)x; warn_trig_stub_once("acos");  return 0.0; }
double atan(double x)  { (void)x; warn_trig_stub_once("atan");  return 0.0; }
double atan2(double y, double x) {
    (void)y; (void)x;
    warn_trig_stub_once("atan2");
    return 0.0;
}

double sinh(double x) { return (exp(x) - exp(-x)) / 2.0; }
double cosh(double x) { return (exp(x) + exp(-x)) / 2.0; }
double tanh(double x) { double e = exp(2 * x); return (e - 1) / (e + 1); }

double frexp(double x, int *exp) {
    if (x == 0.0) { *exp = 0; return 0.0; }
    *exp = 0;
    while (fabs(x) >= 1.0) { x /= 2.0; (*exp)++; }
    while (fabs(x) < 0.5) { x *= 2.0; (*exp)--; }
    return x;
}

double ldexp(double x, int exp) {
    while (exp > 0) { x *= 2.0; exp--; }
    while (exp < 0) { x /= 2.0; exp++; }
    return x;
}

double modf(double x, double *iptr) {
    *iptr = (double)(long long)x;
    return x - *iptr;
}

/* ============================================================================
 * File I/O Stubs
 * ============================================================================ */

/* stdin/stdout/stderr already defined at top of file */

FILE *fopen(const char *path, const char *mode) {
    (void)path; (void)mode;
    return NULL;  /* No file support */
}

FILE *freopen(const char *path, const char *mode, FILE *stream) {
    (void)path; (void)mode; (void)stream;
    return NULL;
}

int fclose(FILE *stream) {
    (void)stream;
    return 0;
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream) {
    (void)ptr; (void)size; (void)nmemb; (void)stream;
    return 0;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream) {
    if (stream == stdout || stream == stderr) {
        /* Write to UART */
        const char *s = (const char *)ptr;
        size_t total = size * nmemb;
        for (size_t i = 0; i < total; i++) {
            shell_putc(s[i]);
        }
        return nmemb;
    }
    return 0;
}

int fseek(FILE *stream, long offset, int whence) {
    (void)stream; (void)offset; (void)whence;
    return -1;
}

long ftell(FILE *stream) {
    (void)stream;
    return -1;
}

void rewind(FILE *stream) {
    (void)stream;
}

int feof(FILE *stream) {
    (void)stream;
    return 1;
}

int ferror(FILE *stream) {
    (void)stream;
    return 0;
}

void clearerr(FILE *stream) {
    (void)stream;
}

int fflush(FILE *stream) {
    (void)stream;
    return 0;
}

int fgetc(FILE *stream) {
    (void)stream;
    return EOF;
}

char *fgets(char *s, int size, FILE *stream) {
    (void)s; (void)size; (void)stream;
    return NULL;
}

int fputc(int c, FILE *stream) {
    if (stream == stdout || stream == stderr) {
        shell_putc((char)c);
        return c;
    }
    return EOF;
}

int fputs(const char *s, FILE *stream) {
    if (stream == stdout || stream == stderr) {
        while (*s) shell_putc(*s++);
        return 0;
    }
    return EOF;
}

int ungetc(int c, FILE *stream) {
    (void)c; (void)stream;
    return EOF;
}

int fprintf(FILE *stream, const char *format, ...) {
    if (stream == stdout || stream == stderr) {
        va_list args;
        va_start(args, format);
        /* Use our kernel printf */
        char buf[256];
        int len = vsnprintf(buf, sizeof(buf), format, args);
        va_end(args);
        for (int i = 0; i < len && buf[i]; i++) {
            shell_putc(buf[i]);
        }
        return len;
    }
    return -1;
}

int printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    char buf[256];
    int len = vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    for (int i = 0; i < len && buf[i]; i++) {
        shell_putc(buf[i]);
    }
    return len;
}

int vfprintf(FILE *stream, const char *format, va_list ap) {
    if (stream == stdout || stream == stderr) {
        char buf[256];
        int len = vsnprintf(buf, sizeof(buf), format, ap);
        for (int i = 0; i < len && buf[i]; i++) {
            shell_putc(buf[i]);
        }
        return len;
    }
    return -1;
}

int fscanf(FILE *stream, const char *format, ...) {
    (void)stream; (void)format;
    return EOF;
}

int sscanf(const char *str, const char *format, ...) {
    (void)str; (void)format;
    return 0;  /* No scanf support */
}

int getc(FILE *stream) {
    return fgetc(stream);
}

int putc(int c, FILE *stream) {
    return fputc(c, stream);
}

int puts(const char *s) {
    while (*s) shell_putc(*s++);
    shell_putc('\n');
    return 0;
}

int getchar(void) {
    /* Don't wait for input holding the shell mutation lock (#1103). */
    bool paused = shell_mutation_pause();
    int c = shell_getc();
    shell_mutation_resume(paused);
    return c;
}

int putchar(int c) {
    shell_putc((char)c);
    return c;
}

void setbuf(FILE *stream, char *buf) {
    (void)stream; (void)buf;
}

int setvbuf(FILE *stream, char *buf, int mode, size_t size) {
    (void)stream; (void)buf; (void)mode; (void)size;
    return 0;
}

char *tmpnam(char *s) {
    (void)s;
    return NULL;
}

FILE *tmpfile(void) {
    return NULL;
}

int remove(const char *pathname) {
    (void)pathname;
    return -1;
}

int rename(const char *oldpath, const char *newpath) {
    (void)oldpath; (void)newpath;
    return -1;
}

void perror(const char *s) {
    if (s && *s) {
        shell_printf("%s: ", s);
    }
    shell_printf("error\n");
}

/* ============================================================================
 * Environment and Process Control
 * ============================================================================ */

char *getenv(const char *name) {
    (void)name;
    return NULL;
}

int system(const char *command) {
    (void)command;
    return -1;
}

void exit(int status) {
    (void)status;
    shell_printf("Lua exit called\n");
    task_exit();
#if defined(PLATFORM_X86_64)
    for (;;) __asm__ volatile("hlt");
#else
    for (;;) __asm__ volatile("wfi");
#endif
}

void _Exit(int status) {
    exit(status);
}

int atexit(void (*function)(void)) {
    (void)function;
    return 0;
}

void abort(void) {
    shell_printf("Lua abort called\n");
    task_exit();
#if defined(PLATFORM_X86_64)
    for (;;) __asm__ volatile("hlt");
#else
    for (;;) __asm__ volatile("wfi");
#endif
}

/* ============================================================================
 * Signal Handling (stubs)
 * ============================================================================ */

void (*signal(int sig, void (*func)(int)))(int) {
    (void)sig; (void)func;
    return SIG_DFL;
}

int raise(int sig) {
    (void)sig;
    return 0;
}

/* ============================================================================
 * Lua I/O Helper Functions
 * ============================================================================ */

void slm_lua_writestring(const char *s, size_t l) {
    for (size_t i = 0; i < l; i++) {
        shell_putc(s[i]);
    }
}

void slm_lua_writeline(void) {
    shell_putc('\n');
}

void slm_lua_writeerror(const char *s, const char *p) {
    shell_printf(s, p);
}

/* errno already defined via __errno() at top of file */

/* ============================================================================
 * Additional Stubs Required by Lua
 * ============================================================================ */

/* Integer absolute value */
int abs(int j) {
    return j < 0 ? -j : j;
}

long labs(long j) {
    return j < 0 ? -j : j;
}

/* sprintf - use vsnprintf */
int sprintf(char *str, const char *format, ...) {
    va_list args;
    va_start(args, format);
    extern int uart_vsnprintf(char *buf, size_t size, const char *fmt, va_list args);
    int len = uart_vsnprintf(str, 4096, format, args);  /* Assume large buffer */
    va_end(args);
    return len;
}

/* vsnprintf - wrapper for kernel's uart_vsnprintf */
int vsnprintf(char *str, size_t size, const char *format, va_list ap) {
    extern int uart_vsnprintf(char *buf, size_t size, const char *fmt, va_list args);
    return uart_vsnprintf(str, size, format, ap);
}

/* snprintf - uses vsnprintf */
int snprintf(char *str, size_t size, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int len = vsnprintf(str, size, format, args);
    va_end(args);
    return len;
}

/* _ctype_ array for newlib's ctype macros
 * Bit flags:
 *   0x01 = upper
 *   0x02 = lower
 *   0x04 = digit
 *   0x08 = space
 *   0x10 = punct
 *   0x20 = cntrl
 *   0x40 = blank (space/tab)
 *   0x80 = xdigit
 */
const unsigned char _ctype_[257] = {
    /* -1 (EOF) */
    0,
    /* 0-31: control characters */
    0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    0x20, 0x28, 0x28, 0x28, 0x28, 0x28, 0x20, 0x20,  /* 0x09-0x0D are space chars */
    0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    /* 32: space */
    0x48,  /* space: blank + space */
    /* 33-47: punct !"#$%&'()*+,-./ */
    0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    /* 48-57: digits 0-9 */
    0x84, 0x84, 0x84, 0x84, 0x84, 0x84, 0x84, 0x84, 0x84, 0x84,
    /* 58-64: punct :;<=>?@ */
    0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    /* 65-70: uppercase A-F (also xdigit) */
    0x81, 0x81, 0x81, 0x81, 0x81, 0x81,
    /* 71-90: uppercase G-Z */
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    /* 91-96: punct [\]^_` */
    0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    /* 97-102: lowercase a-f (also xdigit) */
    0x82, 0x82, 0x82, 0x82, 0x82, 0x82,
    /* 103-122: lowercase g-z */
    0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02,
    0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02,
    /* 123-126: punct {|}~ */
    0x10, 0x10, 0x10, 0x10,
    /* 127: DEL (control) */
    0x20,
    /* 128-255: extended ASCII (all zero for now) */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

/* memchr - search for byte in memory */
void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = (const unsigned char *)s;
    while (n--) {
        if (*p == (unsigned char)c) return (void *)p;
        p++;
    }
    return NULL;
}

/* newlib reentrancy - provide the global pointer that stdio macros need.
 * Only needed on ARM64 (newlib toolchain). x86-64 uses GCC freestanding. */
#if !defined(PLATFORM_X86_64)
#include <sys/reent.h>
static struct _reent impure_data;
struct _reent *_impure_ptr = &impure_data;
#endif
