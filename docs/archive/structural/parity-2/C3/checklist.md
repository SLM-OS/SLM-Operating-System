# C3 checklist: capability re-check, jetson-nano-2, UEFI-direct

Written 2026-12-02 by the C3 builder in Phase A, before any lab time, from
`docs/archive/structural/parity-0.md` §3 and the sources the brief names. It
is not edited after the orchestrator commits it. A row found wrong during
Phase B gets a dated note under it and the original text stays.

## Conventions

- **Images** (`~/slmos-ref/derivatives/parity-2/images/`, main 23786ed9):
  boots 1-2 run `production.bin` (sha256 `d4f4b915...0a994`) installed as
  `SLMOS.efi`; boots 3-5 run `sshd.bin` (sha256 `3d2c48c8...10314`) as a
  session image. Every boot: `kernel status` must show build sha
  **23786ed9**. Each recorded value carries its boot number and image.
- **Commands** are typed on the serial console with `serial_send`
  (`capture_until="slmos>"` unless the row gives another last line). The
  TCU input path can garble the first byte of a send (#475 follow-up
  integration MANIFEST, "Console note"), so each send starts with an empty
  line. A reply that is empty or belongs to the previous command is sent
  again and the resend is noted.
- **Expected** is the line or number that counts as a pass, as a literal
  (`"..."`) or a regex (`/.../`). `N` is any number and is recorded.
  Where no source gives an expected value, the row says so and only
  records the value.
- **Boot lines** (marked `boot:`) are read from the power-on capture of
  that boot (capture from `power_cycle` return to `slmos>`,
  `until_pattern="slmos>|Unhandled Exception|PANIC|panic|ABORT"`,
  timeout 180 s; documented boot time 56.6 s, `docs/deploy/jetson-uefi-direct.md:634`
  per parity-0 B1).
- Reference boot console used for the boot-line literals below:
  `docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt`
  (UEFI-direct, jetson-nano-2, 2026-12-01; cited as **RefBoot:line**). It
  predates #1308, so the RNG line comes from source instead.
- **Order**: the rows run in the order listed (steps S1-S30 on boots 1-2,
  then N-steps on boots 3-5). The Qwen runs come before any GPU-consumer
  toggle so the session runs on a fresh boot, as in the measurement it is
  compared with (`~/slmos-ref/derivatives/475-followups/hw-gate.md` §2-4).

## Boots 1 and 2 (`production.bin`, cold `power_cycle` from running SLM-OS)

### Boot capture (boot lines, every boot 1-5)

| Step | Row | Capability | Command | Expected (pass) | Source | Boots | Timeout |
|---|---|---|---|---|---|---|---|
| S1 | B1 | Boot to shell | `power_cycle(jetson-nano-2)`, then `serial_capture` as above; record seconds from `power_cycle` return to `slmos>` | `slmos>` reached; no `Unhandled Exception`, `PANIC`, `ABORT`. Boot time recorded (reference 56.6 s with the model read; 41.3-41.8 s `boot_test` runs in `docs/evidence/usb0-1318/README.md` "Reliability") | parity-0 B1; RefBoot:1420 | 1-5 | 180 s |
| S1 | B2 | EL2 + VHE entry, console | boot lines | `boot: "[INFO] Boot source: UEFI-direct (EFI stub)"` and `boot: "[INFO] Running at EL2 (VHE) on Jetson Orin Nano"`; serial input works (every later command answers) | RefBoot:1071, 1074; `jetson-uefi-direct.md` "What works" Console row | 1-5 | (S1) |
| S1 | B3 | 6 CPUs online, NDIVs equalised | boot lines | `boot: "[INFO] SMP: 5/5 secondary CPUs online"`, `"[INFO] SMP: total 6 CPUs active"`, five lines `/\[INFO\] cpufreq: CPU [1-5] NDIV 157 \(2009 MHz\) -> 135 \(1728 MHz\), matching CPU 0/`, `"[PASS] All 6 CPUs online"` | RefBoot:1191-1200; CLAUDE.md (UEFI-direct: lower from NDIV 157) | 1-5 | (S1) |
| S1 | B5 | Memory: PMM, NC block, page tables | boot lines | `boot: "[INFO] VMM tests passed"`, `"[INFO] PMM initialized (buddy allocator)"`, `/\[INFO\] PMM: DTB at 0x2679df000-.* is clear of every free block/`, `"[INFO] NC memory: 0xbde00000 - 0xbe000000 (2048 KB)"`; record `Free pages:` N. No expected line for "3 PMM regions" exists in the boot log (the region count is not printed); recorded as not checkable from the console | RefBoot:1121, 1130-1137, 1163 | 1-5 | (S1) |
| S1 | B6 | BPMP IVC + MRQ (at boot) | boot lines | `boot: "[INFO] BPMP init: rc=0"`, `"[INFO] BPMP: MRQ_PING round-trip OK"` | RefBoot:1237-1239 | 1-5 | (S1) |
| S1 | B7 | EMC floor (at boot) | boot lines | `boot: /\[INFO\] EMC: 204 MHz \(rc=0\) -> floor 3199 MHz, BPMP chose 3199, reads 3199 MHz \(rc=0\)/` and `/\[INFO\] EMC: 3199 MHz at the end of boot \(N checks, 0 drops\)/` | RefBoot:1240, 1381; CLAUDE.md (#1161) | 1-5 | (S1) |
| S1 | B8 | Fan (at boot) | boot lines | `boot: /\[INFO\] fan: PWM3 at 9600000 Hz \(pfm 0\), level N\/255, tachometer on/` | RefBoot:1242 | 1-5 | (S1) |
| S1 | B12 | Models at `/boot/models` (at boot) | boot lines | `boot: /\[INFO\] Boot model qwen2\.5-1\.5b-instruct-q4_k_m\.gguf: 1065 MiB at 0x[0-9a-f]+ \(stub read N ms, hash N ms, clean N ms; kernel verify N ms\)/` and `"[INFO]   1 boot model(s) at /boot/models"`; no `failed its check` | RefBoot:1128, 1211; `jetson-uefi-direct.md` "Models on disk"; `hw-gate.md` §2 | 1-5 | (S1) |
| S1 | B14 | Boot entropy seed | boot lines | `boot: /\[RNG\] init: source=\S+ rng_seed=0B kaslr_seed=0B efi_rng=32B/` and **no** `"[WARN] RNG firmware seed absent"`; stub line `"[slmos] rng: EFI_RNG_PROTOCOL seed, 32 bytes"` if the stub console is in the capture | `kernel/src/rng.c:306-317`, `kernel/src/main.c:530-540`; `docs/security.md:79-83`; `jetson-uefi-direct.md:128-136`. No hardware capture with `efi_rng=` found (searched `docs/evidence`, `~/slmos-ref/derivatives`): the expected value is from source and docs only | 1-5 (brief: boot 3 at least) | (S1) |
| S1 | G1 | GA10B cold bring-up | boot lines | `boot: "[INFO] ga10b-cold: step 13 (policies)"` and `"[INFO] GA10B cold bring-up complete — GPU compute available"`; `"[INFO] ga10b-cold: golden context image saved (0x7d500 bytes)"` | RefBoot:1264-1302; `jetson-uefi-direct.md` "GA10B cold bring-up" table | 1-5 | (S1) |
| S1 | G2 | Channel create (at boot) | boot lines | `boot: /\[INFO\] ga10b-cold: channel 1 \(TSG 1\) on the runlist, doorbell token 0x1, inst 0x[0-9a-f]+/` | RefBoot:1293 | 1-5 | (S1) |
| S1 | G3, G4, G5, G6 | Pipelines built at boot | boot lines | `boot: /\[INFO\] mnist-gpu: 8-op pipeline installed \(v7\)/`, `/sched-mlp-gpu: 8-op pipeline built \(v7, kind 1, stored\)/`, `/eviction-qnet-gpu: 9-op pipeline built \(v7, kind 2, stored\)/`, `/\[oplib-cold\] attached to channel 1 .* 6 ops at Simt/` | RefBoot:1295-1301 | 1-5 | (S1) |
| S1 | N1 | usb0 (boot lines) | boot lines | `boot: "[INFO] xhci: UEFI-direct boot — bringing XUSB up from cold"`, `/usb_core: hub port 3: CDC-ECM device — binding \(vid=0x0bda pid=0x8153\)/`, `"[INFO] Network interface initialized: usb0 (usb-cdc-ecm)"` | RefBoot:1308, 1379, 1402 | 1-5 | (S1) |
| S1 | N2 | eth0 (boot lines) | boot lines | `boot: /\[INFO\] pcie-c8: link up: LTSSM 0x11 Gen1 x1/`, `"[INFO] rj45: PCIe C8 powered; RTL8168 driver may register"`, `/\[INFO\] rtl8168: up, MAC 3c:6d:66:b5:49:08/`, `"[INFO] Network interface initialized: eth0 (rtl8168)"` | RefBoot:1247, 1306, 1407, 1409; `jetson-uefi-direct.md` "Onboard RJ45" (boot log lines) | 1-5 | (S1) |

> **Note 2026-12-03 (C3 builder, Phase B), S1 on boots 1-2:** boots 1 and 2 were
> powered and captured with `boot_test(runs=1, timeout=180, output_dir=/var/lib/labctl/output/parity-2-C3-boot0N)`
> rather than with `power_cycle` plus `serial_capture`. That is the same power cycle
> (15 s off) with the capture running from power-on, and `boot_test` reports the
> seconds to `slmos>` (42.9 and 43.0 s). Boots 3-5 were captured with `serial_capture`
> starting when the deploy script returned, so their captures begin in Linux's shutdown output.

### Shell checks

| Step | Row | Capability | Command(s) | Expected (pass) | Source | Boots | Timeout |
|---|---|---|---|---|---|---|---|
| S2 | — | Image identity | `kernel status` | build sha `23786ed9` | common-rules "Every boot" | 1-5 | 10 s |
| S3 | B2, B3, B4 | EL per CPU, NDIVs, tick counters (first sample) | `cpu`; note the time the reply arrives | `"  CPUs:        6 online / 6 total"`; six table rows `/\s+[0-5]\s+online\s+EL2h/`; NDIV line `cpu0=135/1728  cpu1=135/1728 ... cpu5=135/1728` (all six equal; 1728 MHz on UEFI); record each CPU's `Ticks` | `kernel/src/shell_sys.c:315-383`; `jetson-uefi-direct.md` "What works" CPUs row (1728 MHz); RefBoot:1193-1197 | 1, 2 | 10 s |
| S4 | B4 | HW timer preemption under a CPU-bound task on CPU 0 | `lua -e "local t=slm.uptime() while slm.uptime()-t<2000 do end print('spun')"`, then `cpu`; note reply times | `spun`; then every CPU's `Ticks` has advanced since S3 by about 100 per second of elapsed time (100 Hz, `"[INFO] Starting timer (100 Hz)..."` RefBoot:1391), CPU 0 included although the shell task never yielded for 2 s. Pass: each CPU's delta within ±20 % of 100 x elapsed seconds (builder's tolerance, no documented value) | `docs/fact-sheets/preemption.md:9-28` (100 Hz, every CPU since #1047; Pi 5 check "CPU 0 ticking in line with CPUs 1-3, and a 2 s non-yielding Lua loop completing", `:38-44`); `kernel/sched/sched.c:3087-3089` (per-CPU tick counter) | 1, 2 | 20 s |
| S5 | B10 | EL0-visible SCTLR controls uniform | `coherency regs` | Under VHE the live register is `SCTLR_EL2`: CPU 0 `0x0000000030c5183d`, CPUs 1-5 `0x0000000030c51835` (nTWE, nTWI, SA0 set on all six) | #1128 table ("Jetson, UEFI-direct" rows); line format from `docs/archive/coherency-gauntlet/c2-hw/jetson-kexec-regs.txt:8,21` | 1, 2 | 30 s |
| S6 | B6 | BPMP MRQ from the shell | `bpmp ping` | `"  bpmp_init:            rc=0"` and `"  MRQ_PING round-trip:  OK"` | `kernel/src/shell_sys.c:12374-12395` | 1, 2 | 10 s |
| S7 | B6, B8 | BPMP thermal query | `thermal` | one line with `cpu= gpu= soc0= soc1= soc2= tj=` each a number in C, no `=err` | `kernel/src/shell_sys.c:13329-13350`; `help thermal` | 1, 2 | 10 s |
| S8 | B8 | Fan under SLM-OS control | `thermal fan`; `thermal fan 128`; (5 s later) `thermal fan`; `thermal fan auto`; `thermal fan` | first: `/fan: auto pwm=N\/255 target=N hottest=N\.N C/`; after 128: `"fan: manual pwm=128/255 ..."` and `/fan: N rpm  CSR=0x[0-9a-f]{8}/` with rpm > 0; after auto: `fan: auto ...` again. rpm recorded; pass on rpm > 0 is the builder's tolerance, no documented value | `kernel/src/shell_sys.c:13382-13416`; `help thermal`; CLAUDE.md (#1105) | 1, 2 | 10 s each |
| S9 | B7 | EMC floor held | `clocks` | `/emc\s+3199 MHz/`, `/gpc0clk\s+1020 MHz/`, `/emc hold\s+floor 3199 MHz: N checks, 0 drops/` | `~/slmos-ref/derivatives/475-followups/integration/serial-20-clocks-and-slm-gpu-after.txt`; `help clocks` | 1, 2 | 10 s |
| S10 | B9 | EL0 task | `usertest` | `"[USERTEST] hello"` and `"usertest: ok"` | `kernel/src/user_smoke.c:30`; `kernel/src/shell_sys.c:686`; `help usertest` | 1, 2 | 10 s |
| S11 | B9 | EL0 mmap/munmap | `mmaptest` | `"[MMAPTEST] mmap+write+read+munmap ok"` and `"mmaptest: ok"` | `kernel/src/user_smoke.c:33`; `shell_sys.c:703` | 1, 2 | 10 s |
| S12 | B9 | EL0 ELF | `userelf` | `"[ELFTEST] hello from EL0 ELF"` and `"userelf: ok"` | `user/hello/main.c:18`; `shell_sys.c:722` | 1, 2 | 10 s |
| S13 | B12 | `/boot/models` listing | `ls /boot/models` | lists `qwen2.5-1.5b-instruct-q4_k_m.gguf` | `jetson-uefi-direct.md` "Models on disk" | 1, 2, 3 | 10 s |
| S14 | G1 | Cold bring-up state from the shell | `nvgpu cold` | `"cold: rc=0 done=policies"` (all steps done, so nothing re-runs) | `jetson-uefi-direct.md` #1092 table; `shell_sys.c:7323-7346` | 1, 2 | 20 s |
| S15 | G13, G8 | GPU program smoke (no model) | `slm gpu smoke` | `/slm gpu smoke: PASS, N launches, 0 bad elements, gpu N us \(N ns\/launch\)/` | `jetson-uefi-direct.md` "SLM GPU program" table; `kernel/src/slm_shell.c:1831` | 1, 2 | 30 s |

> **Note 2026-12-03 (C3 builder, Phase B), S2:** the banner and `kernel status` read
> `build 20261203065925 (23786ed9)` for `production.bin` (clean) and
> `build 20261203070115 (23786ed9-dirty)` for `sshd.bin`. The `-dirty` suffix on the
> sshd image is a build-tree property, not a different commit. Image identity
> for this run is the build stamp together with the deploy script's
> `esp: ... sha256=` line (`3d2c48c8f939d1b4` for `sshd.bin`).
>
> **Note 2026-12-03, all steps:** each shell command was sent in its own `serial_send`
> with data starting with `"\n"`, including S19, whose row specifies one send of
> three lines. A multi-line batch garbled on the TCU input path: the S4 batch on boot 1
> (logged as "S4 attempt", `boot-01.txt` line 1478) was resent one command at a time.
> Where `capture_until` matched the middle of a line, the cut is noted in the log.

### Qwen2.5-1.5B on the GPU program (G8, G13; steps S16-S20)

Procedure from `~/slmos-ref/derivatives/475-followups/hw-gate.md` §3-5 (the
procedure behind `docs/design/slm-gpu-program.md` "Measurements on SLM-OS").
Prompts: `/home/john/projects/CS-496-Capstone-SLM-Operating-System/bench/475/prompts/p{1,2,3}.txt`,
sha256 p1 `d182eeb3...cbaea0`, p2 `52f9851f...fe11f3`, p3 `9c4d95b6...b9ad0`
(taken 2026-12-02). Prompt line per run:
`python3 -I ~/slmos-ref/derivatives/475-followups/tools/prompt-cmd.py --json <prompt file>`.

| Step | Row | Capability | Command(s) | Expected (pass) | Source | Boots | Timeout |
|---|---|---|---|---|---|---|---|
| S16 | B7 | Clocks before the runs | `clocks` | `emc 3199 MHz`, `gpc0clk 1020 MHz` | `hw-gate.md` §3 | 1, 2 | 10 s |
| S17 | B12, G8 | Zero-copy load from `/boot/models` | `slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf` | `/\[slm\] zero-copy from boot memory, N ms/` (reference ~346 ms) and `/\[slm\] loaded handle=0/` | `kernel/src/boot_models.c:327`; `hw-gate.md` §3; `jetson-uefi-direct.md` "Models from disk" row | 1, 2 | 30 s |
| S18 | G8 | GPU program built | `slm launch 0 --ctx 512 --sampler greedy --gpu on` | `/backend=GPU program\(launches=N barriers=N batch=64 arena=NMB weights=64KB\)/` (reference `launches=423 barriers=310 batch=64 arena=19MB`); a `backend=CPU(...)` line is a fail | `kernel/src/slm_shell.c:662`; `hw-gate.md` §3 | 1, 2 | 30 s |
| S19 | G8, G13 | Decode tok/s, p1-p3, greedy, 256 tokens | per prompt pN (N = 1, 2, 3), one `serial_send` of three lines: `slm reset 0`, the printed `slm prompt 0 --raw --max 256 "..."` line, `slm gpu profile 0`; `capture_until="last prefill \d+ rows gpu \d+ us"` | summary `/\[slm\] ttft=N ms  decode=N\.NNN tok\/s  total=N ms tokens=256 bytes=N stop=max/`; profile `/last prefill 64 rows gpu N us/` (`rows` must be 64, proves the prompt arrived whole). Recorded: decode, TTFT, prefill = `last prefill` us / 1000. Baseline for the critic: 53.0 tok/s, flag below 47.7 (brief; `docs/design/slm-gpu-program.md:73-75`); last gate 53.61-53.71 tok/s, TTFT 70-71 ms, prefill 67.8-68.1 ms (`~/slmos-ref/derivatives/475-followups/integration/g1-table.txt`). Reply text and byte count recorded; compared byte for byte with `integration/serial-{10,13,16}-greedy-p{1,2,3}-r1-reply.txt` (bytes 1376 / 1221 / 1277) for information only | `kernel/src/slm_shell.c:967`; `runtime/src/slm/gpu_program.rs:1283`; `hw-gate.md` §4 | 1, 2 (one run of each prompt per boot) | 40 s per run |
| S20 | B7, G8 | Clocks and path after the runs | `slm stats 0 --gpu`; `clocks`; `slm gpu` | `"clocks   : EMC 3199 MHz, GPC 1020 MHz"`; `emc 3199 MHz`, `0 drops`; `"clocks: EMC 3199 MHz, GPC 1020 MHz"` and `/session 0: GPU program, gpu_tokens=N cpu_tokens=0/` | `hw-gate.md` §5; `kernel/src/slm_shell.c:1637`; `integration/serial-20-clocks-and-slm-gpu-after.txt` | 1, 2 | 10 s each |
| S21 | — | Close the session | `slm close 0` | `"Closed session 0"` | `integration/serial-30-close-and-launch-default.txt` | 1, 2 | 20 s |

### GPU consumers (steps S22-S30)

| Step | Row | Capability | Command(s) | Expected (pass) | Source | Boots | Timeout |
|---|---|---|---|---|---|---|---|
| S22 | G6 | Operator library on the cold channel | `nvgpu oplib cold`; `nvgpu oplib status` | `/attached: channel 1 .* active=yes/`, pool and cbuf `GPU walk ->` equal to their phys, `weights pool: none`; `/GPU staging: pool gpu_va=0x[0-9a-f]+/` | `jetson-uefi-direct.md` "Operator library on the cold channel" table | 1, 2 | 10 s each |
| S23 | G6 | `nvgpu oplib` smoke | `nvgpu oplib smoke 0`, `... 2`, `... 3`, `... 5`, `... 6`, `... 12` (six sends); `nvgpu oplib dispatch-rmsnorm 4 16` | each smoke `/smoke: op_kind=N dispatched: PASS \(N output bytes verified zero\)/`; `"dispatch-rmsnorm: PASS — GPU wrote output"` | same table; `kernel/src/shell_sys.c:8192, 8391`; PR #1095 Verification ("all six `nvgpu oplib smoke` ops PASS") | 1, 2 | 15 s each |
| S24 | G3 | MNIST GPU pipeline | `lua -e "local b,a=slm.gpu_run_mnist() print(a, b and #b)"` | `3	40` (argmax 3, 40 logit bytes) | PR #1091 Verification ("`slm.gpu_run_mnist()` argmax 3", 10/10 boots); PR #1095 ("GPU MNIST argmax 3"); `kernel/src/lua_slm.c:678-712` | 1, 2 | 15 s |
| S25 | G4, G5 | Sched and eviction GPU pipelines vs CPU reference | `nvgpu cold check` | `/check sched: PASS - argmax 8/` and `/check eviction: PASS - row 0 score bits 0x3f2c733./` | `jetson-uefi-direct.md` #1092 table; `shell_sys.c:6674, 6692` | 1, 2 | 30 s |
| S26 | G4 | Scheduler MLP served on the GPU | `sched stats` (record `Policy:`); `gpu use inference on`; `gpu use sched on`; `sched policy ai_mlp`; `bench sched-policy`; `sched stats`; then restore: `gpu use sched off`, `sched policy <recorded>` | after the bench, under `GPU dispatch (ai_mlp):` `/Attempts:\s+N, ok N, fallback N/` with ok > 0 | `jetson-uefi-direct.md` #1092 table ("`ok` > 0 under `GPU dispatch (ai_mlp)`"); `shell_sys.c:9485-9490`; memory note: `bench sched-policy` with `ai_mlp` makes GPU attempts, `bench smp` does not | 1, 2 | 10 s each; `bench sched-policy` 180 s (no documented duration) |
| S27 | G5 | Eviction Q-net served on the GPU | `gpu use eviction on`; `eviction policy mlp`; `bench eviction`; `eviction stats`; then restore: `gpu use eviction off`, `eviction policy lru` (build default, `EVICTION_DEFAULT_POLICY=lru` in `images/build-production.log:55`) | `/GPU dispatch:\s+attempts N, ok N \(scores rejected 0\)/` with ok > 0 (kexec-era reference for `bench eviction`: 156 attempts, ok 1, `docs/eviction.md:700-704`) | `jetson-uefi-direct.md` #1092 table ("`ok` > 0, `scores rejected 0`"); `shell_sys.c:10024`. Note: `help gpu` says eviction GPU dispatch needs `EVICTION_MODELS=ON`; `production.bin` is built without it, but the `mlp` policy is compiled unconditionally (`runtime/src/mm/eviction/registry.rs:125`). If the policy or the dispatch is refused, that is recorded as observed | 1, 2 | 10 s each; `bench eviction` 180 s (no documented duration) |
| S28 | G3 | MNIST after a kind switch (sched, eviction ran on the channel) | `lua -e "local b,a=slm.gpu_run_mnist() print(a, b and #b)"` | `3	40` | `jetson-uefi-direct.md` #1092 ("MNIST, `gpu use sched` and `gpu use eviction` share the one channel and switch freely"); PR #1095 ("MNIST 0.41 ms after switching back") | 1, 2 | 15 s |
| S29 | G2 | Host and compute submits on the cold channel | `nvgpu submit`; `nvgpu submit-compute` | `/submit: rc=0, state=N/`; `/submit-compute: rc=0, state=N/` (state recorded; no documented value) | `jetson-uefi-direct.md` "GA10B cold bring-up" ("Smoke checks after boot"); PR #1091 Verification; `shell_sys.c:7453, 7526` | 1, 2 | 15 s each |
| S30 | G13 | Weights pool on the cold channel | `nvgpu oplib wpool 64`; `nvgpu weights-pool smoke 0x1000` | `/\[weights-pool\] smoke PASS — N B byte-exact .* via GPU page-table walk .* \(cold channel\)/` | `jetson-uefi-direct.md` operator-library table (`smoke PASS ... via GPU page-table walk ... (cold channel)`); `shell_sys.c:9088` | 1, 2 | 20 s each |
| S31 | G9 | Channel recovery by hand | `nvgpu cold recover`; `nvgpu cold recover status`; `nvgpu cold check`; `lua -e "local b,a=slm.gpu_run_mnist() print(a, b and #b)"` | `"nvgpu cold recover: ok"`; `/recoveries: 1, channel up, epoch N/` and a line `/0: epoch N why N level [12] rc 0/`; then `check sched: PASS`, `check eviction: PASS`, `3	40` (consumers correct after the recovery). Reference: level-1 recovery of an idle channel ~0.5-0.57 ms (`docs/design/slm-gpu-program.md:156, 163`) | `jetson-uefi-direct.md` "SLM GPU program" table (`nvgpu cold recover`); `shell_sys.c:7013-7075` | 1, 2 | 20 s each |
| S32 | B7, B8 | End-of-boot state | `clocks`; `thermal fan` | `emc 3199 MHz`, `0 drops`; `fan: auto ...` | as S8, S9 | 1, 2 | 10 s each |

> **Note 2026-12-03 (C3 builder, Phase B), S24, S28, S31 (MNIST):** the row's command
> `lua -e "local b,a=slm.gpu_run_mnist() ..."` returns `attempt to call a nil value
> (field 'gpu_run_mnist')`: `slm.gpu_run_mnist` is registered only in the admin
> library (`kernel/src/lua_slm.c:4853`, added when `admin` is true at `:4958`).
> The same script was run with `lua-admin -e` on both boots.
>
> **Note 2026-12-03, S26:** `bench sched-policy` prints no "no winning policy" or
> "Winner" line, so a `capture_until` on those words never matches (boot 1 ran the
> full 180 s). The values recorded are `sched stats` `Policy:` and `Attempts:`
> before and after.
>
> **Note 2026-12-03, S27:** `eviction stats` reports `Models: stubs` and
> `GPU dispatch: attempts 0, ok 0` after `bench eviction` with `gpu use eviction on`
> and `eviction policy mlp` on both boots. The benchmark's best policy was `lfu`
> (97 faults). The eviction Q-net was not served on the GPU in this step.

## Boots 3, 4, 5 (`sshd.bin` session image)

Each boot: reach SD Linux by the F11 path (skill Step 2J.1), then
`scripts/jetson-uefi-deploy.sh --session 192.168.4.5 ~/slmos-ref/derivatives/parity-2/images/sshd.bin`
(one row in `esp-transactions.tsv`; the script reboots into the image
once), capture that boot as S1, then the rows below.

| Step | Row | Capability | Command(s) | Expected (pass) | Source | Boots | Timeout |
|---|---|---|---|---|---|---|---|
| N0 | — | Boot lines and image | S1 boot lines; `kernel status` | as S1 (B14 and B12 boot lines read on every boot, required on boot 3); sha 23786ed9; the deploy script's `esp: ... sha256=` names `sshd.bin` (`3d2c48c8...`) | common-rules "Images" | 3, 4, 5 | 180 s / 10 s |
| N0b | B12 | `/boot/models` listing | `ls /boot/models` | as S13 | as S13 | 3 | 10 s |
| N1 | N1, N2, N3 | Both interfaces bound | `ifconfig` (repeat until both show the flag; eth0 binds a few seconds after the prompt), reply saved to a file | `eth0: flags=UP,DHCP(bound)...` and `usb0: flags=UP,DHCP(bound)...`, each with `ether` and `inet` lines | skill "Networking smoke mode" step 2; `scripts/tests/jetson-uefi-net-smoke.sh:57-68` | 3, 4, 5 | 10 s per try, 60 s total |
| N2 | N3 | SSH user, iperf3 server | `adduser root <random pw>`; `iperf3d start` | `"adduser root: ok"`; iperf3d start reply recorded (no documented literal) | skill smoke step 3 | 3, 4, 5 | 10 s each (scrypt N=2^15 may take longer: 30 s for `adduser`) |
| N3 | N5, N1, N2, N3, N4 | Networking smoke, 12 checks (#1312) | host: `IPERF3=<wrapper> scripts/tests/jetson-uefi-net-smoke.sh --ifconfig <file> --require eth0,usb0 --password <pw>`, where `<wrapper>` is a scratchpad script `exec ssh root@192.168.4.136 iperf3 "$@"` (approved by the orchestrator 2026-12-02, as in #1333's runs). The smoke's iperf3 check therefore runs from test-pc; the other five checks per interface (dhcp, ping, arp, tsh, ssh) run from the dev host | 12 lines `/net-smoke: (eth0\|usb0)\s+(dhcp\|ping\|arp\|tsh\|ssh\|iperf3)\s+PASS/` and `"net-smoke: PASS"` | `docs/evidence/usb0-1318/raw/smoke-run1.txt`; skill smoke step 4 | 3, 4, 5 | 120 s |
| N4 | N4 | iperf3 from test-pc, 3 x 10 s TCP each direction, usb0 and eth0 | host: `docs/evidence/usb0-1318/bench.sh ~/slmos-ref/derivatives/parity-2/C3/iperf3/boot-0N usb0:<usb0 ip> eth0:<eth0 ip>` (runs `ssh root@192.168.4.136 "iperf3 -c <ip> -t 10 -J"` and `-R`, 2 s apart, three rounds, JSON per run; prints the medians) | rate = `end.sum_received.bits_per_second`; per boot and direction the three runs and the median. Baselines for the critic (brief; `docs/evidence/usb0-1318/README.md` "After the fix"): usb0 rx 306.2 / tx 326.8 Mbit/s, bar rx >= 275.6, tx >= 294.1; eth0 941.3 / 940.4 (no bar given) | `docs/evidence/usb0-1318/bench.sh`, `README.md` | 3, 4, 5 | ~150 s per bench (12 runs x 10 s + gaps) |
| N3b | B13 | Model upload over VFS (`slm xload`) | host: `python3 scripts/tools/slm-xload.py <eth0 ip> tiny scripts/fixtures/slm/tiny_qwen2.gguf` (773,280 B, sha256 recorded before the run); then serial: `slm list`; then `slm unload <N>` | script output shows the kernel lines `"SLM-XLOAD done received=773280"` and `/\[slm\] loaded handle=N/`; `slm list` prints `/Loaded SLMs \(N\):/` and a row whose `Idx` is that handle; `slm unload <N>` prints `"Unloaded SLM handle N"`. Note: the orchestrator's text says `slm close <N>`, but `slm close` takes a session (`"Closed session 0"`, S21) and a loaded model is released with `slm unload` (`kernel/src/slm_shell.c:634`); `slm unload` is the command typed | `scripts/tools/slm-xload.py` docstring (wire protocol: `SLM-XLOAD ready`, `SLM-XLOAD done received=<total>`, `[slm] loaded handle=<idx>`); `kernel/src/slm_shell.c:516, 548`; earlier run of the tool: `~/slmos-ref/derivatives/475-followups/1169/host-xload.txt` (kexec, Qwen, usb0) | 3, 4 | 120 s (no documented time for this file; 1.1 GB took ~10 min over usb0 before #1318) |
| N4b | N4 | 1 GiB bulk transfer to and from the board, usb0 and eth0 | setup once (on test-pc, the server the tool was measured from, "stock test-pc" in its comments): `scp docs/evidence/nic-25/tools/bulk_xfer.py root@192.168.4.136:/tmp/parity2-bulk_xfer.py`; `ssh root@192.168.4.136 'head -c 1073741824 /dev/urandom > /tmp/parity2-1g.bin && sha256sum /tmp/parity2-1g.bin'`. Per interface (usb0, then eth0): serial `bulk listen`; host `ssh root@192.168.4.136 python3 /tmp/parity2-bulk_xfer.py send <if ip> /tmp/parity2-1g.bin` (to board); host `ssh root@192.168.4.136 python3 /tmp/parity2-bulk_xfer.py recv 300` started in the background, then serial `bulk send 192.168.4.136` (from board); serial `bulk status`; serial `bulk free`. Cleanup after boot 4: `ssh root@192.168.4.136 rm -f /tmp/parity2-bulk_xfer.py /tmp/parity2-1g.bin` | to board: JSON line with `"bytes": 1073741824` and `"sha_match": true`; from board: JSON line with `"bytes": 1073741824` and `"sha256"` equal to the file's sha256; `bulk status` prints sizes, times, Mbit/s and sha256 (recorded). Times recorded: eth0 reference 9.140-9.147 s to board, 9.142-9.143 s from board (`docs/evidence/nic-25/final/slmos/bulk_fix/run1-3`), Linux to-board 9.127-9.320 s; usb0 has no documented bulk time (about 28 s expected at the iperf3 rate, not a bar) | `docs/networking.md:1212-1243` ("Bulk transfer (1 GiB axis)"), `:887`; `help bulk` (`kernel/src/help.c:883-896`); `docs/evidence/nic-25/tools/bulk_xfer.py` docstring | 3, 4 | to board 120 s (usb0) / 30 s (eth0); recv 300 s |
| N5 | — | Clean up | `iperf3d stop`; on failure also `net status` | reply recorded | skill smoke steps 5-6 | 3, 4, 5 | 10 s |

> **Note 2026-12-03 (C3 builder, Phase B), N4b:** `bulk send <ip>` has no interface
> option (`help bulk`), and eth0 carries the `DEFAULT` flag with both NICs on
> 192.168.4.0/24. The "usb0 from board" leg therefore probably left on eth0
> (941.0 Mbit/s on boots 3 and 4, against usb0 iperf3 tx of about 327). That is
> an inference, not a measurement, and the usb0 from-board direction is not
> measured. The to-board legs go to the interface's own IP and are per interface.
>
> **Note 2026-12-03, N3b on boot 4:** `slm-xload.py` printed `kernel: slmos>` as its
> "done" line and hung until `timeout 300` killed it (exit 124). `slm list` then
> showed handle 0 `tiny`, so the kernel side loaded the model. Filed #1339 (host
> tool; replies coalesced into one recv). Not rerun.
>
> **Note 2026-12-03, N3 on boot 3:** the first smoke run failed both iperf3 checks
> because the builder's wrapper script was not executable (`Permission denied`).
> The wrapper was fixed with `chmod +x` and the smoke rerun; both outputs are kept.

## Matrix rows with U = ✅ that get no board check

| Row | Reason |
|---|---|
| B11 | Watchdog disable, CLREX/SEVL, DAIF mask at entry: entry code with no shell view; reaching `slmos>` (B1) is the only board-visible sign |
| B17 | SMMU bypass for DMA: an assumption, not a capability; the DMA paths it covers are checked by N1, N2, G1-G9 |
| N3 (part) | Telnet protocol options, `telnetd` control and `telemetryd` (port 2325, Lua bindings only, no shell verb): not in the smoke script; `tsh` on port 2323 (the telnetd autostart port, RefBoot:1414-1415) is the part checked |
| G13 (part) | `slm gpu golden` and `slm golden` need images built with `-DSLM_GPU_GOLDEN=ON` / `make jetson-real-golden`; neither image has them. `slm gpu smoke` (S15) and `slm gpu profile` (S19) are the parts checked |
| G20 | Firmware blobs embedded at build time: a build property; G1's cold bring-up is where it shows |
| T6, T7 | Host/QEMU coverage and the hardware suite: tooling, measured by C1, not a board capability |
| C1-C4 | Camera rows: out of C3's scope (no camera on jetson-nano-2; component C4 on jetson-nano-1) |

Matrix rows not in scope because U is not ✅ (parity-0 §3): B15, B16, G7,
G10, G11, G12, G14-G19, C5, X1-X4, T1-T5. Rows the brief adds although U is
not ✅ in the matrix: B9 (🟡, `usertest` never run after UEFI, #1313), B14
(❌ in the matrix, fixed by #1308), N5 (❌ in the matrix, the smoke script
from #1312).

## Things the brief does not provide

Decided by the orchestrator on 2026-12-02 (before the commit):

- **iperf3 for the smoke script:** the dev host has no `iperf3` (`which
  iperf3` empty, 2026-12-02); a scratchpad wrapper `exec ssh
  root@192.168.4.136 iperf3 "$@"` is passed as `IPERF3=`, as in #1333's
  runs (`docs/evidence/usb0-1318/README.md` "Files"). The smoke's iperf3
  check runs from test-pc (row N3).
- **B13** is in scope (U = ✅): row N3b on boots 3 and 4.
- **Bulk transfer:** a documented host tool exists
  (`docs/evidence/nic-25/tools/bulk_xfer.py`, `docs/networking.md`
  "Bulk transfer"): row N4b on boots 3 and 4, usb0 and eth0. It writes two
  files under `/tmp` on test-pc (the tool and a 1 GiB random file), removed
  after boot 4.
- **G13 golden** stays unchecked (neither image has it).
- **Tolerances:** the ±20 % tick-rate band (S4) and rpm > 0 (S8) are kept,
  marked "builder's tolerance, no documented value".

Still open:

- **Expected values found only in source**, not in an earlier hardware
  capture: the B14 `efi_rng=32B` line, the `fan: manual` line, `usertest:
  ok` (B9 `usertest` was never run after UEFI, #1313), and the
  `submit`/`submit-compute` state numbers.
- **No documented durations** for `bench sched-policy` and `bench
  eviction` on this board; the 180 s timeouts are a guess.
