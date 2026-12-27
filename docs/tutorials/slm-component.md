# Tutorial: Using the `slm-runner` Component

The `slm-runner` is a built-in SLM-OS component that turns a loaded GGUF
language model into a service on the message bus. It subscribes to
`/slm/prompt` and `/slm/stop`, answers each prompt through the session FFI,
streams generated tokens on `/slm/token`, and ends every prompt with one
`/slm/done`.

This tutorial covers starting the runner, asking it something from the
shell and from Lua, and what it guarantees. Reading
[`docs/tutorials/component.md`](component.md) first is recommended: the
component lifecycle and message-router primitives are the same ones the
`digit_classifier` walkthrough introduces.

---

## What Works

| Item | State |
|------|-------|
| Client publishes `/slm/prompt`, receives every token in order, then `/slm/done` with stats | ✅ `make test`: scripted logits and the real forward path on `scripts/fixtures/slm/tiny_qwen2.gguf` |
| Prompts up to 511 bytes (a 64-token prompt is about 370) | ✅ `make test` |
| Stop by `/slm/stop`, `slm stop <session>`, or Ctrl-C in `slm ask` | ✅ `make test` |
| Runner restart, model choice, `--gpu`, bad handle | ✅ `make test` |
| Real Qwen on Jetson after a cold UEFI-direct boot | ☐ not recorded: Qwen runs end to end through `slm prompt` on that boot (#475, D1), but no capture of the runner serving it exists |
| The steps below, on the tiny test model in QEMU | ✅ run on this checkout in one boot, 2026-12-08, in the order shown (outputs below) |
| Tests on x86-64 | ⏸️ `kernel/tests/test_slm_runner.c` stays ARM64-only, as `test_slm_shell.c` does; x86-64 builds and links the runner but doesn't run it |

The runner runs **in-kernel only**. The EL0 task path works, but the component
runtime still creates components at EL1, and the runner has not run at EL0 on
any platform. A fault in the decoder is a kernel fault.

`component swap slm-runner slm-runner` stops the running instance as `slm
runner stop` does, then starts a new one, so one runner serves the topics
(#1174; `test_component_swap_leaves_one_runner`). The model stays in the registry across a
swap, but the new instance opens its own session, so a running conversation
and its KV cache don't carry over.

---

## Overview

```
+-----------+   /slm/prompt    +-------------+   /slm/token   +-----------+
|  Client   | ---------------> |  slm-runner | -------------> |  Client   |
| (shell or |   /slm/stop      |  component  |   /slm/done    | (shell or |
|    Lua)   | ---------------> |  in-kernel  | -------------> |    Lua)   |
+-----------+                  +-------------+                +-----------+
```

### Topic Surface

| Topic | Direction | Payload | Notes |
|-------|-----------|---------|-------|
| `/slm/prompt` | runner subscribes | UTF-8 prompt, up to 511 bytes | One message per prompt. A longer publish is refused, never cut |
| `/slm/stop` | runner subscribes | ignored | Ends the running prompt before its next forward step. Does nothing when idle, and one that arrives after a prompt's last step is dropped when the next prompt is taken, so it can't stop that one |
| `/slm/token` | runner publishes | UTF-8 text | One message per generated token that has printable bytes |
| `/slm/done` | runner publishes | see below | Exactly one per prompt, on every path |

A token whose bytes end inside a character carries what's complete, and the
next one brings the rest, so a message never holds half a character. A token
longer than a message is split on a character boundary. NUL bytes can't travel
on the bus and are left out.

### `/slm/done`

A prompt that ran (QEMU, the tiny test model, `--max 8`, from Step 3 below;
the times are the CPU path under QEMU and mean nothing for a board):

```
rc=0 stop=max tokens_in=101 tokens_out=8 msgs=7 dropped=0 ttft_ms=3942 decode_ms=289 session=0 prompts=1
```

`msgs` is one less than `tokens_out` here because one generated token had no
printable bytes.

A prompt that couldn't start:

```
rc=-1 err=no-model stop=none tokens_in=0 tokens_out=0 msgs=0 dropped=0 prompts=1
```

| Field | Meaning |
|-------|---------|
| `rc` | 0 if the prompt ran, even if stopped early. -1 on a decoder error such as invalid UTF-8. -3 (`SLM_ERR_BUSY`) if a `slm prompt` was running. -18 (`SLM_ERR_STALE_MODEL`) if the model was unloaded just before the prompt started; the next prompt opens a new session |
| `err` | Only when it couldn't start: `no-model`, `bad-handle`, `no-gpu-program` (`--gpu on` with no GPU program; the UART line says why), `open-failed` (no free session, or the KV cache for `--ctx` doesn't fit the Rust heap), `stale-model` (with `rc=-18`) |
| `stop` | `eos`, `max`, `stopped`, `callback`, `ctx-full`, `no-logits`, `empty`, `none` |
| `tokens_in` | Tokens fed to the model, chat template included |
| `tokens_out` | Tokens generated |
| `msgs` | `/slm/token` messages published. A client that counted fewer lost some |
| `dropped` | Times a subscriber's mailbox stayed full for the whole wait, over all subscribers |
| `ttft_ms`, `decode_ms` | Time to first token; time in the decode loop after it |
| `prompts` | Prompts handled since this runner started |

---

## Delivery

Tokens are published with `msg_router_publish_reliable`. The mailbox holds one
message per subscriber and a publish waits for it to be read, so a slow reader
slows the decoder and loses nothing. Order on `/slm/token` is publication
order, and `/slm/done` comes last because each token was acked first.

The wait has a limit. A reader that takes more than 30 s over one token loses
the next one, which shows in `dropped=`, and for the rest of that prompt the
runner waits 1 s per token. That keeps a subscriber that died without
unsubscribing from wedging the service. Other subscribers still get everything.

A client on a higher priority than the runner must sleep while it waits, not
yield: the runner runs at the shell's priority, and a yield doesn't let a
lower-priority task run. `msg_router_publish_reliable` already does this when
the runner is the one waiting.

There are no request ids. One prompt runs at a time, and a client that wants a
clean reply waits for `/slm/done` before publishing again. `slm ask` refuses
while the runner is busy. A prompt published anyway waits in the mailbox until
the current one ends; a stop leaves it there.

---

## Step 1: Load a Model

Load the model as [`slm-models.md`](slm-models.md) describes. On the Jetson,
from `/boot/models`:

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

On QEMU or a Pi 5, from the host with `slm-xload.py` (this is the tiny test
model the outputs below use):

```
$ python3 scripts/tools/slm-xload.py <host> tiny scripts/fixtures/slm/tiny_qwen2.gguf
```

A model still loaded from [`slm-prompt.md`](slm-prompt.md) can be used as it
is; close that tutorial's session first (`slm close 0`), but do not unload the
model. The runner opens its own session.

The runner doesn't need a model to start. Without one, a prompt gets
`rc=-1 err=no-model`, and a model loaded later is picked up by the next prompt
with no restart.

---

## Step 2: Start the Runner

QEMU, this checkout, with the tiny test model loaded as handle 0:

```
slmos> slm runner start --max 8
Component 'slm-runner' v1.0.0 started (idx=0, task=12)
[slm-runner] Started (component 0, session 0, model 0), subscribed to /slm/prompt
slm-runner: running component=0 session=0 model=0 gpu=auto busy=0 prompts=0 dropped=0
slmos> slm runner status
slm-runner: running component=0 session=0 model=0 gpu=auto busy=0 prompts=0 dropped=0
```

`slm runner start` takes every session option of `slm launch` (`--ctx
--sampler --temp --topk --topp --seed --gpu --threads`), applied through the
same `rust_slm_session_configure` call, plus:

| Option | Meaning | Default |
|--------|---------|---------|
| `--handle H` | Always use slot H | The most recently loaded model |
| `--max N` | Tokens per prompt, 0 for no limit | 256 |
| `--raw` | Tokenize prompts as given instead of rendering the chat template | Chat template |

Other defaults: `--ctx 4096` (larger than `slm launch`'s 2048, on purpose: the
runner serves whole prompts with the chat template), sampler `topkp` with
temperature 0.7, top-k 40, top-p 0.9, seed 1, `--gpu auto`.

**On the Jetson GPU.** `--gpu auto` gives the runner's session the GPU
program when one can be built, as it does for `slm launch`. `slm runner start
--gpu on` requires it: without a GPU program the runner still starts, but with
no session (`session=-1` in `slm runner status`), and each prompt ends
`rc=-1 err=no-gpu-program` with a UART line saying why. The status line shows the requested mode (`gpu=auto`), not the
result; the session id it prints (`session=N`) is the one to check with `slm gpu`,
whose line for it reads `session N: GPU program, ...` on the GPU and
`session N: CPU, ...` otherwise ([`slm-prompt.md`](slm-prompt.md#is-it-running-on-the-gpu-and-is-the-output-right)).

`component run slm-runner` also starts it, with the options of the last `slm
runner start`, or the defaults if there hasn't been one. It is the same start
as `slm runner start`, and waits the same way until the runner serves the bus.

**Which model.** Without `--handle`, each prompt uses the model loaded most
recently that's still loaded: not slot 0, and not the highest slot. If that
isn't the model the open session is on, or its slot was reloaded, the runner
closes the session and opens a new one. With `--handle H` an empty slot H gets
`rc=-1 err=bad-handle`.

**What keeps it running, and what restarts it.** The runner has no idle
timeout. It runs until `slm runner stop`, or until its task is killed from
outside. Nothing starts or restarts it on its own: not boot, not a crash. `slm
runner start` or `component run slm-runner` does.

**One conversation per prompt.** The runner resets the session before each
prompt, so one client's text can't reach another's reply and the context can't
fill up over time. A client that wants a conversation uses `slm launch` and
`slm prompt`.

---

## Step 3: Ask It

`slm ask` is a client that only uses the bus. It subscribes to `/slm/token` and
`/slm/done`, publishes the prompt, prints what arrives, and compares what it
counted with `msgs=`:

QEMU, this checkout (the tiny model's reply is not meaningful text, shown
here as `...`):

```
slmos> slm ask "Say hello"
...
[slm done] rc=0 stop=max tokens_in=101 tokens_out=8 msgs=7 dropped=0 ttft_ms=3942 decode_ms=289 session=0 prompts=1
[slm ask] received 7 of 7 token messages
[slm-runner] prompt #1 rc=0 tokens=8
```

The last line is the runner's own: for a prompt from `slm ask`, the client
prints it before returning to the prompt, so it never lands after `slmos>`.

Ctrl-C publishes `/slm/stop` and keeps reading to `/slm/done`. `--timeout S`
sets how long to go without a message before giving up (default 600 s, enough
for a CPU prefill of a long prompt). It returns an error if the runner refused
the prompt, if tokens went missing, or on a timeout.

Without a client, `msg send /slm/prompt "Say hello"` starts a prompt too, and
a `[slm-runner] prompt #<n> rc=<rc> tokens=<n>` line shows up on the UART when
it ends, as one whole line.

**One start or stop at a time.** `slm runner start`, `slm runner stop` and
`component run slm-runner` from two shells at once don't overlap: the second
says `another start or stop is in progress` (`component run`: `is starting or
stopping elsewhere`) and changes nothing. It first waits up to 3 s for its
turn, which starts, stops and hot swaps of every component share.

**Its own session.** The runner checks before each prompt that its session is
still the one it opened. If a shell closed it (`slm close`) and a later `slm
launch` got the same id, the runner leaves that session alone and opens its
own.

---

## Step 4: A Lua Client

```lua
-- Publish a prompt, collect the reply, print it with the stats.
local parts, done = {}, nil
local deadline = slm.uptime() + 600000   -- give up after 10 minutes

slm.msg_subscribe("/slm/token", function(_, text) parts[#parts + 1] = text end)
slm.msg_subscribe("/slm/done",  function(_, stats) done = stats end)

if slm.msg_publish("/slm/prompt", "Hi") == 0 then
    print("no runner is subscribed to /slm/prompt: run `slm runner start`")
    return
end
while not done and slm.uptime() < deadline do
    slm.yield()
end
print(table.concat(parts))
print("[done] " .. (done or "timed out"))
```

The `msg_*` bindings are in the sandboxed `slm` library, so plain `lua` runs
it. The Lua sandbox has no `io` library, and `slm.print` and `print` each end
their output with a newline, so the script collects the tokens and prints the
reply once. Ctrl-C does not stop a running script, hence the deadline
(`slm.uptime()` is milliseconds since boot) and the check that some runner
took the prompt (`slm.msg_publish` returns how many subscribers received it).

**Getting it onto the board.** Scripts run from the filesystem under
`/mnt/files`. On the Jetson that is a 64 MB RAM disk, emptied at every boot
(the boot log's `/mnt/files is a RAM disk (64 MB)` line); a
Pi 5 keeps it on the SD card. Upload from the host with
[`slm-put.py`](../deploy/slm-put.md), to SLM-OS's own address, which
`ifconfig` at the `slmos>` prompt prints (`inet ...` under the interface marked
`DEFAULT`; on the Jetson that is `eth0`, the onboard RJ45):

```
$ python3 scripts/tools/slm-put.py <slmos-ip> ask.lua /mnt/files/ask.lua
```

QEMU, this checkout, same boot as Steps 2 and 3 (so this is the runner's second
prompt; the reply shown as `...`). Run before `slm runner start`, the script
printed the first line instead:

```
slmos> lua /mnt/files/ask.lua
no runner is subscribed to /slm/prompt: run `slm runner start`
slmos> lua /mnt/files/ask.lua
...
[done] rc=0 stop=max tokens_in=98 tokens_out=8 msgs=6 dropped=0 ttft_ms=3622 decode_ms=292 session=0 prompts=2
slmos> [slm-runner] prompt #2 rc=0 tokens=8
```

The runner's own line arrives after the prompt returns, because the script
does not wait for it as `slm ask` does.

**Without uploading anything**, the same client fits on one line with
`lua -e` (no deadline or runner check, so start the runner first; same boot):

```
slmos> lua -e "local p, d = {}, nil slm.msg_subscribe('/slm/token', function(_, t) p[#p + 1] = t end) slm.msg_subscribe('/slm/done', function(_, s) d = s end) slm.msg_publish('/slm/prompt', 'Hi') while not d do slm.yield() end print(table.concat(p)) print('[done] ' .. d)"
...
[done] rc=0 stop=max tokens_in=98 tokens_out=8 msgs=7 dropped=0 ttft_ms=3757 decode_ms=327 session=0 prompts=3
slmos> [slm-runner] prompt #3 rc=0 tokens=8
```

**Priority.** `lua` runs in the shell's own task, at the same priority as the
runner, so `slm.yield()` lets the runner run. A client on a higher priority
than the runner must sleep instead (see [Delivery](#delivery)).

The callback is called as `fn(topic, data)`. Subscriptions are delivered on the script's own task at `slm.yield()`,
`slm.sleep()` and `slm.msg_drain()`, so a script holding back from those holds
back the decoder.

---

## Step 5: Stop

The running prompt stops with either of:

```
slmos> msg send /slm/stop now
slmos> slm stop 0
```

(the second by session id). `slm runner status` prints the status line, and
`slm runner stop` ends any prompt, closes the runner's session and stops the
runner:

```
slmos> slm runner status
slmos> slm runner stop
```

The shell has no comment syntax, so these lines are typed exactly as shown.

---

## Limitations

- **In-kernel only**, as above.
- **No request ids.** Two clients at once see each other's tokens.
- **511-byte prompts.** The bus carries C strings up to that size.
- **Pinned to CPU 0** with the shell, like every component. The decode shares
  that CPU with the shell at the same priority.

---

## Source Files

| File | Purpose |
|------|---------|
| `kernel/src/slm_runner.c` | Component entry point, token stream, `slm ask` client |
| `kernel/include/slm_runner.h` | Topics, configuration, status, router additions |
| `kernel/src/slm_shell.c` | `slm runner` and `slm ask` verbs |
| `kernel/src/component_runtime.c` | Built-in registration in `builtin_components[]` |
| `runtime/src/msg_router.rs` | Topics, mailboxes, `msg_router_publish_reliable` |
| `runtime/src/slm/decoder.rs` | Rust-side prefill and decode loop |
| `kernel/tests/test_slm_runner.c` | Tests: bus path end to end |

See [`docs/design/slm-integration.md`](../design/slm-integration.md)
"Component Integration" for the design rationale and
[`docs/archive/plans/slm-integration-plan.md`](../archive/plans/slm-integration-plan.md)
M8 for the delivery context.

---

*Last updated: 25 December 2026*
