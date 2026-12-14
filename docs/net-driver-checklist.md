# NIC Driver Review Checklist

When a new NIC driver is proposed, reviewers walk this checklist before
approving. The drivers in the tree are `virtio_net.c` (QEMU ARM64),
`virtio_net_pci.c` (x86-64), `macb.c` (Pi 5), `eth_rtl8169.c` +
`eth_rtl8169_hw.c` (Jetson RJ45, #25) and `kernel/usb/class/cdc_ecm.c`
(Jetson USB, #1084); the next one in view is a driver for the x86-64 test
PC's NIC (#243).

The checklist exists because PR #212 found three latent bugs in the
original VirtIO-Net driver — 10-byte virtio header with VERSION_1,
hardcoded slot 0, legacy vs. modern MMIO — that were invisible under
the old "unit-tests-only" regime. The fix was a live-integration test
suite that every new NIC driver must pass. This file is the reviewer
hook for that discipline. See **#214** for the tracking issue.

---

## Driver contract

- [ ] Implements `struct net_driver` from `kernel/include/net_driver.h`:
      `name`, `init`, `send`, `recv`, `get_mac`, `link_status`, and the
      optional `tx_reap`, `send_sg`, plus the `iface` class (`eth0` or
      `usb0`), the `features` bits (`NET_DRV_F_*` checksum offloads,
      `NET_DRV_F_POLLED`) and `tx_depth`
- [ ] Exports a registration function (as `macb_register`,
      `rtl8169_register` and `cdc_ecm_probe_and_register` do) that calls
      `net_register_driver(&my_driver)` — not a constructor, called
      explicitly from `kernel/src/main.c` platform init (or from the
      bus's probe, as CDC-ECM is)
- [ ] Follows the carrier contract in `net_driver.h`: `init()` does not
      wait for carrier, `link_status()` is cheap and touches no MMIO of
      a block that may be unpowered, `net_driver_link_event()` reports
      changes from any context
- [ ] On the Jetson: no MMIO before the block's own power check (an
      unpowered block raises "Unhandled Exception in EL3"); a PCIe C8
      device goes through `tegra_pcie_c8_access_begin()/_end()`
      (`make check-c8-guard`)
- [ ] `send()` is **asynchronous** (#204): submit, kick the device,
      return immediately. Returns 0 on submit, `NET_E_BUSY` if the
      driver's TX pool is exhausted, or another `NET_E_*` for size /
      protocol errors. Must **not** spin waiting for completion. New
      regression test `test_net_send_returns_quickly` enforces a
      10 ms upper bound on the call
- [ ] Driver implements `tx_reap` op — drains TX used ring + frees
      pool buffers. Called by `net_poll()` once per poll. Sized
      pool ≥ 8 buffers so back-to-back lwIP sends don't blow through
      it during ARP / DHCP bursts
- [ ] `recv()` returns 0 promptly when no packet is available (polled
      from `net_poll()` — must not block)
- [ ] `get_mac()` returns a non-zero MAC address after `init()` has
      run successfully
- [ ] `link_status()` reflects the current physical link state
- [ ] Bumps `net_stats_rx_no_buffers_inc()` from `net.h` whenever the
      RX descriptor pool is exhausted (silent drops are a review
      blocker)

## Build wiring

- [ ] `CMakeLists.txt`: driver `.c` file gated on the correct
      `PLATFORM == ...` expression under the networking section
- [ ] `kernel/src/main.c`: registration call under matching
      `#if defined(PLATFORM_...)` guard, located alongside the existing
      `virtio_net_register()` / `virtio_net_pci_register()` calls
- [ ] `ENABLE_NETWORKING` default for the platform flipped to `ON` in
      `CMakeLists.txt` (otherwise the driver compiles but lwIP doesn't)
- [ ] `Makefile` `QEMU_NET` variable extended if the new driver has
      a QEMU equivalent (most real-hardware drivers don't)

## Live integration tests

Every test below must pass on the target platform. For real hardware
they run in a test-kernel boot on the board (deployed with the
`/deploy-and-test` skill and read with `scripts/hw-suite/classify.sh`,
[`testing.md`](testing.md#hardware-suite-runs)); for QEMU-testable drivers
they run in `make test`. Source: `kernel/tests/test_net.c` and
`kernel/tests/test_net_require.c`.

- [ ] `test_net_driver_registered` — registration hook fires
- [ ] `test_net_init_live` — driver probes device, reads MAC, brings
      link UP (skips cleanly if device absent)
- [ ] `test_net_poll_after_init` — recv path doesn't fault on empty
      ring
- [ ] `test_net_auto_dhcp_at_boot` — DHCP state machine starts
- [ ] `test_net_dhcp_binds` — end-to-end DHCP exchange reaches BOUND
- [ ] `test_net_dhcp_bind_notification` — `[INFO] DHCP bound:` line
      logged (verifies `net_poll()` is being invoked at a reasonable
      cadence)
- [ ] `test_net_dhcp_fallback` — timeout → `NET_DHCP_FAILED`, static IP
      restored (uses `net_set_dhcp_timeout_ms(0)` +
      `net_dhcp_check_timeout()` for determinism)
- [ ] `test_net_driver_tx` — raw 64-byte frame traverses the TX
      virtqueue to completion (validates `send()` without going through
      lwIP)
- [ ] `test_net_driver_has_tx_reap` — driver exposes async TX reap op
      (#204)
- [ ] `test_net_send_returns_quickly` — `send()` returns in <50 ms
      (guards against spin-wait regression, #204)
- [ ] `test_net_send_oversized_rejected` — a packet above the driver's
      limit (1514 B on virtio-net, 2048 B on MACB) returns
      `NET_E_TOO_LARGE` (#204)
- [ ] `test_net_send_pool_exhaustion` — 32 submits without poll only
      return 0 or `NET_E_BUSY`; no unexpected errors, no spin (#204)
- [ ] `test_net_burst_8_sends_async` — 8 back-to-back async submits
      succeed without blocking (#204)
- [ ] `test_net_require_dhcp_bound` — some interface binds a DHCP
      lease within 20 s (#1347)
- [ ] `test_net_require_loopback_tcp_round_trip` — 1460-byte TCP echo
      over 127.0.0.1 (#1347)

A driver may skip a test only by a named reason (`TEST_IGNORE_MESSAGE`,
reasons in `kernel/tests/test_net_skip.h`), never by passing silently;
the network requirement has exactly two allowed skips
([`testing.md`](testing.md#network-requirement-1347)).

## Platform-specific tests to add

Include one test per identified risk area for the new hardware:

- [ ] Cache coherency: rings in the NC DMA block or with explicit
      maintenance, buffers cleaned before the device owns them and
      invalidated after (see `docs/networking.md` §"Descriptor Ring
      Cache Maintenance", including the DC CIVAC write-back rule; the
      original investigation is archived at
      [`archive/investigations/net-dma-coherence.md`](archive/investigations/net-dma-coherence.md)).
      Only applicable on Pi 5 and Jetson, where devices do not snoop
      the CPU caches; x86-64 DMA is coherent, QEMU ARM64 is trivially
      coherent
- [ ] Large packet (MTU-sized) TX and RX round-trip
- [ ] Back-to-back burst of ≥64 packets without `rx_no_buffers`
      increment (validates the re-post path)
- [ ] Link-down / link-up toggle — `link_status()` reflects it,
      pending TX fails with the correct error
- [ ] **Polling-only is acceptable** when the platform's IRQ path
      is blocked (e.g. Pi 5 — tracked in #134). The Cadence MACB
      driver for Pi 5 demonstrates the polled MVP: `net_driver.tx_reap`
      is NULL, `send()` does synchronous polled completion on the
      `USED` bit, `recv()` is driven by `net_poll`. If IRQ delivery
      is ever unblocked, the driver can add a handler without
      reshaping anything above the MAC layer.
- [ ] If the driver implements IRQ-driven TX completion (#204):
      - Register against the platform's dispatch table:
        `gic_register_handler` on ARM64, `irq_register` (vector-32)
        on x86-64. Both paths drain the TX used ring from the
        handler so pool slots free without waiting for `net_poll`.
      - Expose four accessors for tests and diagnostics:
        `<driver>_get_irq` (runtime IRQ/vector number),
        `<driver>_get_irq_count` (bumped on every handler entry),
        `<driver>_<bus>_enabled` (IRQ path is live vs polled
        fallback — e.g. `virtio_net_pci_msix_enabled`), and
        `<driver>_get_tx_stall_count` (watchdog fire count).
      - Mirror of the ARM64 MMIO tests on x86-64:
        `test_net_msix_enabled`, `test_net_msix_vector_is_in_range`,
        `test_net_msix_handler_drains_tx`. End-to-end hardware IRQ
        delivery is verified on real hardware; QEMU tests exercise
        the registration + handler-body paths directly.
- [ ] If the driver implements the stuck-descriptor watchdog
      (#204 item 4):
      - `tx_reap_locked` calls a separate `tx_watchdog_warn_if_stuck`
        helper that logs **exactly once** per stall episode (latch
        resets on the next successful reap). Threshold is
        `TX_STALL_THRESHOLD_MS = 5000`.
      - Expose `<driver>_get_tx_stall_count()` and a test-only
        `<driver>_test_trigger_watchdog()` that invokes the
        watchdog check with synthetic inputs (no-progress +
        in-flight + elapsed > threshold).
      - Two regression tests per driver: `_watchdog_quiet`
        (stays silent on healthy traffic) and
        `_watchdog_fires_on_stall` (counter advances by exactly 1
        when the trigger fires).

## Docs

When the driver lands, every item below must be updated in the same
PR. A review that merges a new driver without these changes breaks
the discipline this checklist exists to maintain.

- [ ] `docs/networking.md` — new `### <Driver> Driver (<platform>)`
      subsection under `## Implementation`, describing the transport
      (MMIO / PCI / USB / etc.), discovery sequence, feature set, and
      any platform quirks
- [ ] `docs/networking.md` — Platform Support table: change the row
      from "Not implemented" to "Implemented" with the driver file
      reference
- [ ] `docs/networking.md` — the "Interfaces by platform" table and,
      for throughput, a figure with its evidence
- [ ] `docs/fact-sheets/networking.md` — the platform's column
- [ ] `docs/architecture.md` — the driver list in "Storage and
      networking"
- [ ] If the driver introduces a new tunable CMake option, update
      `docs/building.md` and the "Build options" table in
      `docs/networking.md`

## Reviewer smoke test

Even after all the above passes in CI, the reviewer should manually
walk through an interactive session on a dev box / lab rig:

```
slmos> net init             # (boards with an autostart already ran it)
slmos> ifconfig             # MAC present, link UP, DHCP(bound)
slmos> ping 10.0.2.2        # or the lab gateway
slmos> netstat              # no_buffers=0 after idle
```

Flaky or garbled output on this smoke test is a review blocker even
if the automated tests pass — `make test` runs at QEMU time dilation,
real hardware stresses timing differently.

---

*Checklist origin: PR #212 (networking multi-platform expansion).
 Tracking: #214.*

*Last updated: 14 December 2026*
