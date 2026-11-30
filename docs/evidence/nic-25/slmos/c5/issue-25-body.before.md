## Overview
Write a bare-metal driver for the Jetson Orin Nano's EQOS (Synopsys DWC-EQOS) Ethernet controller and hook it into the existing lwIP stack.

**Status:** Unblocked (April 2026) — CBB firewall bypassed via EL2+VHE.

## Scope
- [ ] Study EQOS controller registers and Linux `stmmac` driver
- [ ] MAC/PHY init, clock configuration
- [ ] TX/RX descriptor rings and DMA buffers (with cache maintenance)
- [ ] IRQ wiring to GIC
- [ ] Integrate as lwIP netif (analogous to `virtio_net.c`)
- [ ] `net init|status`, `ping`, `ifconfig`, `netstat` on Jetson
- [ ] Documentation + unit tests

## References
- `FUTURE.md` → "Networking (lwIP + VirtIO-Net)" → Remaining
- Existing lwIP integration: `kernel/net/lwip_slm.c`, `kernel/drivers/virtio_net.c`
- Effort estimate: 2–3 weeks
