# Linux reference: 1 GiB bulk with the fixed bulk_xfer.py

Date: 2026-12-01, 08:42-08:48 UTC. DUT: jetson-nano-2 booted from the SD
card (stock L4T, kernel 5.15.148-tegra, r8168, `/` on /dev/mmcblk0p1,
nvpmodel 25W, cpufreq schedutil, see `dut_cpufreq.txt`). Server: test-pc
(root@192.168.4.136, net.core.wmem_max 212992, tcp_wmem max 4194304).
Link 1000 Mb/s full duplex (`ethtool.txt`).

## Method

Setup as in `tools/final_linux_run.sh`: Wi-Fi off, the USB CDC-ECM
adapter unmanaged and down, so the DUT is reachable only through the
RJ45; the server's ARP entry for 192.168.4.93 is the RJ45 MAC
3c:6d:66:b5:49:08 (`neigh.txt`, `setup.txt`). Protocol and commands as
in the `bulk` and `bulk_back` stages of `tools/net_bench.sh`, but with
the tool and a fresh 1 GiB `/dev/urandom` file (sha256
a6c70cb4...b8b3cdf) in a private directory on both hosts. `dut-serve`
accepts one connection, so it is restarted before each to-DUT run.
Scripts: `scripts/run.sh` (setup, 5 to-DUT, 3 from-DUT),
`scripts/run2.sh` (5 more to-DUT, same boot and setup),
`scripts/run3.sh` (same-boot A/B against the old sender).

Tool: `tools/bulk_xfer.py` at commit a47d65ec (no SO_SNDBUF on the
sending socket), sha256
`dc9a50093c66e84a7822899e2ab032513ea2f2b38527a0e6cc5186d865985111`.
Old tool for the A/B (`a47d65ec^`, SO_SNDBUF 4 MiB, clamped to ~416 KB
on test-pc), sha256
`20b98a5f61fc35a324ed917fab624f50d70b9969cf2a913dd224bbe90a3900af`.
The DUT side (`dut-serve`, `dut-send`) is identical in both versions;
the A/B used the fixed file on the DUT.

## Results (every run sha_match true / sha256 equal to the file)

| Set | Runs (s) | Median (s) |
|-----|----------|-----------:|
| to-DUT, set 1 (`bulk_to_dut_runs.jsonl`) | 9.134, 9.319, 9.320, 9.321, 9.319 | 9.319 |
| to-DUT, set 2 (`bulk_to_dut_runs_set2.jsonl`) | 9.319, 9.321, 9.320, 9.321, 9.321 | 9.321 |
| to-DUT, all 10 fixed-tool runs | | 9.320 (921.6 Mbit/s) |
| from-DUT control (`bulk_from_dut_runs.jsonl`) | 9.143, 9.131, 9.146 | 9.143 |
| A/B old sender (`bulk_to_dut_ab_old_vs_fixed.txt`) | 9.326, 9.327, 9.328 | 9.327 |
| A/B fixed sender, interleaved | 9.320, 9.320, 9.322 | 9.320 |

Counters (`counters_before.txt`, `counters_after.txt`,
`counters_after_set2.txt`): no RX/TX errors, drops, missed or overruns.

## Observations

- With the fixed tool, Linux receives 1 GiB in 9.32 s in 9 of 10 runs
  (921.6 Mbit/s); one run (set 1, run 1) took 9.134 s.
- On this boot the old sender gives the same 9.33 s, so the earlier
  9.127 s reference (`../bulk_to_dut.json`) is not reproduced with
  either tool here: the Linux to-DUT time on this boot is set by the
  Linux receiving side, not by the sender's buffer. Cause not
  investigated (cpufreq schedutil, policy4 at 729.6 MHz when sampled,
  is one candidate).
- from-DUT (9.13-9.15 s) matches the earlier reference (9.172 s).
