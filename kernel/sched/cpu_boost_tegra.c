/*
 * cpu_boost_tegra.c — the Jetson's clocks for the governor (#39).
 *
 * The GPU's two clocks are set through BPMP MRQ_CLK, as at power-on
 * (ga10b_cold.c). The memory clock (EMC) goes through emc_hold.c, which asks
 * the bandwidth manager for a floor and holds what was granted (#1161). So
 * the rate emc_hold.c checks every 2 s is always the governor's last one, and
 * a lowered EMC is not a drop.
 *
 * Not here yet: the CPU clusters, which stay at 1728 MHz. They become a
 * domain in front of the GPU, because their clock changes fastest.
 *
 * host-tools/clock-governor/test_cpu_boost_tegra.c runs this file against a
 * fake BPMP.
 */

#include "cpu_boost.h"

#include <stddef.h>

#if defined(PLATFORM_JETSON_ORIN_NANO)

#include "bpmp.h"
#include "emc_hold.h"
#include "platform.h"
#include "tegra_fan.h"
#include "../gpu/nvidia/ga10b_cold.h"

/* The two GPU clocks read rates more than 1 % apart: only one followed. */
#define GPU_CLOCKS_DIFFER   (-1000)

static int gpu_get_rate(uint32_t *hz)
{
    uint64_t sys = 0, gpc = 0;
    int rc = bpmp_clk_get_rate(TEGRA234_CLK_GPUSYS, &sys);
    if (rc == 0) {
        rc = bpmp_clk_get_rate(TEGRA234_CLK_GPC0CLK, &gpc);
    }
    if (rc != 0) {
        return rc;
    }
    *hz = (uint32_t)gpc;
    const uint64_t off = sys > gpc ? sys - gpc : gpc - sys;
    return off <= gpc / 100u ? 0 : GPU_CLOCKS_DIFFER;
}

/* Both are set even if the first fails: one slow clock is better than two
 * while something runs, and one low clock better than none after it. */
static int gpu_set_rate(uint32_t hz)
{
    const int sys_rc = bpmp_clk_set_rate(TEGRA234_CLK_GPUSYS, hz, NULL);
    const int gpc_rc = bpmp_clk_set_rate(TEGRA234_CLK_GPC0CLK, hz, NULL);
    return sys_rc != 0 ? sys_rc : gpc_rc;
}

static int emc_get_rate(uint32_t *hz)
{
    uint64_t rate = 0;
    const int rc = bpmp_clk_get_rate(TEGRA234_CLK_EMC, &rate);
    *hz = (uint32_t)rate;
    return rc;
}

static int emc_set_rate(uint32_t hz)
{
    return emc_hold_set_target(hz, NULL);
}

static const struct cpu_boost_ops gpu_ops = {
    .get_rate = gpu_get_rate, .set_rate = gpu_set_rate,
};

static const struct cpu_boost_ops emc_ops = {
    .get_rate = emc_get_rate, .set_rate = emc_set_rate,
};

/* In the order they are raised: the GPU takes 1 ms, the EMC 10 ms. The EMC
 * is asked for as a floor, and BPMP runs it faster when there is traffic. */
static const struct cpu_boost_domain domains[] = {
    { "GPU", CPU_BOOST_GPU_HIGH_HZ, CPU_BOOST_GPU_LOW_HZ, &gpu_ops, false },
    { "EMC", CPU_BOOST_EMC_HIGH_HZ, CPU_BOOST_EMC_LOW_HZ, &emc_ops, true },
};
#define GPU_DOMAINS     1u
#define ALL_DOMAINS     (sizeof(domains) / sizeof(domains[0]))

const struct cpu_boost_config *cpu_boost_tegra_config(void)
{
    static struct cpu_boost_config cfg;
    uint32_t emc = 0;
    if (emc_get_rate(&emc) != 0) {
        return NULL;
    }
    /* A GPU that did not power up at boot has no clock to set. If
     * `nvgpu cold` brings it up later, the power step puts it at its maximum
     * and it stays there. That step never runs again once it succeeded, and
     * the channel recovery (#1171) leaves the clocks alone, so nothing else
     * moves a GPU clock the governor looks after. */
    const uint32_t first = ga10b_cold_progress() >= GA10B_COLD_POWER ? 0u : GPU_DOMAINS;
    cfg = (struct cpu_boost_config){
        .domains = &domains[first],
        .count = (uint32_t)ALL_DOMAINS - first,
        .uses = CPU_BOOST_USE_ALL,
        .hold_ms = CPU_BOOST_JETSON_HOLD_MS,
        .cpu = tegra_fan_task_cpu(),
    };
    return &cfg;
}

#else

const struct cpu_boost_config *cpu_boost_tegra_config(void)
{
    return NULL;
}

#endif /* PLATFORM_JETSON_ORIN_NANO */
