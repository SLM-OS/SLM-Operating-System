# Phase 2b checklists (written before any capture)

Board: jetson-nano-2, UEFI-direct, cold power-on unless stated. Every shell
command goes through labctl `serial_send` with `capture_until="slmos>"`.
Full serial captures from power-on go to
`~/slmos-ref/derivatives/parity-2b/<R>/`; summaries under
`docs/archive/structural/parity-2/2b/<R>/`.

## R1. Eviction on the GPU (parity row G5), `eviction.bin` (EVICTION_MODELS=ON)

2 cold boots: `eviction.bin` installed as `SLMOS.efi` (replacing deploy,
`BOOT=none`), powered with `power_off` / >= 45 s / `power_on` after the SD
Linux poweroff (boot 1, #1329) and `power_cycle` from a running SLM-OS
(boot 2).

| Step | Command | Expected (literal / regex) |
|---|---|---|
| R1.0 | boot lines | `/eviction-qnet-gpu: 9-op pipeline built \(v7, kind 2, stored\)/`; `kernel status` shows the R1 image's build stamp and sha |
| R1.1 | `eviction stats` | `Models:              trained (xgb + mlp)` (the `EVICTION_MODELS=ON` proof; `stubs` = image fault, stop) |
| R1.2 | `gpu use inference on` | reply recorded (master toggle, `help gpu`: eviction dispatch "also needs `inference` on") |
| R1.3 | `gpu use eviction on` | reply recorded, no `note: scaffold only` |
| R1.4 | `eviction policy mlp` | reply recorded |
| R1.5 | `bench eviction` | `[INFO] eviction GPU fastpath dispatching (kind=EVICTION_QNET, 8 rows)` (once per boot, `docs/eviction.md:682, 698`) |
| R1.6 | `eviction stats` | `/GPU dispatch:\s+attempts (\d+), ok (\d+) \(scores rejected 0\)/` with ok >= 1. Kexec-era reference for `bench eviction`: attempts 156, ok 1, 155 rate-limited (`docs/eviction.md:700-704`) |
| R1.7 | restore: `gpu use eviction off`, `gpu use inference off`, `eviction policy lru` | replies recorded |

Bar: R1.1, R1.5 and R1.6 (ok >= 1, scores rejected 0) on both boots.

## R2. #1339 `slm xload` (parity row B13)

Model: `scripts/fixtures/slm/tiny_qwen2.gguf` (773,280 B; sha256 recorded
before the run). Host: dev host, `timeout 120 python3
scripts/tools/slm-xload.py <ip> tiny<k> <gguf>`. Image: `production.bin`
(UEFI) and `production.elf` of the same build (kexec).

Per boot, 5 attempts k = 1..5 (the hang is timing-dependent; 5 tries give
it a chance to reproduce), each followed by `slm list` and
`slm unload <handle>`:

| Step | Command | Expected |
|---|---|---|
| R2.1 | xload (host) | exit 0; output has `kernel: SLM-XLOAD done received=773280` and `/\[slm\] loaded handle=(\d+)/`. Exit 124 with no done line = the #1339 hang; record whether `slm list` then shows the model |
| R2.2 | `slm list` | `/Loaded SLMs \(\d+\):/` and a row naming `tiny<k>` |
| R2.3 | (attempt 5 only, before unload) `slm launch <h>`, then `slm prompt <s> --max 8 "hello"` | launch prints a session id and its path line; prompt returns generated text and a tok/s line, then `slmos>`; `slm close <s>` |
| R2.4 | `slm unload <h>` | `Unloaded SLM handle <h>` |

UEFI: 2 boots (production, cold). Kexec: 1 boot of `production.elf` via
`slmos-kexec` from SD Linux (usb0 only, eth0 refused -21), same attempts.

Bar: on both UEFI boots, at least one xload completes (R2.1), the model
loads (R2.2) and the short generation runs (R2.3).

Classification: any hang on UEFI and on kexec = boot-agnostic (comment on
#1339, leave it open). Hang only on UEFI = parity blocker (cause, small fix
per the brief). No hang anywhere = not reproduced; reported as such.

## R3. Networking, `sshd.bin` (NET_SSHD=ON), 2 cold boots

`sshd.bin` installed as `SLMOS.efi` (replacing deploy, `BOOT=none`); boot 1
by `power_off` / >= 45 s / `power_on` after the SD Linux poweroff, boot 2 by
`power_cycle` from a running SLM-OS. Both are cold power-ons (check
`Boot-mode : Coldboot` in the capture).

| Step | Command | Expected |
|---|---|---|
| R3.1 | `ifconfig` (repeat up to 60 s) | `eth0: flags=UP,DHCP(bound)` and `usb0: flags=UP,DHCP(bound)`, each with `ether` and `inet` |
| R3.2 | `adduser root <pw>`; `iperf3d start` | `adduser root: ok`; iperf3d reply recorded |
| R3.3 | host: `IPERF3=<wrapper ssh root@192.168.4.136 iperf3> scripts/tests/jetson-uefi-net-smoke.sh --ifconfig <file> --require eth0,usb0 --password <pw>` | 12 lines `/net-smoke: (eth0\|usb0)\s+(dhcp\|ping\|arp\|tsh\|ssh\|iperf3)\s+PASS/` and `net-smoke: PASS` |
| R3.4 | eth0 iperf3: `docs/evidence/usb0-1318/bench.sh <dir> eth0:<eth0 ip>` (3 x 10 s each direction from test-pc) | medians recorded; `rx` = test-pc -> board, `tx` = board -> test-pc (`-R`) |
| R3.5 | `ifconfig eth0 down`; `ifconfig` | eth0 not UP / no inet; usb0 UP,DHCP(bound) |
| R3.6 | route and MAC, on test-pc: `ip route get <usb0 ip>`; `ping -c 2 <usb0 ip>`; `ip neigh show <usb0 ip>`; `ping -c 2 -W 1 <eth0 ip>` | route direct on test-pc's LAN interface; neighbour MAC == usb0's `ether` from R3.1; the eth0 address no longer answers |
| R3.7 | usb0 iperf3: `bench.sh <dir> usb0:<usb0 ip>` | medians recorded; after the run `ip neigh show <usb0 ip>` still usb0's MAC; board `ifconfig` shows usb0 RX/TX counters grown by >= the transferred bytes |
| R3.8 | `ifconfig eth0 up`; `ifconfig` (repeat up to 60 s) | eth0 UP,DHCP(bound) again |
| R3.9 | telemetryd: `telemetry server start`; host `timeout 8 nc <eth0 ip> 2325`; `telemetry server status`; `telemetry server stop` | banner `# SLM-OS telemetryd v1` and >= 1 line `/^tel\.[a-z]+ seq=\d+ ts=\d+/` on the host; status shows `delivered=` > 0 |
| R3.10 | telnet: host `telnet <usb0 ip> 2323` (scripted: wait for `slmos>`, send `kernel status`, read to `slmos>`, then close); serial `telnetd status` | `kernel status` reply with the R3 image's sha over telnet; `telnetd status` shows `accepted=` incremented |
| R3.11 | TCP shell: host raw TCP (no telnet negotiation) to `<eth0 ip>:2323`, send `kernel status`, read to `slmos>` | same reply over the raw TCP shell |
| R3.12 | cleanup: `iperf3d stop` | reply recorded |

Bar:
- R3.3 12/12 and `net-smoke: PASS` on both boots;
- usb0 (R3.7) median rx >= 275.6 and tx >= 294.1 Mbit/s on both boots
  (90 % of #1333's after-table, rx 306.2 / tx 326.8);
- eth0 (R3.4) median >= 900 Mbit/s both directions on both boots;
- R3.9, R3.10 and R3.11 pass on both boots.
Also recorded, not in the bar (the ruling's "usb0 transfer from the
board"): with eth0 down, `bulk send 192.168.4.136` 1 GiB board -> test-pc
over usb0, sha256 checked on test-pc.

## Amendment 1 (2026-12-04, before any R1-R4 capture)

Images, all from main **94f8d160** (session E's fix, PR #1345), clean tree,
`2b/images/build-summary.txt`: `production` 53223cb47f592266 / elf
45b0f9203531c7f7, `sshd` b7841fae71d39ec5 / elf 1a08c14efb0a8547,
`eviction` e382363d4b4a1976 / elf 47f726350e429208, `test` e311b3b3df3ecb7d
/ elf f94716a34d6f5994 (sha256, first 16 hex).

R2 image change, to save boots: the UEFI xload attempts run on R3's two
cold `sshd.bin` boots, after every R3 step on that boot; the kexec boot is
`sshd.elf` (same build) via `slmos-kexec` from SD Linux. Steps, expected
lines and bar are unchanged. On kexec the xload host address is usb0's
(eth0 is refused -21 after kexec).

R4 named intermittents: #1292 was closed by PR #1345, so the named
intermittents for C1 (a)/(d) are #1262 and #1284 only (brief: "#1292 only
if E didn't close it").
