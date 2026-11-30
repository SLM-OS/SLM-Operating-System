/*
 * Realtek RTL8168H Gigabit Ethernet on the Jetson Orin Nano RJ45 (#25)
 *
 * Device 10EC:8168 rev 0x15 at 0008:01:00.0 behind Tegra234 PCIe root
 * complex C8. Driven only after a UEFI-direct boot, once C1's cold
 * bring-up (kernel/drivers/pcie/pcie_tegra234_c8_cold.c) has powered
 * C8, trained the link and enumerated the NIC; main.c registers the
 * driver only when the RJ45 boot decision (pcie_c8_guard.h) is OK.
 * A kexec boot never touches C8.
 *
 * Structure: kernel/drivers/eth_rtl8169_hw.{c,h} is the portable chip
 * core (init sequence after Realtek r8168 CFG_METHOD_30, rings, IRQ,
 * link, recovery; QEMU-tested against a fake register file),
 * kernel/drivers/eth_rtl8169.c is the Jetson glue (BAR2, DMA memory,
 * MSI-X vector 0, net_driver ops, watch task, `rtl` shell command).
 * RX and TX completion are interrupt-driven (MSI-X through the
 * DesignWare iMSI-RX) with budgeted processing from net_poll().
 */

#ifndef ETH_RTL8169_H
#define ETH_RTL8169_H

#if defined(PLATFORM_JETSON_ORIN_NANO)

#include <stdint.h>
#include <stdbool.h>

/* Registration hook, called from main.c before net_init() and only when
 * pcie_c8_nic_boot_hook() returned PCIE_C8_OK. Probes the endpoint
 * (vendor/device, BAR2 from C1's enumeration, TxConfig chip version)
 * and registers the driver as the netif's exclusive driver. Leaves the
 * driver unregistered (one WARN line) if anything does not match. */
void rtl8169_register(void);

/* `rtl [status|stats|regs|phy|ethtool|dump|reset]` shell command. */
int cmd_rtl(int argc, char **argv);

/* Re-read APPL / DBI state from the Tegra PCIe RC. Reads nothing (and
 * leaves rc_alive false) unless pcie_c8_mmio_check() allows C8 MMIO:
 * on a kexec boot, or before C8 is powered after a UEFI-direct boot,
 * the read would raise "Unhandled Exception in EL3" (#25). Called
 * from `rtldiag` shell command, not from boot. */
void rtl8169_refresh_rc_state(void);

/* Diagnostic accessors used by the `rtldiag` shell command. */
bool     rtl8169_is_probed(void);
bool     rtl8169_get_rc_alive(void);
uint16_t rtl8169_get_rc_bridge_vendor(void);
uint16_t rtl8169_get_rc_bridge_device(void);
uint32_t rtl8169_get_appl_ctrl(void);
uint32_t rtl8169_get_appl_debug(void);
uint16_t rtl8169_get_pci_vendor(void);
uint16_t rtl8169_get_pci_device(void);
uint8_t  rtl8169_get_pci_revision(void);
uint64_t rtl8169_get_bar2(void);
uint32_t rtl8169_get_mac_ver_raw(void);   /* XID: (TxConfig >> 20) & 0xfcf */
const uint8_t *rtl8169_get_mac_address(void);
bool     rtl8169_get_link_up(void);

#endif /* PLATFORM_JETSON_ORIN_NANO */
#endif /* ETH_RTL8169_H */
