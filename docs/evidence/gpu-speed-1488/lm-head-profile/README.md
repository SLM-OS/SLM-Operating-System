# Profile times used for the one-row Q6_K kernel (#1488)

The raw records behind the first table in `docs/design/slm-gpu-program.md`,
"One-row Q6_K for large N". They were taken for the wider #1488 profile on
branch `perf/1541-warm-reset`, commit `8cc91135`, under
`docs/evidence/gpu-speed-1488/profile/`; its `METHOD.md` and `LOG.md` describe
the method. All on jetson-nano-2, 2026-12-22 (UTC).

| File | Content |
|---|---|
| `serial-profiles.txt` | SLM-OS: four `slm gpu profile` printouts, 11:02-11:03 |
| `llamacpp-llama-p1-ub64.csv.gz`, `llamacpp-qwen-p1-ub64.csv.gz` | llama.cpp: every GPU kernel launch, from CUPTI, about 10:55 |

**SLM-OS.** One cold power-on boot (10:59) of a diagnostic image: git
`2890aaf4`, sha256 `8175e507c71317b3...` (as shortened in `LOG.md`). It reports
itself as `2890aaf4-dirty` because the evidence folder was untracked when it
was built; `LOG.md` says no tracked file was changed. It is not the image of
the five-boot baseline (`50548717`).

- Profiling was on (`slm gpu opts wfi lean profile`): the GPU is drained after
  every launch, so launches that normally overlap run one after the other.
- One boot, so there is no spread between boots. Each line is the time of all
  its launches in one decode step.
- The boot log reads GPC 1020 MHz and EMC 3199 MHz. A failed debug read at
  11:00 made later `clocks` output on that boot unreliable, so the clocks were
  not confirmed again during the profile.

| Printout | Model | Decode at |
|---|---|---|
| 1, 11:02:11 | Qwen2.5-1.5B | near position 2048 |
| 2, 11:02:25 | Qwen2.5-1.5B | short context |
| 3, 11:02:44 | Llama-3.2-1B | short context |
| 4, 11:03:00 | Llama-3.2-1B | near position 2048 |

The design doc uses the short-context printouts, 2 and 3. The other two differ
from them by at most 1.2 % on the matmuls in the table.
`../lm-head-host/manifest-compare-and-bandwidth.txt` was made earlier from
values between the two, so a few of its figures differ in the last digit.

**llama.cpp.** `1579b025`, CUDA 12.6, SD Linux in MAXN_SUPER with
`jetson_clocks`. The LM head is the `mul_mat_vec_q` launch with grid x 32064
(Llama) or 37984 (Qwen); the median of its 33 launches is 2996 us in both.

The files hold no hostname and no MAC address. `serial-profiles.txt` is an
unchanged copy; the CSV files are only compressed.
