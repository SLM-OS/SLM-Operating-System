# Confirming boots of the final heads of #1823 and #1824

Boots of 2026-12-24 (UTC) that checked the two pull requests with `main` merged in,
before they were merged. SLM-OS alone: nothing here is a comparison with Linux. The
comparison with llama.cpp and Ollama is in [`../final/`](../final/METHOD.md). No boot
printed an `[ERROR]` line.

| Path | Board | Image | What it is |
|---|---|---|---|
| `1823/boot1`, `1823/boot2` | jetson-nano-2 | `86f58b165` | two cold boots: 153 prompts of different lengths and 12 texts per model, the six benchmark prompts, `slm outcheck` and `slm gpu opcheck` |
| `1824/jetson/C1`, `C2` | jetson-nano-2 | `bdf179532` | two cold boots: the six benchmark prompts, `slm outcheck`, an injected GPU hang with recovery, a forced fallback to the CPU path |
| `1824/pi5/chk` | pi-5-1 | A | check boot, not measured |
| `1824/pi5/A1`, `B1`, `A2`, `B2` | pi-5-1 | A and B in turn | the planned comparison, 30 requests per cold boot, the last 12 counted |
| `1824/pi5/A3` | pi-5-1 | A | first boot of an extra pair; its second boot, B3, was not run |
| `1824/pi5/restored-boot.txt`, `restored-2-boot.txt` | pi-5-1 | `70a180864` | the card's own image, put back after each session |

On pi-5-1, A is `main` at `eecef182b` and B is #1824 at `bdf179532`.

## #1823 on the Jetson

First tokens over both boots, three requests per prompt and boot: 44 to 45, 243 to 244
and 997 to 1002 ms on Qwen (64, 512 and 2048 tokens), 48, 177 to 178 and 733 to 734 ms on
Llama (66, 512 and 2048). `slm
outcheck` passed and `slm gpu opcheck` reported 0 failed, for both models on both boots.

## #1824 on the Jetson

Every check in `C1-check.txt` and `C2-check.txt` passed: speed limits, texts, `slm
outcheck`, recovery and fallback. `C1-run-wrong-reference.log` is the same check of boot C1
against the wrong reference texts, so its two text comparisons fail. The run was not
repeated, only the comparison.

## #1824 on the Pi 5: no result on speed

**The comparison gives no verdict, so neither "not slower" nor a gain is claimed.** The
texts and token counts were the same on every boot, and no throttling was reported.

- The method ([`METHOD-pi5.md`](../cpu/METHOD-pi5.md)) checks that a boot has no change of
  speed inside its counted requests. A1 had one, and on A2 two ways of finding it
  disagreed, so the four planned boots gave no verdict (`sides.txt`).
- An extra pair was then agreed, with its rules written before its first power-on
  (`LOG.txt`). A3 did not fit either: 6 of its 12 counted requests had a delayed decode.
  By those rules that ends it.
- `five-boots-figures.txt` has the figures of all five measured boots. They are not a
  verdict.

A method that controls the start temperature and has a rule for delayed requests is
[#1840](https://github.com/SLM-OS/SLM-Operating-System/issues/1840).
