/*
 * linux-kbench.c - Linux counterparts of SLM-OS `bench context`, `bench ipc
 * same|cross` and `bench shared` (#1394/#1417), measured the same way: the
 * ARM generic timer (CNTVCT_EL0, readable at EL0 on Linux arm64, the counter
 * SLM-OS reads), the same iteration counts, one sample per event, and
 * Min/p50/p95/p99/Max/Mean in ns.
 *
 *   yield <cpu> [n=1000]   two SCHED_FIFO threads (priority 50) pinned to one
 *                          CPU take turns calling sched_yield(); each stamps
 *                          the counter before yield, the partner reads it on
 *                          return: one sample = one yield-driven switch.
 *                          Same event as `bench context`.
 *   pipe <cpuA> <cpuB> [n=100]
 *                          two SCHED_FIFO threads, two pipes, 1-byte blocking
 *                          write/read; A times write -> partner reads ->
 *                          partner writes back -> A's read returns.
 *                          cpuA == cpuB: counterpart of `bench ipc same`;
 *                          otherwise of `bench ipc cross`.
 *   shared [bytes=4096] [reps=1000]
 *                          64-bit writes then reads of every byte of a buffer,
 *                          MiB/s. Counterpart of `bench shared`.
 *
 * Build: gcc -O2 -pthread -o linux-kbench linux-kbench.c   (run as root for
 * SCHED_FIFO; without it the threads stay SCHED_OTHER and the line says so)
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static inline uint64_t cnt(void)
{
    uint64_t v;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v) :: "memory");
    return v;
}
static uint64_t freq(void)
{
    uint64_t f;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f;
}

static int fifo_ok = 1;
static void pin(int cpu)
{
    cpu_set_t s;
    CPU_ZERO(&s);
    CPU_SET(cpu, &s);
    pthread_setaffinity_np(pthread_self(), sizeof(s), &s);
    struct sched_param p = { .sched_priority = 50 };
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &p) != 0) {
        fifo_ok = 0;
    }
}

static int cmp(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void report(const char *what, uint64_t *t, int n)
{
    double ns = 1e9 / (double)freq();
    qsort(t, n, sizeof(*t), cmp);
    double sum = 0;
    for (int i = 0; i < n; i++) {
        sum += t[i];
    }
    printf("%s: n %d; Min %.0f p50 %.0f p95 %.0f p99 %.0f Max %.0f; Mean %.0f ns; "
           "counter %llu Hz; policy %s\n",
           what, n, t[0] * ns, t[n / 2] * ns, t[(n * 95) / 100] * ns,
           t[(n * 99) / 100] * ns, t[n - 1] * ns, sum / n * ns,
           (unsigned long long)freq(), fifo_ok ? "SCHED_FIFO 50" : "SCHED_OTHER (no root?)");
}

/* ---- yield ---- */
static volatile uint64_t stamp;
static volatile int turn, done_flag;
static uint64_t *ysamp;
static int ycount, yn, ycpu;
static pthread_barrier_t bar;

static void *yield_thread(void *arg)
{
    int me = (int)(intptr_t)arg;
    pin(ycpu);
    pthread_barrier_wait(&bar);
    while (!done_flag) {
        stamp = cnt();
        sched_yield();
        uint64_t now = cnt();
        uint64_t s = stamp;
        /* The partner overwrote stamp before its own yield, so a return that
         * sees a stamp newer than ours came through a switch. */
        if (ycount < yn && s != 0 && now > s) {
            ysamp[ycount++] = now - s;
        } else if (ycount >= yn) {
            done_flag = 1;
        }
        (void)me;
    }
    return NULL;
}

/* ---- pipe ---- */
static int ab[2], ba[2];
static int pcpu_b, pn;
static void *pipe_b(void *arg)
{
    (void)arg;
    pin(pcpu_b);
    char c;
    for (int i = 0; i < pn + 1; i++) {
        if (read(ab[0], &c, 1) != 1 || write(ba[1], &c, 1) != 1) {
            break;
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: linux-kbench yield <cpu> [n] | pipe <a> <b> [n] | shared [bytes] [reps]\n");
        return 2;
    }
    if (!strcmp(argv[1], "yield")) {
        ycpu = argc > 2 ? atoi(argv[2]) : 1;
        yn = argc > 3 ? atoi(argv[3]) : 1000;
        ysamp = calloc(yn, sizeof(*ysamp));
        pthread_t a, b;
        pthread_barrier_init(&bar, NULL, 2);
        pthread_create(&a, NULL, yield_thread, (void *)0);
        pthread_create(&b, NULL, yield_thread, (void *)1);
        pthread_join(a, NULL);
        pthread_join(b, NULL);
        char what[64];
        snprintf(what, sizeof(what), "linux yield cpu %d", ycpu);
        report(what, ysamp, ycount);
    } else if (!strcmp(argv[1], "pipe")) {
        int ca = argc > 2 ? atoi(argv[2]) : 1;
        pcpu_b = argc > 3 ? atoi(argv[3]) : 1;
        pn = argc > 4 ? atoi(argv[4]) : 100;
        if (pipe(ab) || pipe(ba)) {
            perror("pipe");
            return 1;
        }
        pin(ca);
        pthread_t b;
        pthread_create(&b, NULL, pipe_b, NULL);
        uint64_t *t = calloc(pn, sizeof(*t));
        char c = 'x';
        /* one untimed round trip so both threads are in their loops */
        if (write(ab[1], &c, 1) != 1 || read(ba[0], &c, 1) != 1) {
            return 1;
        }
        for (int i = 0; i < pn; i++) {
            uint64_t t0 = cnt();
            if (write(ab[1], &c, 1) != 1 || read(ba[0], &c, 1) != 1) {
                return 1;
            }
            t[i] = cnt() - t0;
        }
        pthread_join(b, NULL);
        char what[64];
        snprintf(what, sizeof(what), "linux pipe rtt cpu %d -> cpu %d", ca, pcpu_b);
        report(what, t, pn);
    } else if (!strcmp(argv[1], "shared")) {
        size_t bytes = argc > 2 ? strtoul(argv[2], 0, 0) : 4096;
        int reps = argc > 3 ? atoi(argv[3]) : 1000;
        uint64_t *buf = aligned_alloc(64, bytes);
        size_t words = bytes / 8;
        uint64_t t0 = cnt();
        for (int r = 0; r < reps; r++) {
            for (size_t i = 0; i < words; i++) {
                ((volatile uint64_t *)buf)[i] = i + r;
            }
        }
        uint64_t tw = cnt() - t0;
        uint64_t acc = 0;
        t0 = cnt();
        for (int r = 0; r < reps; r++) {
            for (size_t i = 0; i < words; i++) {
                acc += ((volatile uint64_t *)buf)[i];
            }
        }
        uint64_t tr = cnt() - t0;
        double f = (double)freq(), tot = (double)bytes * reps;
        printf("linux shared: %zu x %d; Write %.0f MiB/s; Read %.0f MiB/s (acc %llu)\n",
               bytes, reps, tot / (tw / f) / 1048576.0, tot / (tr / f) / 1048576.0,
               (unsigned long long)acc);
    }
    return 0;
}
