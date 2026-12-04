# Kexec sunset Phase 3, P3: map of the deleted tests (#1252)

One row per test that the benchmark sha
`2d6d4d0193b18db9e38deb6b1190cb0f30959ee2` has and this branch does not
(a name diff of the two trees over the host harnesses, kernel suite and
runtime: 55 names, 54 rows here plus the one rename below).
Line numbers are at the benchmark sha. "§6.1 row" names the row of
`docs/archive/structural/parity-0.md` §6.1 that deletes the code the test
covered; "Tests" is §6.1's closing test list. The eight tests under
"Deleted by P2 outside §6.1" have no §6.1 row; their "Source" column gives
where the deletion is argued. Paths without a directory are under
`kernel/gpu/nvidia/`.

One name in that diff is a rename, not a deletion, and has no row:
`test_kexec_refuses_without_power_query` (`kernel/tests/test_c8_guard.c`,
body function `_body`) is now `test_non_uefi_boot_refuses_without_power_query`,
with the same body and assertions.

The tests in every section except "Deleted by P2 outside §6.1" were deleted in commit "tests: remove dead kexec tests (parity-0 §6.1 list)" (P2's copy, `c89eb4c7`, on this branch; P3's duplicate `86be96a6` is on `kexec-sunset/p3-tests` only).

## `host-tools/gsp-harness/test_ga10b_bringup.c`

| Test | file:line | Covered | §6.1 row |
|---|---|---|---|
| `test_inherit_happy_path` | `test_ga10b_bringup.c:889` | `ga10b_bringup_inherit` (`ga10b_bringup.c:1042`) | `ga10b_bringup.c`: `ga10b_bringup_inherit`, ...; Tests `test_inherit_*` |
| `test_inherit_rejects_priv_lockdown` | `test_ga10b_bringup.c:909` | `ga10b_bringup_inherit` | same |
| `test_inherit_rejects_fecs_not_ready` | `test_ga10b_bringup.c:924` | `ga10b_bringup_inherit` | same |
| `test_inherit_rejects_gpccs_not_ready` | `test_ga10b_bringup.c:938` | `ga10b_bringup_inherit` | same |
| `test_reserve_all_kinds_covers_eviction_and_sched` | `test_ga10b_bringup.c:2355` | `ga10b_reserve_handoffs_in_range` (`ga10b_handoff_reserve.c:988`) | `ga10b_handoff_reserve.c` + `.h` (inherited-GPU PMM reserves); Tests `test_reserve_*` |
| `test_reserve_all_kinds_eviction_only` | `test_ga10b_bringup.c:2411` | `ga10b_reserve_handoffs_in_range` | same |
| `test_reserve_all_kinds_picks_first_valid_per_kind` | `test_ga10b_bringup.c:2443` | `ga10b_reserve_handoffs_in_range` | same |
| `test_reserve_all_kinds_no_resident_reserves_every_inst` | `test_ga10b_bringup.c:2481` | `ga10b_reserve_handoffs_in_range` | same |
| `test_reserve_all_kinds_none_found` | `test_ga10b_bringup.c:2506` | `ga10b_reserve_handoffs_in_range`, `ga10b_boot_handoff_reset_for_test` (`ga10b_handoff_reserve.c:979`) | same |
| `test_resolve_handoff_prefers_boot_record` | `test_ga10b_bringup.c:2528` | `ga10b_resolve_handoff_of_kind` (`ga10b_bringup.c:1522`); `ga10b_reserve_handoffs_in_range`, `ga10b_boot_handoff_phys` (`:968`), `ga10b_boot_handoff_scan_ran` (`:973`) in `ga10b_handoff_reserve.c` | `ga10b_bringup.c`: `ga10b_resolve_handoff_of_kind`; `ga10b_handoff_reserve.c`; Tests `test_resolve_handoff_prefers_boot_record` |
| `test_gmmu_enum_visits_every_table_and_leaf` | `test_ga10b_bringup.c:2701` | `ga10b_gmmu_enum_pages` (`ga10b_gmmu_enum.c:141`) | `ga10b_gmmu_enum.c` (only caller is `ga10b_handoff_reserve.c`); inside Tests' `:2287-2830` range |
| `test_gmmu_enum_rejects_invalid_pdb` | `test_ga10b_bringup.c:2738` | `ga10b_gmmu_enum_pages` | same |
| `test_gmmu_enum_table_budget_stops_fanout` | `test_ga10b_bringup.c:2760` | `ga10b_gmmu_enum_pages` | same |
| `test_reserve_channel_vm_pins_tables_and_leaves` | `test_ga10b_bringup.c:2792` | channel-VM arm of `ga10b_reserve_handoffs_in_range` (walks `ga10b_gmmu_enum_pages`) | `ga10b_handoff_reserve.c`; `ga10b_gmmu_enum.c`; Tests `test_reserve_*` |
| `test_reserve_channel_vm_dedups_resident` | `test_ga10b_bringup.c:2849` | same | same |
| `test_reserve_channel_vm_runs_after_named_buffers` | `test_ga10b_bringup.c:2886` | same | same |
| `test_scanner_finds_magic_at_start` | `test_ga10b_bringup.c:2917` | `ga10b_find_handoff_in_range` (`ga10b_bringup.c:1380`) | `ga10b_bringup.c`: `ga10b_find_handoff_in_range`; Tests `test_scanner_*` |
| `test_scanner_finds_magic_midrange` | `test_ga10b_bringup.c:2936` | `ga10b_find_handoff_in_range` | same |
| `test_scanner_returns_zero_on_miss` | `test_ga10b_bringup.c:2955` | `ga10b_find_handoff_in_range` | same |
| `test_scanner_skips_between_pages` | `test_ga10b_bringup.c:2971` | `ga10b_find_handoff_in_range` | same |
| `test_scanner_empty_range` | `test_ga10b_bringup.c:2990` | `ga10b_find_handoff_in_range` | same |
| `test_scanner_kind_finds_first_matching` | `test_ga10b_bringup.c:3019` | `ga10b_find_handoff_of_kind_in_range` (`ga10b_bringup.c:1501`) | `ga10b_bringup.c`: `ga10b_find_handoff_of_kind_in_range`; Tests `test_scanner_*` |
| `test_scanner_kind_returns_zero_when_kind_absent` | `test_ga10b_bringup.c:3049` | `ga10b_find_handoff_of_kind_in_range` | same |
| `test_scanner_kind_skips_invalid_handoff` | `test_ga10b_bringup.c:3079` | `ga10b_find_handoff_of_kind_in_range` | same |
| `test_scanner_kind_legacy_zero_is_mnist` | `test_ga10b_bringup.c:3104` | `ga10b_find_handoff_of_kind_in_range` | same |
| `test_l2_flush_early_issues_ops_in_order_and_polls` | `test_ga10b_bringup.c:3952` | `ga10b_kexec_l2_flush_early_with` (`ga10b_handoff_reserve.c:1077`), `ga10b_kexec_l2_flush_early_status` (`:1072`) | `ga10b_handoff_reserve.c` + `.h` (early L2 flush); Tests `test_l2_flush_early_*` |
| `test_l2_flush_early_reports_timeout_and_continues` | `test_ga10b_bringup.c:3978` | same | same |
| `test_l2_flush_early_skips_on_poison_and_zero` | `test_ga10b_bringup.c:4001` | `ga10b_kexec_l2_flush_early_with` | same |
| `test_l2_flush_early_verdict_requires_done_with_inherited_gpu` | `test_ga10b_bringup.c:4015` | `ga10b_l2_flush_early_verdict` (`ga10b_handoff_reserve.c:1135`) | same |
| `test_l2_flush_early_warns_when_inherit_finds_late_context` | `test_ga10b_bringup.c:4042` | `ga10b_l2_flush_early_warn_late` (`ga10b_handoff_reserve.c:1147`) | same |
| `test_inherit_calls_l2_flush_early_warn_late` | `test_ga10b_bringup.c:4061` | source order inside `ga10b_bringup_inherit`: the warn-late call before its `ga10b_l2_evict_sysmem()` | `ga10b_bringup.c`: `ga10b_bringup_inherit`; `ga10b_handoff_reserve.c`; Tests `test_inherit_*` / `test_l2_flush_early_*` |
| `test_l2_flush_early_called_before_pmm_init` | `test_ga10b_bringup.c:4095` | source order in `kernel_main`: `ga10b_kexec_l2_flush_early()` after `vmm_init()`, before `ga10b_kexec_handoff_register_reserves()` and `pmm_init()` | `ga10b_handoff_reserve.c` + `.h`; "calls at `main.c:446-447`"; Tests `test_l2_flush_early_*` |

Helpers removed with them: `reserves_at`, `plant_reservable_handoff`,
`vm_fake_*`, `enc_*`, `vm_build_tree`, `vm_log_visit`, `vm_count_visit`,
`reserved_covers`, `reserve_index`, `plant_handoff`, `code_line_starts`, the
`l2m_*` mock and the recording state of the `pmm_user_reserve_add` /
`ga10b_gmmu_walk` / `ga10b_test_phys_read64` mocks (now link-only stubs).

## Deleted by P2 outside §6.1 (`host-tools/gsp-harness/test_ga10b_bringup.c`)

Deleted in P2's commit `716f35a6` with the code they covered, the
single-shot launch path's sema pushbuffer builder and payload picker
(callers at the benchmark: `ga10b_bringup.c:3849` and `:3905`). Neither
function is in §6.1; P2's `residue.md:40-41` argues their removal. At this
branch's head neither name is in the kernel tree.

| Test | file:line | Covered | Source |
|---|---|---|---|
| `test_launch_kernel_with_sema_pb_size` | `test_ga10b_bringup.c:1775` | `GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS` == 24, the size of `ga10b_build_launch_kernel_with_sema_pushbuffer`'s output (`ga10b_bringup.c:1991`) | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |
| `test_launch_kernel_with_sema_pb_layout` | `test_ga10b_bringup.c:1784` | `ga10b_build_launch_kernel_with_sema_pushbuffer`: 14-dword prefix equal to the plain launch, then the REPORT_SEMAPHORE payload, address and EXECUTE (RELEASE, ONE_WORD) methods | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |
| `test_launch_kernel_with_sema_pb_idempotent` | `test_ga10b_bringup.c:1846` | `ga10b_build_launch_kernel_with_sema_pushbuffer`: same inputs give the same pushbuffer | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |
| `test_launch_kernel_with_sema_pb_payload_passthrough` | `test_ga10b_bringup.c:1860` | `ga10b_build_launch_kernel_with_sema_pushbuffer`: caller payload lands at `pb[15]` unchanged | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |
| `test_pick_launch_payload_v3_uses_fallback` | `test_ga10b_bringup.c:2123` | `ga10b_pick_launch_payload` (`ga10b_channel_handoff.h:689`): v3 handoff ignores `expected_payload`, returns the fallback | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |
| `test_pick_launch_payload_v4_zero_uses_fallback` | `test_ga10b_bringup.c:2137` | `ga10b_pick_launch_payload`: v4 with `expected_payload == 0` returns the fallback | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |
| `test_pick_launch_payload_v4_uses_field` | `test_ga10b_bringup.c:2151` | `ga10b_pick_launch_payload`: v4 non-zero `expected_payload` is returned | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |
| `test_pick_launch_payload_future_version_uses_field` | `test_ga10b_bringup.c:2170` | `ga10b_pick_launch_payload`: v5 treated like v4 | P2 `716f35a6`, `P2/residue.md:40-41` (not a §6.1 row) |

## `host-tools/gsp-harness/test_ga10b_ce.c` and `ce_stubs.c`

The whole file, its link stubs (`ce_stubs.c`, 31 lines) and the Makefile
target `test-ga10b-ce`.

| Test | file:line | Covered | §6.1 row |
|---|---|---|---|
| `test_ce_pb_dwords_constant` | `test_ga10b_ce.c:46` | `GA10B_CE_MEMCPY_PB_DWORDS` (`ga10b_ce.h`) | `ga10b_ce.c` + `.h` (helper-bounce copy engine); Tests "all of `test_ga10b_ce.c` and `ce_stubs.c`" |
| `test_ce_class_id_is_amper_dma_copy_b` | `test_ga10b_ce.c:53` | `ga10b_ce.h` class id | same |
| `test_ce_subchannel_is_4` | `test_ga10b_ce.c:59` | `GA10B_CE_SUBCHANNEL` | same |
| `test_ce_method_offsets_match_clc7b5` | `test_ga10b_ce.c:69` | `ga10b_ce.h` method offsets | same |
| `test_ce_launch_dma_flags_compose_expected_value` | `test_ga10b_ce.c:89` | `ga10b_ce.h` LAUNCH_DMA flags | same |
| `test_ce_launch_dma_src_dst_type_bits_independent` | `test_ga10b_ce.c:111` | `ga10b_ce.h` LAUNCH_DMA flags | same |
| `test_ce_build_pushbuffer_encoding` | `test_ga10b_ce.c:127` | `ga10b_build_ce_memcpy_pushbuffer` (`ga10b_ce.c:41`) | same |

## Kernel suite

| Test | file:line | Covered | §6.1 row |
|---|---|---|---|
| `test_l2_flush_early_ran_before_pmm_init` | `kernel/tests/test_gpu.c:855` (Jetson only) | `ga10b_kexec_l2_flush_early_status`, `ga10b_kexec_inherited_inst_block_phys` (`ga10b_handoff_reserve.c:1271`), `ga10b_boot_handoff_phys`, `ga10b_l2_flush_early_verdict` | `ga10b_handoff_reserve.c` + `.h`; Tests `test_gpu.c:847-880` |
| `test_attach_stale_hides_connected_device` | `kernel/tests/test_xhci_device.c:239` | `xhci_attach_step`, `XHCI_ATTACH_STALE` arm (`kernel/drivers/usb/xhci/xhci_attach.h:66`) | `xhci_device.c` ... `xhci_attach.h` STALE state; Tests `test_xhci_device.c:241, 313` |
| `test_attach_stale_unplug_advances_to_wait` | `kernel/tests/test_xhci_device.c:250` | `xhci_attach_step`, STALE -> WAIT_RECONNECT | same |
| `test_attach_full_replug_sequence` | `kernel/tests/test_xhci_device.c:311` | `xhci_attach_step` timeline starting in STALE | same |

The WAIT_RECONNECT and FRESH tests of `xhci_attach_step` stay
(`test_attach_wait_*`, `test_attach_fresh_*`, `test_attach_is_idempotent`).

## Runtime

| Test | file:line | Covered | §6.1 row |
|---|---|---|---|
| `kexec_reports_per_op_staging` | `runtime/src/slm/registry.rs:1567` | Four assertions on `gpu_load_message` with `program == false`. Three cover the weights-pool arms (`(300, 0)` "every tensor staged", `(10, 290)` "some tensors staged"), which P2 deletes. The fourth, `(0, 300)` containing "no weights pool and no GPU program" and "stays on CPU", covers the no-pool, no-program arm, which stays (`registry.rs:1146-1148` at P2's head) and is what QEMU, Pi 5 and x86-64 take | `registry.rs:1136-1160` per-op staging messages, narrowed by step0 D7 (`ForwardPath::PerOp` stays); Tests `registry.rs:1455`. **The fourth assertion is kept**, in P2's `no_pool_no_program_says_cpu` (`gpu_load_message_tests`, the only copy), which this branch extends with the `(0, 300)` text check |
| `try_from_kernel_returns_none_when_phys_is_zero` | `runtime/src/inference/gpu_slm.rs:887` | `Handoff::try_from_kernel` | `gpu_slm.rs` `Handoff`, `HandoffHeader`, `try_from_kernel`; Tests `gpu_slm.rs:887-890` |
| `handoff_header_size_matches_c_struct` | `runtime/src/inference/gpu_slm.rs:1028` | `HandoffHeader` size vs `HANDOFF_HEADER_SIZE_BYTES` (C `slm_gpu_handoff_v1_t`) | `gpu_slm.rs` `HandoffHeader`; `slm_ffi.c` row (`slm_gpu_handoff_v1_t` in `gpu_handoff.h`); Tests `gpu_slm.rs:1028-1037` |

## Kept tests changed so they no longer depend on deleted code

Not deletions; listed so the check above is complete. This branch
(`kexec-sunset/p3-tests-r2`) is stacked on P2's head `eecec332`, and P2's
versions of these changes are the ones on it (round 1's own versions, on
`kexec-sunset/p3-tests`, were dropped in the restack).

| Test | Change (P2's, kept) |
|---|---|
| `test_fecs_method_gateway_happy_path`, `_timeout`, `_rejects_null_sentinel` (`test_ga10b_bringup.c:975, 993, 1006` at the benchmark) | reached PMU_UP through `ga10b_bringup_inherit`; `drive_to_pmu_up` now sets the state directly. The tested function, `ga10b_bringup_address_space`, is kept |
| `test_l2_evict_call_sites_pinned_to_minimal` (`:4174`) | counted the evict in `ga10b_bringup_inherit`; now pins the one per-dispatch call in `ga10b_bringup.c` (1, was 2) |
| `test_phases_reject_wrong_state`, `test_phases_reject_null_bringup` (`:661`, `:686`) | their `ga10b_bringup_channel` calls (a §6.1 dead function) are gone (critic F2) |
| `gpu_load_message_tests::every_message_is_nul_terminated` (`registry.rs`) | the pool-arm rows, which now return `None`, are gone |
| `no_pool_no_program_says_cpu` (`registry.rs`, new on P2) | extended here with the `(0, 300)` assertions of `kexec_reports_per_op_staging` (see the Runtime table) |
