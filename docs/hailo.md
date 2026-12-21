# Hailo NPU on the Raspberry Pi 5: shelved

**Status: shelved (owner's decision, 2026-12-21).** The GPU work goes to the
Jetson. SLM-OS can start the Hailo-8L of the Pi 5 AI HAT+ and load a model into
it, but no inference has ever completed. The code was frozen on 2026-11-14
([#1254](https://github.com/SLM-OS/SLM-Operating-System/issues/1254),
[ADR 0017](adr/0017-hailo-path.md)); it stays in the tree, keeps building and
stays in CI. No work on it is planned.

This page replaces eight documents. The originals are in the archive
([list](#archived-originals)).

## The hardware

| Item | Value |
|---|---|
| Board | Raspberry Pi 5 `pi-5-1` with an AI HAT+, 13 TOPS (Hailo-8L) |
| Link | external PCIe port `pcie1`, Gen2 x1 ([registers](pi5-pcie1-registers.md)) |
| PCI ID | `1e60:2864`, the same for Hailo-8 and Hailo-8L |
| Firmware | `hailo8_fw.bin` v4.23.0, closed source |
| Test model | MNIST (28x28x1 in, 10 out), compiled with Hailo's compiler 3.33.1 |
| Reference | HailoRT v4.23.0 on Pi OS, same board, firmware and model file: 4,332 frames/s on 2026-05-07 and 11,481 on 2026-05-25 |

The reference runs show that the board, the HAT, the firmware and the model are
sound.

## What works

All of this was checked on `pi-5-1` in April and May 2026. It has not been run
on hardware since the freeze.

| Step | State |
|---|---|
| PCIe link | SLM-OS trains it; the Pi 5 firmware does not |
| Firmware | uploaded and started; a 500 ms wait after boot removed the memory errors (ECC) at start-up |
| Control calls | every call of the load sequence returns success |
| Model file (HEF) | parsed in the kernel |
| Model load | the firmware accepts all four contexts and fetches the network configuration from host memory (109 of 109 descriptors) |
| Interrupts | set up, but no capture shows one arriving; the driver also polls ([MSI](pi5-pcie1-registers.md#44-delivery-has-not-been-shown)) |
| **Inference** | **never completes** |

## The wedge

`hailo runmodel` posts the first input frame on DMA channel 2 (host to device).
The firmware never picks it up: the channel's completed count (`num_proc`) stays
0, no descriptor is touched, and the call times out with `rc=-4`. It happened on
9 of 9 valid boots in a 10-boot series. The firmware is alive at that point and
answers control calls.

The clearest difference from HailoRT is on the device's side of channel 2. Under
HailoRT the firmware has set it up by the first submit (`dev_proc=0x00020002`);
under SLM-OS it stays at 0. After the timeout the device also reports an
unsupported PCIe request (`DEVSTA.UR=1`).

A second sign appears only under SLM-OS: the firmware reports memory errors
during the load, on average 4.4 correctable and 5.2 fatal per load. Linux on the
same board showed none in 10 boots. The two always occur together, so the data
does not say whether one causes the other.

### Cause

**The cause of the MNIST wedge is not known.** Two passes in May 2026
([#682](https://github.com/SLM-OS/SLM-Operating-System/issues/682),
[#1001](https://github.com/SLM-OS/SLM-Operating-System/issues/1001)) tested about
30 hypotheses. They found one real defect, a wrong channel direction in the smoke
test ([#999](https://github.com/SLM-OS/SLM-Operating-System/pull/999)); fixing it
did not help. In the end the control calls, the channel-register writes up to
the first submit, the descriptor rings and the data the firmware reads from host
memory all matched HailoRT byte for byte, apart from buffer addresses. What
differs is inside the firmware, where the host cannot see it.

Three things were compared only in part: the PCIe configuration and link state
that Linux sets, the firmware's start-up history (SLM-OS starts it in 120 ms,
Linux in 282 ms), and timing finer than the captures show.

### The action list

The load sequence hands the firmware a list of actions per context. HailoRT
builds that list from the model file. **SLM-OS does not:** it has a fixed copy of
HailoRT's list for the one MNIST file (`hef_matches_mnist_template()` in
`kernel/ai_accel/hailo/hailo_cs_translator.c`) and sends an incomplete one for
any other model.

This missing builder has been taken for the cause of the wedge. The evidence
splits it in two:

| Model | List SLM-OS sends | Result |
|---|---|---|
| MNIST | HailoRT's list, all four contexts compared byte for byte; only 16 address bytes differ ([comparison](https://github.com/SLM-OS/SLM-Operating-System/issues/682#issuecomment-4402987664)) | still wedges, so the list **is not** the cause |
| SqueezeNet, ResNet | incomplete: the PRELIMINARY context only activates two channels (52 bytes for SqueezeNet) and has no fetch action | stalls earlier, on the configuration channel; here the list **is** the cause found ([analysis](https://github.com/SLM-OS/SLM-Operating-System/issues/682#issuecomment-4402872560)) |

So building the list is needed for every model but MNIST, and is not enough to
make MNIST run.

## If the work is resumed

1. **Find the difference inside the firmware.** Read the firmware's memory
   through the BAR4 window at the same point under SLM-OS and under Linux (after
   the load, before the first input) and compare. Estimate: several weeks, as the
   firmware has no symbols. The alternative is to ask Hailo; a
   [ticket draft](archive/investigations/hailo-support-ticket-draft.md) exists
   and was never sent.
2. **Then build the action list from the model file**, so that models other than
   MNIST can load. The parser does not yet extract the needed tables
   (`nn_stream_config`). The fetch count of 109 in
   `kernel/inference/inference_device_hailo.c` is MNIST's and has to go too.
   HailoRT's published source is the reference for the builder.

Reasons to reopen: Hailo explains the firmware-side condition, a new firmware
version behaves differently, a memory comparison finds a differing word, or
someone runs inference on a Hailo-8 or 8L without HailoRT. A new idea about
descriptors, call order, delays, channel registers or DMA data is not enough:
those were all compared or tested (the archived
[investigation](archive/investigations/hailo-inference-wedge.md), §4).

HailoRT is open source: Hailo publishes the library under the MIT license
([repository](https://github.com/hailo-ai/hailort)). The archived documents call
it closed, which is wrong. Only the device firmware is closed.

## The alternative: AI HAT+ 2 (Hailo-10H)

A Hailo-10 path was noted in November 2026 as a possible far-future item
([ADR 0017](adr/0017-hailo-path.md)). The repository holds no further research on
it from that time. It is not planned.

The part that fits a Pi 5 is the Raspberry Pi
[AI HAT+ 2](https://www.raspberrypi.com/products/ai-hat-plus-2/). Facts from
public pages, read on 2026-12-21; SLM-OS has not been tried on one:

| | AI HAT+ (Hailo-8L), in the lab | AI HAT+ 2 (Hailo-10H) |
|---|---|---|
| Speed as advertised | 13 TOPS | 40 TOPS (INT4) |
| Memory on the board | none | 8 GB |
| Aimed at | vision models | [language and vision-language models too](https://www.raspberrypi.com/news/introducing-the-raspberry-pi-ai-hat-plus-2-generative-ai-on-raspberry-pi/) |
| Model files | compiler 3.x | compiler 5.x, not interchangeable |

It suits SLM-OS better because it targets language models and holds them in its
own memory. It would still need new driver work: it is a different PCI device
with different firmware, and the present driver looks only for `1e60:2864`.

## What is still in the tree

| Part | Where |
|---|---|
| Driver | `kernel/ai_accel/hailo/`, `kernel/inference/inference_device_hailo.c` |
| Shell and Lua | `hailo` (`help hailo`), [`slm.hailo`](lua.md#hailo-npu), `scripts/demo_hailo.lua` |
| Scheduler policy | `ai_hailo` ([`scheduler.md`](scheduler.md)); without a model from `hailo load <path> sched` it falls back to the heuristic |
| Build options | `HAILO_FW_BLOB`, `USER_HEF_BLOB`, `SCHEDULER_HEF_BLOB` (files to embed), `HAILO_WIRE_DEBUG`, `HAILO_TRACE_PHASE_DEFAULT`, `HAILO_TRACE_MECH_DEFAULT`; CMake only: `HAILO_D3HOT_AT_BOOT`, `HAILO_IRQ_CYCLE_AT_BOOT` |
| Model compiler scripts | `scripts/hailo/`; needs Hailo's compiler 3.33.1, which requires an account ([steps](archive/setup/hailo-toolchain.md)) |
| Capture and comparison tools | `host-tools/hailo-re-driver/`, `host-tools/qemu-hailo8-stub/`, `host-tools/hailort-vm/`, `host-tools/hailo-ushim/`, `scripts/capture-hailo-trace.sh`, `scripts/capture-hailort-ftrace.sh` |
| Tests | `kernel/tests/test_hailo*.c` against a mock device, in `make test` |

The PCIe driver, `kernel/drivers/pcie/`, is not part of this work: it serves any
card on `pcie1`. The error line it prints on a board with nothing connected is
[#1622](https://github.com/SLM-OS/SLM-Operating-System/issues/1622), which stays
open.

## Archived originals

| Document | Content |
|---|---|
| [Inference wedge](archive/investigations/hailo-inference-wedge.md) | the full investigation: method, every hypothesis, captures |
| [Protocol architecture](archive/investigations/hailo-protocol-architecture.md) | how HailoRT talks to the device; capture procedure |
| [Lifecycle](archive/investigations/hailo-lifecycle.md) | each step from power-up to inference, registers and addresses |
| [AI HAT+ plan](archive/plans/pi5-ai-hat-plan.md) | the phase plan and its log |
| [DMA content comparison](archive/plans/hailo-dma-content-diff-plan.md) | plan and result of the last test |
| [Toolchain](archive/setup/hailo-toolchain.md) | compiling a model for the Hailo-8L |
| [Corpus format](archive/investigations/hailo-re-corpus-format.md), [replay step](archive/investigations/hailo-re-replay-step.md) | file format and shell command of the capture tools |
| [Architecture review](archive/investigations/hailo-ai-hat-architecture-review.md), [ticket draft](archive/investigations/hailo-support-ticket-draft.md) | archived earlier |

*Last updated: 21 December 2026*
