# C3 builder brief: capability re-check, jetson-nano-2, UEFI-direct

Read `docs/archive/structural/parity-2/common-rules.md` first; it applies
in full.

## Scope

Every row of `docs/archive/structural/parity-0.md` §3 (Jetson matrix) whose
**U** column is ✅ (B14 counts: #1308 fixed it, `efi_rng=32B`), checked on
jetson-nano-2 after UEFI-direct boots. Camera rows C1-C4 are out of scope
here (no camera on nano-2; component C4 covers them on nano-1). Rows that
are tooling, not a board capability (T2-T7, B17, G20, B11, B5's
"kexec code also runs" notes), get a one-line reason in the checklist
instead of a check, unless a board command shows them.

The checklist must include at least these rows:
6 CPUs online (and NDIVs equal); HW timer preemption; EMC floor (3199 MHz);
fan; BPMP; RNG line (`efi_rng=32B`, no RNG WARN); `usertest`, `mmaptest`,
`userelf`; `/boot/models` listing; `slm launch` of the real Qwen2.5-1.5B
model on the GPU program with decode tok/s (p1-p3 greedy, 256 tokens, as in
`docs/design/slm-gpu-program.md` "Measurements on SLM-OS": `slm reset 0`,
`slm prompt 0 --raw --max 256`, `slm gpu profile 0`; prompts in
`bench/475/prompts/` of the main checkout
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/bench/475/prompts/`);
MNIST GPU pipeline; `gpu use sched on`; eviction Q-net on the GPU;
`nvgpu oplib` smoke; `nvgpu cold recover`; networking smoke (#1312) with
usb0 and eth0 iperf3 from test-pc.

Baselines the critic will use (don't grade against them yourself; record
the numbers): Qwen decode 53.0 tok/s (flag below 47.7); usb0 iperf3 from
test-pc rx 306.2 / tx 326.8 Mbit/s (#1333 after-table, 3 x 10 s TCP,
medians; bar rx >= 275.6, tx >= 294.1); eth0 941.3 / 940.4.

## Layout: 5 cold boots

- **Boots 1-2: `production.bin`** (installed as `SLMOS.efi` by C2, which
  hands you the board at the SLM-OS shell). Every checklist row except the
  networking smoke and iperf3, on each boot. Qwen tok/s comes from these
  boots. Boot = `power_cycle` from the running SLM-OS, capture to `slmos>`.
- **Boots 3-5: `sshd.bin`**, as a session image, one per boot: reach SD
  Linux (F11 path), `scripts/jetson-uefi-deploy.sh --session 192.168.4.5 ~/slmos-ref/derivatives/parity-2/images/sshd.bin`
  (the script reboots into it once). On each: the networking smoke (all 12
  checks: skill "Networking smoke mode", `scripts/tests/jetson-uefi-net-smoke.sh --ifconfig <file> --require eth0,usb0 --password <pw>`)
  and iperf3 from test-pc to usb0 and to eth0, 3 x 10 s TCP each direction
  (`iperf3 -c <ip> -t 10 -J` and `-R`, from test-pc over ssh, JSON saved),
  medians reported, same method as #1333 (`docs/evidence/usb0-1318/` on
  main shows it). On boot 3 also: the RNG line and the `/boot/models`
  listing.
- Every row records the boot number and the image sha it ran on.

## Phase A (now, no lab): the checklist

Before any lab work, write `docs/archive/structural/parity-2/C3/checklist.md`:
one row per capability: matrix ID, command(s) exactly as typed, the
**expected line or number** that counts as a pass (a regex or a literal,
taken from the docs or earlier captures, with its source cited), which boots
it runs on, and the timeout. Sources: `docs/deploy/jetson-uefi-direct.md`
("What works", the command tables), `docs/fact-sheets/*.md`,
`docs/networking.md`, `docs/design/slm-gpu-program.md`,
`kernel/src/help.c`, `kernel/src/shell_sys.c` (read-only). Where you can't
find an expected line, say so in the row. Then **stop and report** that the
checklist is ready; the orchestrator commits it before your lab time, so
the critic can see the expected values came first. Don't change it after
that; if a row turns out wrong, add a dated note under it, keep the
original.

## Phase B (when the orchestrator hands you the board)

1. `run_health_check`, bindings/actuation. The board is at the SLM-OS
   shell on `production.bin` (C2's last boot): `kernel status`.
2. Boots 1-2 as above. Run the rows in checklist order; save the whole
   serial output of each boot (power-on capture plus every command reply)
   as `~/slmos-ref/derivatives/parity-2/C3/boot-0N.txt`.
3. Boots 3-5 as above, `boot-03.txt` ... `boot-05.txt`, iperf3 JSON under
   `~/slmos-ref/derivatives/parity-2/C3/iperf3/`, smoke output per boot.
4. **Final restore of jetson-nano-2** (the board started the run powered
   off): reach SD Linux; `--session-clear 192.168.4.5`;
   `--restore 192.168.4.5` (puts the original `SLMOS.efi` back over C2's
   production image); `--check 192.168.4.5 <SLMOS.efi sha from C1's before-check.txt>`
   -> `after-check.txt`; compare with C1's `before-check.txt` (identical
   except BootCurrent). Then `ssh root@192.168.4.5 'systemctl poweroff'`,
   wait for ping to stop, `power_off(jetson-nano-2)`.

## Hand back (`docs/archive/structural/parity-2/C3/tables.md` and final message)

- One table: row ID / capability / boot / image sha / command / observed
  line or number (verbatim) / capture path and line number.
- Qwen: per run (p1-p3 x boots 1-2): decode tok/s, TTFT, prefill, and the
  `slm gpu` clocks read after.
- iperf3: per boot and direction, the 3 runs and the median, usb0 and eth0;
  smoke per-check lines for each boot.
- `power-ups.tsv`, `esp-transactions.tsv` with totals; `after-check.txt`
  beside C1's before; deviations with reasons; issues filed.
