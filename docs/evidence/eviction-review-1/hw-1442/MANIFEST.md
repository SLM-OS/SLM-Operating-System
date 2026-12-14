# #1442 hardware check: same image, 3 boots per board

Bar (task): the same image gives identical fault counts on 3 boots for every
policy and scenario. Result: **met**. 6 boots, 2 boards, every `bench eviction`
row and every `bench eviction-e2e --all --counts` cell identical, and identical
between the boards and to the host test (`counts_do_not_depend_on_uptime_or_boot_state`,
`cacheus_replay_does_not_depend_on_replay_speed`).

| item | value |
|---|---|
| source | branch `eviction-1442-determinism` @ `21b1d25f` (PR #1522), rebased on `885fa891` |
| build, Pi 5 | `make kernel PLATFORM=RASPI5 EVICTION_MODELS=ON`, `slmos.bin` sha256 `0fa59f7c8feb9485178c8425889df0578ffa5b0fe43d250d21c40facfd3aa306` |
| build, Jetson | `make kernel PLATFORM=JETSON_ORIN_NANO EVICTION_MODELS=ON`, `slmos.bin` sha256 `8ba449619765b3bee4cc4cde53c9e9ec2b650bb8b177d95654fb69ecd5e4f9c4` |
| `-dirty` in `kernel status` | the worktree's untracked `docs/evidence/` directory only; no source change |
| pi-5-2 | `kernel_2712.img` via labctl `sdwire_update`, card hash checked; boots 1-3 by `power_on` / `power_cycle`, 2026-12-14 09:02-09:08Z |
| jetson-nano-1 | UEFI-direct session image (`SESSION.efi`, BootNext); boot 1 by `jetson-uefi-deploy.sh --session`, boots 2-3 SD Linux boot hook (warm reboot from Linux) + `boot_test` 1 run each; 09:06-09:16Z |
| seed | none (deterministic traces: the 368-access synthetic loop, and the embedded EVT1 blob, seed 42) |
| commands | `kernel status`; `bench eviction`; `bench eviction-e2e --all --counts` |

What varied between boots (the inputs the old code read):

| boot | uptime at `bench eviction` | before it |
|---|---|---|
| pi-5-2 #1 | ~20 s, then again after e2e | nothing; e2e resized the pools before the second run |
| pi-5-2 #2 | ~45 s | e2e first |
| pi-5-2 #3 | ~45 s and 2 min 36 s | `bench smp`, `bench context`, e2e |
| jetson-nano-1 #1 | ~15 s | nothing |
| jetson-nano-1 #2 | ~30 s | e2e first |
| jetson-nano-1 #3 | ~45 s | Qwen2.5-1.5B loaded, session open (GPU program), 16 tokens generated |

Before the fix, the same image gave xgboost 214 or 108 and cacheus 160 or 164 on
different boots (`docs/evidence/bench-2026-12/pi5-slmos/policy-boot{7,8,9}.txt`).

Files: `pi-5-2-boot{1,2,3}.txt`, `jetson-nano-1-boot{1,2,3}.txt`. The rows are as the board printed them, transcribed from labctl serial output under `#`/`##` annotation headers. They are not raw capture files.
