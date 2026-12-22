/*
 * test_cpu_boost_tegra.c - the Jetson's clock table for the governor (#39)
 * against a fake BPMP.
 *
 * The real kernel/sched/cpu_boost_tegra.c is compiled into this file. The
 * governor itself is tested in kernel/tests/test_cpu_boost.c, with fake
 * clocks of the same shape. Not covered: the real BPMP and its rates.
 */

#include <stdio.h>
#include <string.h>

#include "../../kernel/sched/cpu_boost_tegra.c"

static int failures;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++; \
        } \
    } while (0)

/* ---- The fake BPMP ---- */

static uint64_t rate[512];
static int get_rc, set_rc;
static uint32_t sets[8];
static uint32_t n_sets;
static uint64_t emc_target;
static int powered;

int bpmp_clk_get_rate(uint32_t id, uint64_t *hz)
{
    *hz = get_rc == 0 ? rate[id] : 0;
    return get_rc;
}

int bpmp_clk_set_rate(uint32_t id, uint64_t hz, uint64_t *got)
{
    (void)got;
    sets[n_sets++ % 8u] = id;
    if (set_rc == 0) {
        rate[id] = hz;
    }
    return set_rc;
}

int emc_hold_set_target(uint64_t hz, uint64_t *got)
{
    (void)got;
    emc_target = hz;
    rate[TEGRA234_CLK_EMC] = hz;
    return set_rc;
}

enum ga10b_cold_step ga10b_cold_progress(void)
{
    return powered ? GA10B_COLD_POWER : (enum ga10b_cold_step)(GA10B_COLD_POWER - 1);
}

uint32_t tegra_fan_task_cpu(void)
{
    return 5u;
}

static void reset(void)
{
    memset(rate, 0, sizeof(rate));
    get_rc = set_rc = 0;
    n_sets = 0;
    emc_target = 0;
    powered = 1;
}

/* ---- Tests ---- */

static void test_table(void)
{
    reset();
    const struct cpu_boost_config *c = cpu_boost_tegra_config();
    CHECK(c != NULL && c->count == 2u);
    CHECK(strcmp(c->domains[0].name, "GPU") == 0);
    CHECK(c->domains[0].low_hz == 306000000u && c->domains[0].high_hz == 1020000000u);
    CHECK(strcmp(c->domains[1].name, "EMC") == 0);
    CHECK(c->domains[1].low_hz == 204000000u && c->domains[1].high_hz == 3199000000u);
    CHECK(c->domains[1].high_hz == TEGRA234_EMC_MAX_HZ);
    /* BPMP may run the EMC faster than asked, never the GPU. */
    CHECK(c->domains[1].low_is_floor && !c->domains[0].low_is_floor);
    CHECK(c->hold_ms == 1000u && c->cpu == 5u && c->uses == CPU_BOOST_USE_ALL);
}

/* Each GPU clock is set, and the EMC only through its floor. */
static void test_rates_reach_the_right_clocks(void)
{
    reset();
    const struct cpu_boost_config *c = cpu_boost_tegra_config();
    uint32_t hz = 0;
    CHECK(c->domains[0].ops->set_rate(306000000u) == 0);
    CHECK(rate[TEGRA234_CLK_GPUSYS] == 306000000u);
    CHECK(rate[TEGRA234_CLK_GPC0CLK] == 306000000u);
    CHECK(c->domains[0].ops->get_rate(&hz) == 0 && hz == 306000000u);
    n_sets = 0;
    CHECK(c->domains[1].ops->set_rate(3199000000u) == 0);
    CHECK(emc_target == 3199000000u && n_sets == 0u);
    CHECK(c->domains[1].ops->get_rate(&hz) == 0 && hz == 3199000000u);
}

/* One GPU clock that stayed behind is a failure, a rounded one is not. */
static void test_gpu_clocks_that_differ(void)
{
    reset();
    const struct cpu_boost_config *c = cpu_boost_tegra_config();
    uint32_t hz = 0;
    rate[TEGRA234_CLK_GPUSYS] = 306000000u;
    rate[TEGRA234_CLK_GPC0CLK] = 1020000000u;
    CHECK(c->domains[0].ops->get_rate(&hz) != 0);
    rate[TEGRA234_CLK_GPUSYS] = 1020000000u;
    rate[TEGRA234_CLK_GPC0CLK] = 306000000u;
    CHECK(c->domains[0].ops->get_rate(&hz) != 0);
    rate[TEGRA234_CLK_GPC0CLK] = 1019500000u;
    CHECK(c->domains[0].ops->get_rate(&hz) == 0);
}

static void test_failures_are_reported(void)
{
    reset();
    const struct cpu_boost_config *c = cpu_boost_tegra_config();
    uint32_t hz = 0;
    set_rc = -5;
    CHECK(c->domains[0].ops->set_rate(306000000u) == -5);
    CHECK(n_sets == 2u);        /* the second clock was tried all the same */
    CHECK(c->domains[1].ops->set_rate(204000000u) == -5);
    get_rc = -1;
    CHECK(c->domains[0].ops->get_rate(&hz) == -1);
    CHECK(c->domains[1].ops->get_rate(&hz) == -1);
}

/* An unpowered GPU is left out; without BPMP there is no governor. */
static void test_what_is_not_there(void)
{
    reset();
    powered = 0;
    const struct cpu_boost_config *c = cpu_boost_tegra_config();
    CHECK(c != NULL && c->count == 1u && strcmp(c->domains[0].name, "EMC") == 0);
    CHECK(n_sets == 0u);
    get_rc = -1;
    CHECK(cpu_boost_tegra_config() == NULL);
}

int main(void)
{
    test_table();
    test_rates_reach_the_right_clocks();
    test_gpu_clocks_that_differ();
    test_failures_are_reported();
    test_what_is_not_there();
    printf("cpu_boost_tegra: %s\n", failures == 0 ? "all passed" : "FAILED");
    return failures == 0 ? 0 : 1;
}
