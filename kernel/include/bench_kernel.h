/*
 * bench_kernel.h - Measurement core of the kernel micro-benchmarks
 * (`bench context`, `bench irq`, `bench ipc`, `bench shared`), #1394.
 *
 * Each run function measures one thing and returns its samples' statistics
 * and the evidence that the thing happened (switches seen, ticks taken,
 * round trips completed, bytes touched), so the shell can print them and
 * the test suite can fail a run that measured nothing.
 *
 *   context  Two tasks at the same priority pinned to one CPU take turns:
 *            each stamps the time and calls yield(); the other records
 *            stamp -> its own return from yield(). One sample is one
 *            task-to-task switch (schedule() + switch_to + return).
 *   irq      Lateness of the timer tick against its programmed deadline:
 *            CNTPCT - CVAL at timer_handler() entry on ARM64, LAPIC
 *            initial - current count on x86-64. One sample per tick on
 *            the chosen CPU.
 *   ipc      Two tasks, two message queues, blocking receives: A sends,
 *            B receives and replies, A receives the reply. One sample is
 *            one round trip timed in A; same CPU or two CPUs.
 *   shared   Write then read every byte of a mapped shared buffer with
 *            64-bit accesses; the byte counts are the bytes touched.
 */

#ifndef BENCH_KERNEL_H
#define BENCH_KERNEL_H

#include <stdint.h>
#include <stdbool.h>

/* Return codes of the run functions. */
#define BENCH_OK             0
#define BENCH_ERR_ARG       -1  /* bad CPU, count or size */
#define BENCH_ERR_NOMEM     -2  /* task, queue or buffer allocation failed */
#define BENCH_ERR_TIMEOUT   -3  /* did not finish in time; partial result */
#define BENCH_ERR_NOTHING   -4  /* finished but saw nothing to measure */
#define BENCH_ERR_BUSY      -5  /* another run of the same bench is active */
#define BENCH_ERR_SHORT     -6  /* finished early on an error; partial result */
#define BENCH_ERR_OFFLINE   -7  /* a CPU the bench needs is not running */

#define BENCH_MAX_SAMPLES   1000u

/* Summary of a sample set, all in nanoseconds. */
struct bench_lat_stats {
    uint32_t n;
    uint64_t min_ns;
    uint64_t max_ns;
    uint64_t mean_ns;
    uint64_t p50_ns;
    uint64_t p95_ns;
    uint64_t p99_ns;
};

/* Sorts samples[0..n) in place and fills *out (zeroed when n is 0).
 * Percentile p is samples[n * p / 100], clamped to n - 1. */
void bench_lat_stats_compute(uint64_t *samples, uint32_t n,
                             struct bench_lat_stats *out);

/* ---- CPU clock ---- */

/* The speed `cpu` runs at, in MHz: its cycle counter against the timer over
 * 2 ms, in a TASK_PRIORITY_HIGH task pinned there. 0 if it could not be
 * measured: no cycle counter (x86-64), the CPU is not running, the task did not
 * get to run, or another caller is measuring. Task context; sleeps until the task is done. */
uint32_t bench_cpu_mhz(uint32_t cpu);

/* ---- context ---- */

struct bench_ctx_result {
    uint32_t cpu;
    uint32_t samples;        /* task-to-task switches timed */
    uint32_t pair_switches;  /* switch-ins of the two bench tasks (task->switches) */
    uint32_t cpu_switches;   /* switch_to on that CPU over the run (sched_diag) */
    struct bench_lat_stats lat;
};

/* iters timed switches (1..BENCH_MAX_SAMPLES) between two tasks at
 * TASK_PRIORITY_HIGH pinned to cpu. cpu_switches - pair_switches is the
 * number of switches into other tasks on that CPU during the run (a
 * sample that spans one of those includes its time). */
int bench_ctx_run(uint32_t cpu, uint32_t iters, uint32_t timeout_ms,
                  struct bench_ctx_result *out);

/* ---- irq (timer tick lateness) ---- */

#define BENCH_TICK_OFF 0xFFFFFFFFu

/* CPU whose ticks are being sampled, or BENCH_TICK_OFF. Read by the timer
 * handlers on every tick. */
extern volatile uint32_t bench_tick_cpu;

/* Called from the timer handler on bench_tick_cpu: the tick ran
 * late_counts counter periods (at counter_hz) after its deadline. */
void bench_tick_sample(uint64_t late_counts, uint64_t counter_hz);

struct bench_irq_result {
    uint32_t cpu;
    uint32_t samples;        /* ticks taken on that CPU and timed */
    uint64_t counter_hz;     /* resolution: one count = 1e9 / counter_hz ns */
    struct bench_lat_stats lat;
};

/* Samples ticks on cpu until `samples` were seen or timeout_ms passed;
 * the caller sleeps meanwhile. */
int bench_irq_run(uint32_t cpu, uint32_t samples, uint32_t timeout_ms,
                  struct bench_irq_result *out);

/* ---- ipc ---- */

struct bench_ipc_result {
    uint32_t cpu_a;
    uint32_t cpu_b;
    uint32_t round_trips;    /* round trips completed and timed */
    uint32_t b_received;     /* messages B received (round_trips, plus the stop message) */
    uint32_t msg_size;
    struct bench_lat_stats lat;
};

int bench_ipc_run(uint32_t cpu_a, uint32_t cpu_b, uint32_t iters,
                  uint32_t timeout_ms, struct bench_ipc_result *out);

/* ---- shared buffer ---- */

struct bench_shared_result {
    uint32_t size;           /* buffer bytes */
    uint32_t iters;
    uint64_t bytes_written;  /* bytes stored, = size * iters */
    uint64_t bytes_read;     /* bytes loaded, = size * iters */
    uint64_t write_ns;
    uint64_t read_ns;
    uint64_t checksum;       /* sum of the words read, so the reads are kept */
};

/* size must be a multiple of 8 and at most 1 MiB. */
int bench_shared_run(uint32_t size, uint32_t iters,
                     struct bench_shared_result *out);

/* MiB/s (2^20 bytes per second) for bytes over ns; 0 when ns is 0. */
uint64_t bench_mib_per_s(uint64_t bytes, uint64_t ns);

#endif /* BENCH_KERNEL_H */
