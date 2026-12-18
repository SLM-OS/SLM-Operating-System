# D1 power add-on: method

Written before any measured run (2026-12-15 UTC). Deviations, if any, are in
`LOG.md`, dated, with the reason.

## Quantity measured

Wall-plug power of the whole board, from the lab's TP-Link Kasa HS300 outlet
meter through labctl (`power_watch`, `power_samples`, `power_read`), at about
3 readings/s. It includes the board's power supply and its loss, the fan, the
NVMe drive, the SD card and every attached USB device. On-board rail sensors
are not read (#1465).

## Windows

- A measured window is a steady state of at least 60 s (target 75 s), except
  a cold boot, whose length is the boot's.
- Window limits are UTC times on the lab host. labctl's MCP server runs on the
  same host and reads the same clock: `power_read`'s `server_time` is recorded
  beside `date -u` in `LOG.md`. Times taken on a board (the Linux load client)
  use its NTP-synchronised clock; the offset to the host is measured by ssh
  round trip before and after each load and recorded.
- A window with coverage under 90 % or `readings_pending` is discarded and
  redone; the discard is logged.
- Nothing talks to the board during an idle window.

## Jetson (jetson-nano-1), five cycles

One cycle is a cold boot of SD Linux with its runs, then a cold boot of SLM-OS
with its runs, so the stacks are interleaved and slow drift (room, supply)
falls on all of them. Linux stack order alternates between cycles.

- **SLM-OS image:** D1's commit 602a5e55 with D1's build flags, rebuilt
  (`images/jetson-602.manifest`), so the energy figures belong to the same code
  as D1's decode table.
- **Every SLM-OS run follows a cold boot.** Pilots before this method was
  final (`warm-reset/`) showed the same image decoding Qwen at 50.8 falling to
  48.3 tok/s after a warm reset from SD Linux (the session slot's normal path)
  and at 53.88 tok/s, flat, after a cold power-on, at the same reported clocks.
  D1's SLM-OS boots were cold.

- **Model and prompt (D1's):** Qwen2.5-1.5B-Instruct Q4_K_M (sha256
  `6a1a2eb6...`), prompt `p1` (64 tokens), greedy, 256 output tokens, context
  4096.
- **Clocks (D1's):** SLM-OS at GPU 1020 MHz, EMC 3199 MHz, CPU 1728 MHz; Linux
  in MAXN_SUPER (`nvpmodel -m 2`) with `jetson_clocks`, the same clocks.
  Linux's board default (25W, dynamic clocks) is measured as a second row,
  because `jetson_clocks` pins the clocks also while idle and so raises
  Linux's idle power.
- **Decode window:** the prompt is repeated back to back. Request 1 is
  discarded; the window runs from the start of request 2 to the end of the
  last request, at least 70 s later. It therefore holds whole requests: their
  64-token prefill and the gap between requests are inside, and the share of
  the window spent decoding is reported. Tokens are the runtimes' own counts.
  - SLM-OS: `slm reset 0` then `slm prompt 0 --raw --max 256`, over telnet.
  - llama.cpp: `llama-server -ngl 99 -c 4096 -t 4`, `/completion`,
    `ignore_eos`, `cache_prompt: false`, client on the board.
  - Ollama: `/api/generate`, raw, client on the board. D1 unloaded the model
    before each timed request to defeat Ollama's prompt cache; that is
    impossible in a steady window, so Ollama reuses the cached prompt here.
    This removes up to about 1 % of its work, in Ollama's favour.
- **Idle windows:** (a) at the shell / at the login prompt with no model
  loaded; (b) model loaded, no request, one before and one after every decode
  window (the bracket).
- **Settling:** 90 s after the prompt before the first idle window; 20 s
  before every other window.

Figures, one value per cycle, then mean, sample standard deviation and n:

- P_decode: mean watts of the decode window.
- Energy per token: decode-window energy / generated tokens in the window.
- Idle-subtracted energy per token: (P_decode - mean of the two bracketing
  loaded-idle powers) * window length / tokens.
- Boot energy: energy from power-on to the console prompt (`slmos>` /
  `login:`).

**Cold boots.** SLM-OS cold boots use the "SLM-OS Session" entry the deploy
script created, with BootNext set by hand (`efibootmgr --bootnext`) under a
one-off owner exception, because the script then always rebooted (#1539;
`jetson-uefi-deploy.sh --session --no-reboot` does this step now). The board
is shut down from SD Linux, stays off at least 45 s and is powered on through
labctl. SD Linux cold boots follow the same off time. Linux boots in its
default 25W mode. SLM-OS boots from NVMe, SD Linux from the SD card (as in D1).

- Start: `power_on`, stamped by labctl (claim `expires_at` - 1800 s), as in D1.
- End: arrival of the `serial_capture` result that matched the prompt.

## Pi 5 (pi-5-2)

Shell / login idle and boot energy for SLM-OS against Raspberry Pi OS, five
cold boots each, both from the same SD card. Pi OS prints nothing on the lab
UART, so both OSes' boots end at the first network connection (telnet 2323 /
ssh 22), D1's network method.

Decode: D1 has a Pi 5 baseline only for SmolLM2-135M on the CPU (SLM-OS one
thread, one boot, below D1's own method; llama.cpp `-t 4` and `-t 1`). The same
pair is measured, at least 3 windows each.

## Comparison rule

A difference is claimed only if the two stacks' per-cycle values do not
overlap and Welch's t-test gives p < 0.01. Otherwise "no difference shown".
