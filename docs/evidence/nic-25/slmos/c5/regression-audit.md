# #25 regression-test audit (C5, 2026-11-30)

For every #25 fix, a test or host check must fail when the fix is reverted. Method: revert the fix in the working tree only (never committed), run the named test or check, record the failure, and restore the original file. Restored files were byte-identical (`git status` clean for them) before the next batch ran.

- **Host checks** run directly (`python3 scripts/...`).
- **QEMU in-kernel tests** run through `make test` (QEMU ARM64, under the build lock), with several reverts at once only when they hit different tests. Batches A to D are listed below; the raw logs were kept in the C5 scratch directory, and the failing lines are quoted here.
- **The UEFI boot fallback** was checked with `make test-qemu-uefi`.

Revert scripts: each "revert" column is the exact change applied.

## Result

Every fix in the list has a test that fails when the fix is reverted. Three of them did not before this audit; C5 added the missing tests:

1. **Type 0 config for bus 1.** The QEMU mock answered endpoint config reads whatever the iATU type. `test_pcie_tegra_cold.c` now models the hardware (a Type 1 request reads all-ones) and adds `test_c8_bus1_config_requests_are_type0`.
2. **Two call sites no QEMU test reaches.** The UEFI stub's post-ExitBootServices re-check, and the lwIP `tcp_in.c` PAWS drop. New host check `make check-nic25-wiring` (`scripts/check-nic25-wiring.py`, self-test `scripts/tests/test-check-nic25-wiring.sh`), part of `make test`.
3. **Flap after a long-held lease.** `test_flap_after_long_bind_keeps_lease` passed with the fix reverted: SLIRP answers the DHCP REBOOT inside the same `net_poll`, before the fallback check runs. The test now holds RX for the flap poll (`fake_rx_hold`).

`check-pcie-c8-cold-order` now runs with `--strict` in the Makefile.

## Table

| Fix | Test | Revert applied | Reverted -> failed? | Evidence line |
|---|---|---|---|---|
| C8 REFCLK un-override before PERST# | `make check-pcie-c8-cold-order` (`--strict`) | delete `pinmux &= ~APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN;` in `tegra_pcie_c8_cold_run_ops` | yes | `tegra_pcie_c8_cold_run_ops: no refclk_unoverride step found` / `perst_deassert at ...c8_cold.c:864 ... comes before any refclk_unoverride` |
| vpcie3v3 (PAA.05) before PERST# | `make check-pcie-c8-cold-order` (`--strict`) | `brc = tegra_pcie_c8_vpcie3v3_enable(o, dt, r);` -> `brc = TEGRA_PCIE_OK;` | yes | `no vpcie3v3_enable step found` / `perst_deassert ... comes before any vpcie3v3_enable` |
| C8 MMIO guard wiring (rtldiag) | `make check-c8-guard` | `pcie_c8_mmio_guard("rtldiag")` -> `PCIE_C8_OK` | yes | `check-c8-guard: cmd_rtldiag: ... reached before pcie_c8_mmio_guard()` |
| Distinct guard codes (-21 kexec vs -20 not powered; #1235 lesson) | `test_c8_guard.c` | `pcie_c8_mmio_check` returns `REFUSED_NOT_POWERED` on a kexec boot | yes (A) | `test_c8_guard.c:122 Expected: -21 Actual: -20` `[FAIL] test_kexec_refuses_without_power_query` (also `test_guard_follows_c8_predicate`) |
| Type 0 config for bus 1 | `test_pcie_tegra_cold.c` (mock now models Type 1 = all-ones; new `test_c8_bus1_config_requests_are_type0`) | `ATU_TYPE_CFG0 0x4u` -> `0x5u` (CFG1) | yes (B) | `test_pcie_tegra_cold.c:354 Expected: 0 Actual: -33` `[FAIL] test_c8_cold_run_reaches_l0_and_enumerates`; `[FAIL] test_c8_bus1_config_requests_are_type0` |
| MSI target page reserved from the PMM | `test_c8_msi_page_reserved_from_pmm` | `tegra_pcie_c8_msi_page()` returns the old fixed `0x80D10000` | yes (B) | `test_pcie_tegra_cold.c:646 - page + 4096u <= st.heap_start` |
| C8 endpoint-ready gate | `test_pcie_tegra_cold.c` | `tegra_pcie_c8_access_begin` no longer tests `g_ready` | yes (A) | `test_pcie_tegra_cold.c:746 - !(m_access_seen_open)` `[FAIL] test_c8_access_refused_until_enumerated` (also `_after_failed_enumeration`, `test_c8_noenum_run_leaves_endpoint_unusable`) |
| C8 access counter (power-off drains users) | `test_pcie_tegra_cold.c` | `c8_access_drain` returns true at once | yes (C) | `test_pcie_tegra_cold.c:696 - m_end_at_ev >= 0` `[FAIL] test_c8_power_off_waits_for_endpoint_access`; `:720 Expected: -36 Actual: 0` `[FAIL] test_c8_power_off_drain_timeout_refuses` |
| EFI prereloc safety rule (ConventionalMemory only) | `test_efi_reloc.c` | rule relaxed to `efi_mem_type_free_after_ebs` (the pre-review rule) | yes (A) | `test_efi_reloc.c:264 - only ConventionalMemory allows the stub copy` `[FAIL] test_prereloc_type_matrix` (also `_one_busy_page_vetoes`) |
| EFI post-EBS re-check (function) | `test_prereloc_final_downgrade` | `efi_prereloc_final` returns the pre-EBS decision unchanged | yes (B) | `test_efi_reloc.c:399 Expected: 4 Actual: 2` |
| EFI post-EBS re-check (call site in `efi_stub_entry`) | `make check-nic25-wiring` (new) | delete `prereloc = efi_prereloc_final(...)` | yes | `efi_stub_entry: no 'prereloc = efi_prereloc_final(prereloc, ...)' after efi_exit_boot()` |
| EFI boot.S fallback copy | `make test-qemu-uefi` (vetoed relocated boot) | `b.eq .Lefi_copy_done` -> `b .Lefi_copy_done` (never copy in boot.S) | yes | in-place and stub-relocated boots pass; the vetoed boot prints `[slmos] reloc: boot.S copy, caches off (test veto)`, `C calling ExitBootServices`, then `Synchronous Exception at 0x00000000400100FC`; `make: *** [Makefile:1011: test-qemu-uefi] Error 1` |
| RTL ring logic (ownership, wrap) | `test_rtl8168_ring.c` | `rtl_tx_reap` ignores DescOwn | yes (C) | `test_rtl8168_ring.c:154` `[FAIL] test_rtl_tx_reap_stops_at_owned` (driver tests `test_rtl_tx_full_ring_busy_then_reap_frees`, `test_rtl_send_sg_zero_copy_with_header_copy` fail too) |
| Reset order (CmdReset before ring re-arm) | `test_rtl8168_hw.c` | `rings_reset()` moved before `rtl_hw_nic_reset()` | yes (A) | `test_rtl8168_hw.c:1081 - nic.first_reset_seq < first_arm_seq` `[FAIL] test_rtl_reset_cmdreset_precedes_ring_writes` |
| Re-open after a lost bracket | `test_rtl8168_hw.c` | drop `ops->clear_lost()` in `rtl_reopen_run` | yes (B) | `test_rtl8168_hw.c:1590 Expected: 0 Actual: -5` `[FAIL] test_rtl_reopen_after_lost_bracket_succeeds` |
| Held-pbuf lifetime | `test_rtl8168_hw.c` | `rings_reset()` releases held frames at once (reset context) | yes (B) | `test_rtl8168_hw.c:1461 Expected: 0 Actual: 1` `[FAIL] test_rtl_held_frames_released_after_reset_and_when_down` |
| TX stall after link loss: link-down reset | `test_rtl8168_hw.c` | `rtl_dev_reset(dev, RTL_RESET_LINK_DOWN)` -> `RTL_OK` | yes (B) | `test_rtl8168_hw.c:1697 Expected: 1 Actual: 0` `[FAIL] test_rtl_link_down_stops_tx_and_clears_ring_without_tx_timeout` (also `test_rtl_fast_flap_clears_rings_before_carrier`, `test_rtl_link_down_reset_retries_when_busy`) |
| TX stall after link loss: link-up MAC restart | `test_rtl8168_hw.c` | `rtl_dev_reset(dev, RTL_RESET_LINK_UP)` -> `RTL_OK` | yes (B) | `test_rtl8168_hw.c:1801 - !(rtl_dev_carrier(&dev))` `[FAIL] test_rtl_link_up_restart_retries_when_busy` (also `test_rtl_no_tx_posted_before_first_link_up`) |
| VLAN VID != 0 dropped, VID 0 kept | `test_rtl8168_hw.c` | VLAN filter disabled (`if (0 && ...)`) | yes (A) | `test_rtl8168_hw.c:691` `[FAIL] test_rtl_recv_vlan_filter_drops_vid_keeps_priority_tag`; `:743` `[FAIL] test_rtl_recv_drops_errors_vlan_fragments_and_oversize` (the printed "Expected: 90 Actual: 90" is a Unity double-evaluation, #1303) |
| RX checksum: IP-only frames are not failures | `test_rtl8168_hw.c` | `rtl_rx_csum_status` returns BAD for a frame with no TCP/UDP checksum | yes (A) | `test_rtl8168_hw.c:1058 Expected: 0 Actual: 2` `[FAIL] test_rtl_rx_csum_decode_matches_r8168` |
| Carrier contract: bounce between polls replayed | `test_net_link.c` | replay block disabled | yes (A) | `test_net_link.c:121 Expected: 1 Actual: 0` `[FAIL] test_bounce_between_polls_is_replayed` (also `test_linklog_marks_replayed_bounce`, `test_netif_multi` `test_link_events_and_counters_per_iface`) |
| No-cable boot does not arm the DHCP budget | `test_net.c` / `test_net_link.c` | `slot_dhcp_check_timeout` ignores `dhcp_timeout_armed` | yes (B) | `test_net.c:1329` `[FAIL] test_net_dhcp_fallback_while_link_down` (the network then stayed down, so `test_cable_absent_boot_does_not_block` was ignored in that run) |
| Flap after a long-held lease keeps it | `test_flap_after_long_bind_keeps_lease` (strengthened) | `net_link_went_up` keeps the old `dhcp_start_time` | yes (D); **no** before the C5 change (C) | `test_net_link.c:361 - NET_DHCP_FAILED should not equal info.dhcp_status` |
| Attach race (driver init once) | `test_netif_multi.c` | `net_attach_pending` no longer honours `s->attaching` | yes (A) | kernel panic `stack overflow: SP is outside current task's stack` in `test_attach_inits_driver_once` (nested attach recursion); suite aborted |
| TTL 64 | `test_default_ttl_is_64` | `IP_DEFAULT_TTL 64` -> `255` | yes (B) | `test_netif_multi.c:614 Expected: 64 Actual: 255` |
| PAWS (pure rule) | `test_tcp_paws.c` | `slm_tcp_paws_reject` always passes | yes (C) | `test_tcp_paws.c:24 Expected: 1 Actual: 0` `[FAIL] test_older_tsval_is_rejected` (also `test_stale_ts_recent_is_ignored`) |
| PAWS (lwIP call sites) | `make check-nic25-wiring` (new) | `if (tcp_paws_drop)` -> `if (0)`; and separately `tcp_paws_drop = 1;` removed | yes | `tcp_process: no 'if (tcp_paws_drop)' between tcp_parseopt(pcb) and the SYN handling`; `tcp_parseopt: the slm_tcp_paws_reject() branch does not set tcp_paws_drop = 1` |
| iperf3 protocol | `test_iperf3.c` | UDP connect reply `0x39383736` -> `0x36373839` | yes (C) | `test_iperf3.c:464 - memory mismatch` `[FAIL] test_udp_handshake_bytes` |
| Bulk protocol | `test_bulk_xfer.c` | reply separator `' '` -> `','` | yes (C) | `test_bulk_xfer.c:37 - strings not equal` `[FAIL] test_reply_line_format` |
| Pump: no lost wakeup | `test_pump_wake_not_lost` | `task_sleep_ms` ignores `TASK_FLAG_WAKEUP_PENDING` | yes (B) | `test_netif_multi.c:597 - wake before sleep was lost` (also `test_scheduler` `test_task_sleep_wake_before_sleep_sets_pending`) |

## Batches

| Batch | Reverts |
|---|---|
| A | ready gate, guard codes, reset order, VLAN, RX csum, bounce replay, flap-long-bind, attach race, PAWS pure, iperf3, bulk, EFI rule. The attach-race panic stopped the suite after `test_netif_multi`, so PAWS, iperf3 and bulk were re-run in C; flap-long-bind was masked by the bounce revert and re-run in C and D |
| B | Type 0, MSI page, link-up restart, link-down reset, re-open lost bracket, held pbuf, no-cable DHCP budget, TTL, pump wakeup, EFI final re-check |
| C | ring reap, access drain, flap-long-bind (not caught: led to the test change), PAWS pure, iperf3, bulk |
| D | flap-long-bind alone, with the strengthened test |

## Suite results after the audit (all reverts restored, 2026-11-30)

Run one at a time under the build lock, on this branch (merge of `nic-25/rtl8168-uefi` at 46d58589 plus the C5 changes):

| Run | Result |
|---|---|
| `make test` (QEMU ARM64) | PASSED, exit 0; `test_c8_bus1_config_requests_are_type0` and the strengthened `test_flap_after_long_bind_keeps_lease` pass |
| `make kernel` + `make test-qemu-uefi` | PASS (in-place, relocated and fallback-relocated UEFI boots, model delivery) |
| `make check-braces` | 0 violations, 0 files unparsed |
| `make test AI_SCHED=ON` | PASSED, exit 0 |
| `make kernel PLATFORM=RASPI5` | built, exit 0 |
| `make kernel PLATFORM=X86_64` | built, exit 0 |

The known QEMU litmus flake (#1230) did not appear in these runs.

## Not counted as fixes, noted

- `bulk_xfer.c` `next_span()` (hashing never crosses a 1 MiB block) is static and untested directly; `test_chunked_hash_equals_oneshot` checks the SHA-256 property it relies on, not the clipping.
- `check-c8-guard.py` prints its regex in one message (`brtl8169_w+s*(`), cosmetic.
- Unity's `TEST_ASSERT_EQUAL_*` evaluate `actual` twice, so a failing side-effecting call prints a wrong value: #1303.
