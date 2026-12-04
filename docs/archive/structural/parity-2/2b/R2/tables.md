# R2 builder tables: #1339 `slm xload` (parity row B13)

Facts and counts only; the critic grades. Checklist: `2b/checklists.md` §R2
(be0d04d1) and Amendment 1 (14553c2c): the UEFI attempts run on R3's two
cold `sshd.bin` boots after the R3 steps; the kexec boot is `sshd.elf` of
the same build via `slmos-kexec`, xload over usb0. Raw evidence:
`~/slmos-ref/derivatives/parity-2b/R2/` (per attempt `<boot>-xload-<k>.txt`,
`-list-<k>.txt`, `-unload-<k>.txt`; attempt 5 `-launch.txt`, `-prompt.txt`,
`-close.txt`; `<boot>-summary.txt`; `<boot>-fixture.sha256`).

Fixture: `scripts/fixtures/slm/tiny_qwen2.gguf`, 773,280 B, sha256
32ed6cfdbb148f6f87e2a9bcce88acdb116fa2611692979fc2574115a8fe4247.
Client: `timeout 120 python3 scripts/tools/slm-xload.py <ip> tiny<k> <gguf>`
from the dev host; shell commands through a raw TCP client to port 2323
(script `r2-xload.sh`, copied into the evidence index).

## Boots

| Boot | Image | Path | How it came up | Capture | Host address |
|---|---|---|---|---|---|
| uefi-01 | `sshd.bin` b7841fae71d39ec5 | UEFI-direct | R3 boot 1, cold | `R3/boot-01.txt` | eth0 192.168.4.93 |
| uefi-02 | `sshd.bin` | UEFI-direct | R3 boot 2, cold | `R3/boot-02.txt` | eth0 192.168.4.93 |
| kexec-01 | `sshd.elf` 1a08c14efb0a8547 (sha256 on SD Linux after scp + sync equals the local file: `R2/kexec-01-elf-staging.txt`, extracted from the session log, note 3) | kexec | `power_cycle` 04:30:3x + F11 -> SD Linux 04:32:03 (`5.15.148-tegra`); `setsid nohup slmos-kexec /root/slmos-parity2b-sshd.elf`; `kexec_core: Starting new kernel` | `R2/kexec-01.txt` (354 lines; banner `build 20261204034434 (94f8d160)`, `Boot source: direct load`, `rj45: kexec boot ... rc=-21`, DHCP usb0 192.168.4.5) | usb0 192.168.4.5 |

## R2.1 / R2.2 / R2.4 per attempt

"done" = the client printed `kernel: SLM-XLOAD done received=773280` and
`[slm] loaded handle=0`. "hang" = exit 124 after 120 s.

| Boot | k | Start (UTC) | xload | Client output after `ready` | `slm list` row | `slm unload` |
|---|---|---|---|---|---|---|
| uefi-01 | 1 | 04:09:1x | done, exit 0 | done + loaded | `0 qwen2 266 0 tiny1` | `Unloaded SLM handle 0` |
| uefi-01 | 2 | 04:09:13 | **hang**, exit 124 | `kernel: slmos>` | `0 qwen2 266 0 tiny2` | `Unloaded SLM handle 0` |
| uefi-01 | 3 | 04:11:13 | **hang**, exit 124 | `kernel: slmos>` | `0 qwen2 266 0 tiny3` | `Unloaded SLM handle 0` |
| uefi-01 | 4 | 04:13:1x | done, exit 0 | done + loaded | `tiny4` | `Unloaded SLM handle 0` |
| uefi-01 | 5 | 04:13:1x | done, exit 0 | done + loaded | `tiny5` | `Unloaded SLM handle 0` |
| uefi-02 | 1 | 04:27:2x | done, exit 0 | done + loaded | `tiny1` | `Unloaded SLM handle 0` |
| uefi-02 | 2 | 04:27:2x | done, exit 0 | done + loaded | `tiny2` | `Unloaded SLM handle 0` |
| uefi-02 | 3 | 04:27:2x | done, exit 0 | done + loaded | `tiny3` | `Unloaded SLM handle 0` |
| uefi-02 | 4 | 04:27:28 | **hang**, exit 124 | `kernel: slmos>` | `tiny4` | `Unloaded SLM handle 0` |
| uefi-02 | 5 | 04:29:2x | done, exit 0 | done + loaded | `tiny5` | `Unloaded SLM handle 0` |
| kexec-01 | 1 | 04:34:22 | done, exit 0 (0.1 s, 13.61 MB/s) | done + loaded | `tiny1` | `Unloaded SLM handle 0` |
| kexec-01 | 2 | 04:34:2x | done, exit 0 | done + loaded | `tiny2` | `Unloaded SLM handle 0` |
| kexec-01 | 3 | 04:34:2x | done, exit 0 | done + loaded | `tiny3` | `Unloaded SLM handle 0` |
| kexec-01 | 4 | 04:34:24 | **hang**, exit 124 | `kernel: slmos>` | `tiny4` | `Unloaded SLM handle 0` |
| kexec-01 | 5 | 04:36:2x | done, exit 0 | done + loaded | `tiny5` | `Unloaded SLM handle 0` |

Exact start/end times are in the last line of each `-xload-<k>.txt`.
Hangs: uefi-01 2/5, uefi-02 1/5, kexec-01 1/5. After every hang `slm list`
showed the model (`Loaded SLMs (1):`) and the next attempt loaded normally.

## R2.3 generation (attempt 5)

| Boot | `slm launch 0` | `slm prompt 0 --max 8 "hello"` | `slm close 0` |
|---|---|---|---|
| uefi-01 | `[slm] session=0 backend=GPU program(launches=33 barriers=24 batch=64 arena=0MB weights=4KB) ...` | 12 bytes of text, `[slm] ttft=1 ms decode=3441.630 tok/s total=3 ms tokens=8 bytes=12 stop=max`, `slmos>` | `Closed session 0` |
| uefi-02 | same backend line | `ttft=1 ms decode=3321.490 tok/s total=3 ms tokens=8 bytes=12 stop=max`, `slmos>` | `Closed session 0` |
| kexec-01 | `[slm] session=0 backend=CPU(no GPU ops available) ...` | 14 bytes of text, `ttft=267 ms decode=316.089 tok/s total=290 ms tokens=8 bytes=14 stop=max`, `slmos>` | `Closed session 0` |

The checklist's "path line" is the `backend=` field of the session line
(`kernel/src/slm_shell.c:661-662`); `[slm-launch-path]` exists only in the
test kernel (`kernel/tests/test_slm_shell.c:394`), so an sshd image never
prints it (corrected after critic r1). The text is the tiny test model's
(random weights), so its content is not meaningful. Outside the bar: the
kexec arm launched `backend=CPU(no GPU ops available)`, the UEFI arm
`GPU program`.

## Notes (added after critic r1)

1. Deviation, not declared before the run: the checklist's shell steps
   (`slm list`, `launch`, `prompt`, `close`, `unload`) ran through the raw
   TCP client (`scripts/rawtcp.py`) on port 2323 of the same host address
   as the xload, not through labctl `serial_send`; no serial capture covers
   the xload windows. The replies are the shell's own, saved by the client.
2. Amendment 1 says the UEFI attempts run "after every R3 step"; on both
   boots they ran after R3.11 and before R3.12 (`iperf3d stop`).
3. The kexec ELF staging (`scp`, `sync`, `sha256sum` on SD Linux next to
   the local `sha256sum`, at 04:32:03Z) was printed to the operator's tool
   output only; `scripts/extract-elfstage.py` pulled that call and its
   result verbatim from the session's machine-written log into
   `R2/kexec-01-elf-staging.txt`. Both hashes:
   1a08c14efb0a8547f10608a8072dd541123f2800ff42fae23367e7368c48562d.

## What the hang is

Every hang, on both paths, prints `kernel: slmos>` as the line after
`ready`. That line is the client's `done` print (`slm-xload.py:234-236`
prints the last line of the buffer `recv_until(b"SLM-XLOAD done")`
returned), and that call returns only when `SLM-XLOAD done` is in the
buffer: the kernel replied, and the done line, the load banner and the
prompt came in one read. `recv_until` drops the bytes after the match (its
docstring names this), so the next `recv_until(b"slmos>")` (line 242) waits
for a prompt that has already been consumed, for `--load-timeout` 600 s,
and `timeout 120` ends it. This matches #1339's title. Classification per
the checklist: hang on UEFI and on kexec = boot-agnostic; commented on
#1339 (issuecomment-7401440959), left open.
