/*
 * bcm_mailbox.h — BCM2712 VideoCore property-channel mailbox.
 *
 * Minimal driver: issues a single property tag to the VC firmware
 * over mailbox channel 8 and returns the tag's response payload.
 * Today the only consumer is `macb_program_mac_address`, which uses
 * tag 0x00010003 (GET_BOARD_MAC_ADDRESS) to pull the factory-assigned
 * MAC out of VC OTP — the same address the Pi 5 firmware gives Linux
 * via DT's `local-mac-address` property.
 *
 * Not a full property-channel library — no tag batching, no generic
 * argument struct. Extending to more tags (GET_BOARD_SERIAL, clock
 * queries, etc.) means adding a second helper next to `_get_board_mac`.
 *
 * All calls may be made from several CPUs at the same time, from boot code
 * or a task, with interrupts on: a call polls for its reply, normally for
 * well under a millisecond, for 1 s at most (#1280). Never call from an IRQ
 * or with interrupts off. A call that got no reply in time fails with
 * MBOX_E_GENERIC and does not affect later calls.
 *
 * Only available on PLATFORM_RASPI5 — the mailbox MMIO block is
 * BCM2712-specific (at 0x107C013880) and mapped by vmm_setup_platform.
 */

#ifndef BCM_MAILBOX_H
#define BCM_MAILBOX_H

#include <stdbool.h>
#include <stdint.h>

#if defined(PLATFORM_RASPI5)

/* Return values for bcm_mailbox_get_board_mac (and mbox_property_call
 * internally). Negative = failure, zero = success.
 *   MBOX_E_GENERIC          -1  — transport or protocol-level failure
 *                                  (already logged by the driver)
 *   MBOX_E_TAG_UNSUPPORTED  -2  — VC returned buffer-level parse
 *                                  error on a structurally-valid
 *                                  request, which on Pi 5 specifically
 *                                  means "this EEPROM firmware doesn't
 *                                  implement the tag". On Pi 5, tag
 *                                  0x00010003 was added to the EEPROM
 *                                  mailbox subset on 2025-05-08
 *                                  (rpi-eeprom #698); older revisions
 *                                  can't answer it. Callers treat this
 *                                  as "try another source" rather
 *                                  than a bug. */
#define MBOX_E_GENERIC          (-1)
#define MBOX_E_TAG_UNSUPPORTED  (-2)

/*
 * Read the board-unique MAC address from VideoCore firmware.
 *
 * Returns 0 on success with `mac` populated (6 bytes). Returns
 * MBOX_E_TAG_UNSUPPORTED if the target EEPROM doesn't implement the
 * tag, or MBOX_E_GENERIC on any other failure. Safe to call
 * repeatedly; no init step.
 */
int bcm_mailbox_get_board_mac(uint8_t mac[6]);

/*
 * Set the firmware reboot-flags register via tag 0x00038064. Bit 0
 * is the tryboot flag, consumed by the Pi 5 bootloader on the next
 * boot — when set, the bootloader applies the `[tryboot]` section
 * of `autoboot.txt` / `config.txt` instead of `[all]`.
 *
 * Returns 0 on success, MBOX_E_GENERIC on transport / protocol
 * failure. Pair with `bcm_mailbox_notify_reboot()` and a follow-up
 * `psci_system_reset()` to perform a tryboot-armed reboot. See
 * `docs/archive/plans/dynamic-kernel-replace-plan.md` Risk 2 for the trace from
 * `reboot "0 tryboot"` to this tag.
 */
int bcm_mailbox_set_reboot_flags(uint32_t flags);

/*
 * Notify the firmware that a reboot is intentional (tag 0x00030048,
 * empty payload). Pi 5 firmware uses this to run its restart
 * sequence after any reboot flags have been armed.
 *
 * Returns 0 on success, MBOX_E_GENERIC on transport / protocol
 * failure.
 */
int bcm_mailbox_notify_reboot(void);

/*
 * Power-domain control via tag 0x00028001 (SET_POWER_STATE). Asks
 * the firmware to power a peripheral on or off and (when `wait` is
 * true) to block the response until the transition completes —
 * without `wait`, the firmware may return before the device's clocks
 * are stable, which defeats the purpose of using the mailbox to gate
 * subsequent MMIO.
 *
 * **No production caller today.** Initially used in #414 to bring up
 * EMMC2, but Pi 5 firmware has no SD/EMMC entry in its power-domain
 * id table — the right knob there turned out to be `SET_CLOCK_STATE`.
 * Retained as the canonical helper for future peripherals that DO
 * appear in the firmware's power-domain table (USB HCD, I²C, SPI,
 * etc.). `device_id` constants in `bcm_mailbox_proto.h`
 * (e.g. `BCM_POWER_DEVICE_SDCARD`).
 *
 * Returns 0 on success, MBOX_E_GENERIC on transport / protocol
 * failure, MBOX_E_TAG_UNSUPPORTED if the EEPROM doesn't implement
 * the tag (older firmware revisions).
 */
int bcm_mailbox_set_power_state(uint32_t device_id, bool on, bool wait);

/*
 * Clock-domain control via tag 0x00038001 (SET_CLOCK_STATE). Asks
 * the firmware to enable or disable a clock. This is the correct
 * knob for Pi 5 EMMC2 (clock id 12) — SET_POWER_STATE doesn't have
 * an SD/EMMC entry on Pi 5 firmware. Used by `sdhci_create_bcm2712`
 * to bring EMMC2's clock + power domain up before the first MMIO
 * touch.
 *
 * Returns 0 on success with the firmware reporting the requested
 * state; MBOX_E_GENERIC if the firmware reports "no such clock" or
 * the transition didn't take.
 */
int bcm_mailbox_set_clock_state(uint32_t clock_id, bool on);

/*
 * Set a firmware-managed clock's rate (tag 0x00038002). Returns the
 * actual rate (Hz) the firmware programmed in `*actual_hz` if non-NULL,
 * which may differ from `requested_hz` when the requested rate isn't
 * representable. Returns 0 on success, MBOX_E_GENERIC on transport /
 * protocol failure.
 *
 * Used by the CPU boost (kernel/sched/cpu_boost.c) on the ARM clock.
 */
int bcm_mailbox_set_clock_rate(uint32_t clock_id, uint32_t requested_hz,
                               uint32_t *actual_hz);

/* Diagnostic queries — return current firmware-reported state for a
 * clock id. Used during #414 investigation to confirm whether the
 * firmware actually enabled a clock after SET_CLOCK_STATE; intended
 * to back a future `clkdiag` shell command. **No production caller
 * today** but kept as the canonical helpers so the next driver
 * doesn't have to re-derive them. The GET_CLOCK_RATE_MEASURED
 * variant returns the measured rate (vs. the configured target) and
 * is 0 when the clock isn't running. */
int bcm_mailbox_get_clock_state(uint32_t clock_id, uint32_t *state_out);
int bcm_mailbox_get_clock_rate(uint32_t clock_id, uint32_t *hz_out);
int bcm_mailbox_get_clock_rate_measured(uint32_t clock_id, uint32_t *hz_out);

/* The highest rate the firmware allows for a clock (tag 0x00030004). */
int bcm_mailbox_get_max_clock_rate(uint32_t clock_id, uint32_t *hz_out);

/* SoC temperature in thousandths of a degree C (tag 0x00030006). */
int bcm_mailbox_get_temperature(uint32_t *milli_c_out);

/* Under-voltage and throttling bits, now and since boot (tag 0x00030046;
 * BCM_THROTTLED_* in bcm_mailbox_proto.h). Clears nothing. */
int bcm_mailbox_get_throttled(uint32_t *word_out);

#endif /* PLATFORM_RASPI5 */

#endif /* BCM_MAILBOX_H */
