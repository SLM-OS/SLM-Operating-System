/*
 * gic.h - Generic Interrupt Controller (GICv2) for SLM-OS
 *
 * Handles interrupt routing and management on ARM64.
 * QEMU virt machine uses GICv2.
 */

#ifndef GIC_H
#define GIC_H

#include <stdint.h>

/*
 * GIC interrupt types
 */
#define GIC_SPI_START       32      /* Shared Peripheral Interrupts start at 32 */
#define GIC_PPI_START       16      /* Private Peripheral Interrupts: 16-31 */
#define GIC_SGI_START       0       /* Software Generated Interrupts: 0-15 */

/*
 * Common interrupt numbers (PPI)
 */
#define GIC_INT_VIRT_TIMER  27      /* Virtual timer (PPI) */
#define GIC_INT_PHYS_TIMER  30      /* Physical timer (PPI) */

/*
 * Interrupt priority levels (lower = higher priority)
 */
#define GIC_PRIORITY_HIGH   0x00
#define GIC_PRIORITY_DEFAULT 0x80
#define GIC_PRIORITY_LOW    0xF0

/*
 * Initialize the GIC.
 *
 * Sets up distributor and CPU interface.
 * Must be called before enabling any interrupts.
 */
void gic_init(void);

/*
 * Enable a specific interrupt.
 *
 * @irq: Interrupt number (0-1019)
 */
void gic_enable_irq(uint32_t irq);

/*
 * Disable a specific interrupt.
 *
 * @irq: Interrupt number
 */
void gic_disable_irq(uint32_t irq);

/*
 * Set interrupt priority.
 *
 * @irq: Interrupt number
 * @priority: Priority (0 = highest, 0xFF = lowest)
 */
void gic_set_priority(uint32_t irq, uint8_t priority);

/*
 * Acknowledge an interrupt (read IAR).
 *
 * Returns the IAR value: GIC_IAR_INTID() of it is the interrupt ID. On
 * GICv2 an SGI's value also holds the source CPU (bits [12:10]), which
 * the EOI must carry back, so pass the returned value, not the ID, to
 * gic_end_interrupt(). Must be called at start of IRQ handler.
 */
uint32_t gic_acknowledge(void);

/* Interrupt ID part of a gic_acknowledge() value. */
#define GIC_IAR_INTID(iar)  ((iar) & 0x3FFu)

/*
 * Signal end of interrupt (write EOIR).
 *
 * @iar: the value gic_acknowledge() returned (for a non-SGI interrupt
 *       this equals the interrupt ID)
 * Must be called at end of IRQ handler.
 */
void gic_end_interrupt(uint32_t iar);

/*
 * Check if an interrupt is pending.
 *
 * @irq: Interrupt number
 * Returns: 1 if pending, 0 otherwise
 */
int gic_is_pending(uint32_t irq);

/*
 * SGI numbers used by SLM-OS.
 *
 * SGI_RESCHED (#1396): the cross-CPU wake sent by smp_notify_cpu() on
 * builds whose idle CPUs wait in WFI (smp.h SMP_NOTIFY_SGI). SGI 0 is
 * left to the Pi 5 `timdiag sgi` probe, which fires and drains SGI 0 by
 * hand. Both patched BL31s leave SGIs 0-7 in Group 1 Non-secure: Pi 5's
 * TF-A writes GICD_IGROUPR0 = ~0 on every CPU (gicv2_pcpu_distif_init,
 * no secure SGIs), Tegra234's TF-A sets every SGI/PPI to G1NS
 * (gicv3_ppi_sgi_config_defaults) and makes only SGI 8 (SDEI) secure;
 * tools/tfa-patches/0004-* touches PPI bits only.
 */
#define SGI_RESCHED         1

/*
 * Send a software-generated interrupt (SGI) to one CPU.
 *
 * @irq: SGI number (0-15)
 * @target_cpu: logical CPU id (cpu_logical_map[] index). GICv3 sends to
 *              that CPU's MPIDR affinity (Aff3.Aff2.Aff1 + Aff0 target
 *              list), so dual-cluster Jetson is addressed correctly;
 *              GICv2 uses the CPU-interface mask each CPU read from
 *              GICD_ITARGETSR0 at its gic_cpu_init.
 *
 * Issues DSB ISHST first, so this CPU's earlier stores are visible to
 * the target before the SGI can be taken there.
 */
void gic_send_sgi(uint32_t irq, uint32_t target_cpu);

/*
 * ICC_SGI1R_EL1 value that sends SGI @intid to the single CPU whose MPIDR
 * is @mpidr (GICv3, affinity routing, IRM = 0). Pure function so tests
 * can check the encoding on every platform (#1396).
 *
 * ICC_SGI1R_EL1: [55:48] Aff3, [47:44] RS, [39:32] Aff2, [27:24] INTID,
 * [23:16] Aff1, [15:0] TargetList (bit n = Aff0 value RS*16 + n).
 */
static inline uint64_t gic_v3_sgi1r_for_mpidr(uint32_t intid, uint64_t mpidr)
{
    uint64_t aff0 = mpidr & 0xFFu;
    uint64_t aff1 = (mpidr >> 8) & 0xFFu;
    uint64_t aff2 = (mpidr >> 16) & 0xFFu;
    uint64_t aff3 = (mpidr >> 32) & 0xFFu;
    return (aff3 << 48) | ((aff0 >> 4) << 44) | (aff2 << 32) |
           ((uint64_t)(intid & 0xFu) << 24) | (aff1 << 16) |
           (1ULL << (aff0 & 0xFu));
}

/*
 * Per-CPU GIC initialization.
 * Called by each secondary CPU after boot.
 * Initializes the CPU interface only (distributor is shared).
 */
void gic_percpu_init(void);

/*
 * Set interrupt target CPU(s).
 *
 * Controls which CPU(s) can receive a given SPI.
 * Only affects SPIs (32+). PPIs (16-31) and SGIs (0-15) are per-CPU.
 *
 * @irq: Interrupt number (must be >= 32 for SPIs)
 * @cpu_mask: Bitmask of target CPUs (bit N = CPU N)
 *
 * Returns: 0 on success, -1 if irq is not an SPI
 */
int gic_set_affinity(uint32_t irq, uint32_t cpu_mask);

/*
 * Get current interrupt target CPU(s).
 *
 * @irq: Interrupt number (must be >= 32 for SPIs)
 *
 * Returns: CPU bitmask, or 0 if irq is not an SPI
 */
uint32_t gic_get_affinity(uint32_t irq);

/*
 * IRQ handler function type for gic_register_handler.
 * Called from the EL1 IRQ dispatch in kernel/arch/arm64/exceptions.c
 * after gic_end_interrupt() has already been signalled, so the handler
 * must not re-EOI. Runs with IRQ disabled.
 */
typedef void (*gic_handler_fn)(void);

/*
 * Register a driver-level handler for a specific IRQ number.
 *
 * The dispatch in exceptions.c looks up the table and invokes the
 * registered function when the IRQ fires. Intended for SPIs whose
 * ownership is not fixed at compile time — e.g. virtio-mmio devices
 * whose IRQ depends on the slot they landed in.
 *
 * @irq:     Interrupt number (32+ for SPIs)
 * @handler: Function to call when the IRQ fires. Must not block,
 *           must not call schedule(). Runs with IRQ disabled.
 *
 * Returns 0 on success, -1 if the table is full.
 */
int gic_register_handler(uint32_t irq, gic_handler_fn handler);

/*
 * Remove a previously registered handler.
 *
 * Caller must disable the IRQ at the GIC first (gic_disable_irq) to
 * avoid a window where the handler is gone but the line is still
 * deliverable — an IRQ arriving between unregister and disable would
 * log "Unhandled IRQ" and potentially cause a storm for level-
 * triggered sources that keep asserting.
 *
 * Returns 0 on success, -1 if no registration matched.
 */
int gic_unregister_handler(uint32_t irq);

/*
 * Look up the handler registered for a given IRQ number.
 * Used by the dispatch path; returns NULL if nothing is registered.
 */
gic_handler_fn gic_lookup_handler(uint32_t irq);

/*
 * Route all SPIs away from a CPU.
 *
 * Used for core isolation to minimize interrupt interference.
 * Timer IRQs (PPIs) are unaffected - needed for scheduler tick.
 *
 * @cpu: CPU to exclude from SPI routing
 */
void gic_exclude_cpu_from_spis(uint32_t cpu);

/*
 * Restore SPI routing to include a CPU.
 *
 * @cpu: CPU to include in SPI routing
 */
void gic_include_cpu_in_spis(uint32_t cpu);

#endif /* GIC_H */
