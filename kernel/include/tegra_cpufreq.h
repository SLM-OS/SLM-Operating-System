/*
 * tegra_cpufreq.h - Tegra234 (Jetson Orin) CPU frequency (NDIV) control.
 *
 * Each A78AE core has a 32-bit NDIV register (CPU PLL multiplier) in the
 * CCPLEX cluster block:
 *
 *     TEGRA234_CCPLEX_BASE + 0x2000 + 8 * (cluster * 4 + MPIDR.Aff1)
 *
 * and runs at 12.8 MHz * NDIV (NDIV 9 = 115.2 MHz floor ... 135 =
 * 1728 MHz ceiling on the Orin Nano). Layout from Linux's
 * drivers/cpufreq/tegra194-cpufreq.c (tegra234_set_cpu_ndiv); cached at
 * ~/slmos-ref/linux/linux-tegra194-cpufreq.c. A cluster runs at the
 * highest NDIV requested by any of its cores.
 *
 * Why SLM-OS touches this: the cores must run at one frequency. (On
 * the removed kexec entry, #1252, Linux had offlined every CPU but the
 * boot CPU, leaving cluster 1, CPUs 4-5, at the floor and ~12x slower,
 * #1053.)
 *
 * UEFI-direct boot (#26) shows the opposite skew: UEFI firmware 36.4.7
 * leaves CPU 0 at NDIV 135 (1728 MHz, the top of the Orin Nano table)
 * while cores brought up with PSCI CPU_ON request NDIV 157 (2009 MHz),
 * above anything Linux's cpufreq table offers. Since a cluster runs at
 * its highest core's request, the sync therefore moves every core to
 * CPU 0's NDIV in either direction.
 *
 * Only the 32-bit word at each id * 8 offset is a real register. The
 * words in between (e.g. +0x2004) are not backed: reading one raises an
 * SError that BL31 reports as "Unhandled Exception in EL3" and the
 * board stops. Never touch anything but tegra234_cpufreq_reg_offset().
 */
#ifndef TEGRA_CPUFREQ_H
#define TEGRA_CPUFREQ_H

#include <stdint.h>

#define TEGRA234_CPUFREQ_REG_BASE       0x2000u
#define TEGRA234_CPUFREQ_REG_STRIDE     8u
#define TEGRA234_CPUFREQ_MAX_PER_CLUSTER 4u
#define TEGRA234_CPUFREQ_NUM_CLUSTERS   3u
#define TEGRA234_NDIV_MASK              0x1FFu
#define TEGRA234_KHZ_PER_NDIV           12800u
#define TEGRA234_NDIV_MIN               9u      /* 115.2 MHz */
#define TEGRA234_NDIV_MAX               135u    /* 1728 MHz  */
#define TEGRA234_NDIV_IDLE              57u     /* 729.6 MHz: a lower one saves
                                                 * no more power at idle (#39) */

/*
 * Register id (cluster * 4 + Aff1) for a core's MPIDR, or -1 when the
 * MPIDR is outside the Tegra234 layout (3 clusters x 4 cores).
 */
int tegra234_cpufreq_reg_id(uint64_t mpidr);

/* Byte offset from TEGRA234_CCPLEX_BASE of the NDIV register for an id. */
uint32_t tegra234_cpufreq_reg_offset(uint32_t id);

/* Frequency in kHz for an NDIV value (mask applied). */
uint32_t tegra234_ndiv_to_khz(uint32_t ndiv);

/*
 * NDIV to give every core, given the boot CPU's NDIV, or 0 to leave the
 * cores alone. The boot CPU's value is the frequency the firmware left
 * it at (on the removed kexec path, the cpufreq policy max that the
 * Linux helper pinned, #1252); anything
 * outside [TEGRA234_NDIV_MIN, TEGRA234_NDIV_MAX] is treated as an
 * unreadable/unexpected register and ignored.
 */
uint32_t tegra234_cpufreq_sync_target(uint32_t boot_ndiv);

/*
 * NDIV to write to a core whose register currently reads `cur_ndiv`,
 * given the sync target from tegra234_cpufreq_sync_target(), or 0 to
 * leave the core alone (no target, or already there). Moves the core
 * to the target: down after UEFI-direct boot (PSCI-booted core above
 * the table ceiling), or up for a core below it.
 */
uint32_t tegra234_cpufreq_sync_core(uint32_t cur_ndiv, uint32_t target);

/*
 * NDIV for `cpu ndiv <n>` (#1204 diagnostic, kexec-sunset Phase 3 entry):
 * `ndiv` itself when it is inside [TEGRA234_NDIV_MIN, TEGRA234_NDIV_MAX],
 * else 0 (refused). The ceiling is the Orin Nano table top that UEFI
 * leaves CPU 0 at, so a pin never raises a core above what boot ran.
 */
uint32_t tegra234_cpufreq_pin_target(uint32_t ndiv);

#if defined(PLATFORM_JETSON_ORIN_NANO)
/* Current NDIV of logical CPU `cpu`, or 0 if it has no valid register. */
uint32_t tegra234_cpufreq_get_ndiv(uint32_t cpu);

/*
 * Move every present core's NDIV to the boot CPU's (#26 lowers it
 * after UEFI-direct boot; #1053 raised it on the removed kexec entry). Call
 * after the secondaries are online. Returns the number of cores changed.
 */
uint32_t tegra234_cpufreq_sync_to_boot_cpu(void);

/*
 * Write `ndiv` to every present core's NDIV register, CPU 0 included,
 * through the same per-core words sync_to_boot_cpu writes (the same
 * write Linux's tegra194-cpufreq makes). After boot only the clock governor
 * calls it (kernel/sched/cpu_boost_tegra.c, #39), and `cpu ndiv` where no
 * governor runs. Returns the number of cores written, or -1 if
 * tegra234_cpufreq_pin_target refuses `ndiv` (nothing is written).
 */
int tegra234_cpufreq_set_all(uint32_t ndiv);
#endif

#endif /* TEGRA_CPUFREQ_H */
