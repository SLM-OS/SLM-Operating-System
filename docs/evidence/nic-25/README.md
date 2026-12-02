# #25 evidence: native Ethernet (RTL8168 on PCIe C8) under UEFI-direct boot

Evidence for GitHub #25 (epic #1252 item a): the Jetson Orin Nano
Super Developer Kit's RJ45 driven by SLM-OS after a UEFI-direct boot,
compared axis by axis with stock Jetson Linux on the same board
(jetson-nano-2) and the same lab server (test-pc).

| Path | Contents |
|---|---|
| [`PROGRESS.md`](PROGRESS.md) | Settled decisions, measured Linux facts, per-component status and critic verdicts, lead to-do list, and every change made to jetson-nano-2 (as found and after). Start here. |
| [`linux-reference/`](linux-reference/) | The benchmark side: `bundle.json` (one key per axis) and `raw/` (registers, config space, DT supplies, ethtool, cold boots, DHCP, ping, iperf3, 1 GiB, link flap) captured under L4T 36.4.7 with Realtek's `r8168` |
| [`slmos/c1/`](slmos/c1/) | PCIe C8 cold bring-up: registers and config space in the Linux formats, 10 cold boots to L0, boot timeline, MSI-X burst, MSI target page; `critic/` holds the derived slices given to the critic (cold-boot timing, interrupt evidence) |
| [`slmos/c2/`](slmos/c2/) | RTL8168 driver: MAC/PHY/MMD/EEE dumps, ethtool, stats, ping, iperf3 copy vs scatter-gather, link flap before and after the TX-stall fix, recovery torture, PHY ROM vs RAM code A/B, VLAN 5 test |
| [`slmos/c3/`](slmos/c3/) | Network integration and performance: the network bench bundle (DHCP, ping, iperf3 TCP/UDP both ways, 1 GiB, error counters, netem 5 ms), `pump_ab/` (net_pump cadence A/B) and `tuning-log.md` |
| [`slmos/c4/`](slmos/c4/) | Robustness and boot paths: 10 cold and 10 warm boots, kexec refusal, operator link flaps, cable-absent boot, `boot-config.md` (jetson-nano-2 BootOrder, ways back to SD Linux), `hw-plan.md` |
| [`slmos/c5/`](slmos/c5/) | Tests and documentation: the #25 issue body (`issue-25-body.md`, with the original as `issue-25-body.before.md`), the regression-test audit (`regression-audit.md`), and the ring-header draft handed to C2 |
| [`tools/`](tools/) | Capture and analysis scripts used for both sides (`linux_regs.sh`, `net_bench.sh`, `bulk_xfer.py`, `make_bundle.py`, `flap_analyze.py`, `dhcp_wire_time.py`, `c1_capture.py`, `c2_capture.py`, `scrub.py`, ...) |

Bundle format: `bundle.json` with one key per axis (value, unit, raw
samples) plus `raw/` text files whose names and line format match the
Linux reference counterparts, so the two sides can be compared blind.

Narrative documentation: [`docs/networking.md`](../../networking.md)
("Onboard RJ45"), [`docs/jetson-pcie-investigation.md`](../../jetson-pcie-investigation.md),
[`docs/deploy/jetson-uefi-direct.md`](../../deploy/jetson-uefi-direct.md),
[`docs/fact-sheets/networking.md`](../../fact-sheets/networking.md).
