# Tutorial: Getting a Language Model onto SLM-OS

How to fetch a GGUF language model, check that it is the expected file, put
it where SLM-OS can read it, and load it. On the Jetson Orin Nano the model is
read from disk by the boot firmware, so it is in memory before the shell
starts; on the other platforms it is streamed from a host over the network.
Running prompts is the next tutorial,
[`slm-prompt.md`](slm-prompt.md).

ONNX models (the MNIST classifier) use a separate loader and the `model`
command; see [`models.md`](models.md).

Board captures on this page come from **D1**, the December 2026 benchmark
campaign on jetson-nano-1 and pi-5-2, whose raw logs are under
[`../evidence/bench-2026-12/`](../evidence/bench-2026-12/); issue numbers
(#N) refer to the project's GitHub issues.

---

## What runs where

| Model | Jetson Orin Nano | Raspberry Pi 5 | QEMU ARM64 |
|---|---|---|---|
| Qwen2.5-1.5B-Instruct Q4_K_M | ✅ GPU program and CPU path | ❌ does not run (see [Pi 5 and QEMU](#pi-5-and-qemu-slm-xload)) | ❌ too large for the 1 GB guest |
| Llama-3.2-1B-Instruct Q4_K_M | ✅ GPU program (since [#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)) and CPU path; tokenizer matches llama.cpp's since [#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486) | not tried | not tried |
| SmolLM2-135M-Instruct Q4_K_M | ✅ CPU path only (no GPU program for its shapes) | ✅ CPU path | not tried |
| `scripts/fixtures/slm/tiny_qwen2.gguf` (773 KB test model) | — | — | ✅ CPU path, used by `make test`; its output is not meaningful text |

Measured speeds for each row are in
[`results.md`](../results.md#other-models-the-cpu-path-and-the-pi-5), not
repeated here.

**Llama-3.2-1B on the Jetson** runs on the GPU program since PR #1476
(#1431, interleaved RoPE pairing and Llama 3's `rope_freqs`): `slm outcheck`
passes, 16 of 16 tokens identical between the GPU program and the CPU path, on
three boots (boot 3's verdict line was cut off by the capture; its 16 picks
match) (PR #1476, [`../evidence/1431/`](../evidence/1431/README.md)). Since
[#1468](https://github.com/SLM-OS/SLM-Operating-System/issues/1468) both paths
use the GGUF's RMSNorm epsilon (1e-5 for Llama; `slm load` prints it). Measured
with D1's method after that fix, it decodes at 57.1 tok/s against llama.cpp's
67.5 ([`results.md`](../results.md#llama-32-1b-against-linux-jetson)). Since
[#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486) SLM-OS
tokenizes Llama 3 prompts with `llama-bpe`'s split, as llama.cpp does, and keeps
llama.cpp's greedy tokens for the first 249, 25 and 244 tokens of the three short
prompts ([`results.md`](../results.md#output-agreement-with-llamacpp)). Known
gap: long prompts are slow (8.2 s to the first token for the 2048-token prompt,
measured before #1486, when SLM-OS tokenized it to 2280 tokens,
[#1488](https://github.com/SLM-OS/SLM-Operating-System/issues/1488)). D1's Llama
GPU captures predate the fix and show the old failure. Llama uses its own chat template, so prompts go in with `--raw`
([`slm-prompt.md`](slm-prompt.md#prompt-text-and-options)).

---

## Supported files

- **Format:** GGUF v3, with the tokenizer (vocabulary and merges) inside the
  file. No separate tokenizer file is read.
- **Architectures:** decoder-only transformers of the LLaMA family that SLM-OS
  implements: `qwen2` and `llama` (RMSNorm, RoPE, grouped-query attention,
  SwiGLU). Encoder-only, encoder-decoder, mixture-of-experts and
  vision-language models are not supported. Why GGUF:
  [ADR 0015](../adr/0015-gguf-model-format.md).
- **Quantization:** Q4_K_M files (Q4_K and Q6_K blocks) are the tested case;
  the CPU kernels also handle Q4_0, Q5_0 and Q8_0 blocks. The GPU program is
  built for Qwen2.5-1.5B's Q4_K/Q6_K layout and needs activation sizes that are
  multiples of 256 ([`../design/slm-gpu-program.md`](../design/slm-gpu-program.md)).
- **Size:** at most 2 GiB per file (`MAX_PLAUSIBLE_GGUF_BYTES`,
  `runtime/src/slm/registry.rs`).
- **Loaded at once:** 4 models (`SLM_MAX_SLOTS`). A fifth `slm load` fails
  with `failed to parse ... (not a GGUF or unsupported architecture)`, a
  misleading message for a full table
  ([#1472](https://github.com/SLM-OS/SLM-Operating-System/issues/1472)); `slm unload` one first.

---

## Step 1: Fetch and verify on the host

`scripts/fetch-slm.sh` downloads a registered model from Hugging Face and
accepts it only if its SHA256 matches the hash pinned in the script (#1414).
Its registry:

```
$ scripts/fetch-slm.sh --list
model                                     size_mb   url
qwen2.5-1.5b-instruct-q4_k_m                 1014   https://huggingface.co/Qwen/Qwen2.5-1.5B-Instruct-GGUF/resolve/main/qwen2.5-1.5b-instruct-q4_k_m.gguf
llama-3.2-1b-instruct-q4_k_m                  808   https://huggingface.co/bartowski/Llama-3.2-1B-Instruct-GGUF/resolve/main/Llama-3.2-1B-Instruct-Q4_K_M.gguf
```

| Model | Bytes | Pinned SHA256 |
|---|---|---|
| `qwen2.5-1.5b-instruct-q4_k_m` | 1,117,320,736 | `6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e` |
| `llama-3.2-1b-instruct-q4_k_m` | 807,694,464 | `6f85a640a97cf2bf5b8e764087b1e83da0fdb51d7c9fab7d0fece9385611df83` |

Both pins equal the hash Hugging Face publishes for the file. The Qwen pin is
the file every Qwen figure in [`results.md`](../results.md) was measured with.
The `size_mb` column of `--list` is a rough figure stored in the script; for
Qwen it is below the real size (1,117,320,736 bytes, 1065 MiB, as the boot
lines below show;
[#1477](https://github.com/SLM-OS/SLM-Operating-System/issues/1477)); the byte
counts and the pins in the table are what the check uses.

Run the script from the top of the source checkout. A download prints
`curl`'s progress and ends with the same `OK: <path>  (sha256=...)` line as
`--verify-only`; the Qwen file is about 1.1 GB.

```bash
scripts/fetch-slm.sh                                    # Qwen into ./build/slm-models/
scripts/fetch-slm.sh --model llama-3.2-1b-instruct-q4_k_m
scripts/fetch-slm.sh --target ~/models --verify-only    # check a copy already on disk
scripts/fetch-slm.sh --print-sha                        # hash of the file on disk
```

`--target DIR` sets the directory (default `./build/slm-models`); the file
name inside it is fixed by the registry (`qwen2.5-1.5b-instruct-q4_k_m.gguf`,
`llama-3.2-1b-instruct-q4_k_m.gguf`). A file already there that matches is
left alone.

**Verifying a copy** (run on the development host, 2026-12-08):

```
$ scripts/fetch-slm.sh --target ~/models --verify-only
OK: /home/john/models/qwen2.5-1.5b-instruct-q4_k_m.gguf  (sha256=6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e)
```

**A file that does not match is refused.** The same check on a 4 KB file of
random bytes under the Qwen name:

```
$ scripts/fetch-slm.sh --target /tmp/bad --verify-only
fetch-slm.sh: SHA256 mismatch for '/tmp/bad/qwen2.5-1.5b-instruct-q4_k_m.gguf'.
  expected: 6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e
  actual:   84d5e41325ae179712360d95ec0097abf50d5cd214639d3127387dc064a7025f
$ echo $?
5
```

A download is written to `<name>.gguf.part` and renamed only after its hash
matches; on a mismatch the partial file is deleted and the script exits 5, so a
file the publisher has replaced is never accepted under the model's name. Exit
codes: 0 verified, 1 file missing, 2 usage, 3 missing tool (`curl`,
`sha256sum`) or bash older than 4, 4 no valid pin for the model, 5 SHA256
mismatch. `make test-fetch-slm` (part of `make test`) checks this behaviour
with a stub `curl`.

**SmolLM2-135M** is not in the registry. D1 used
`SmolLM2-135M-Instruct.Q4_K_M.gguf`, sha256
`8030f04528538d47bda434f6f0bdf3952c40a58123e4d5e755332f23731a8684`
([D1 manifest](../evidence/bench-2026-12/jetson-linux/smol-maxn-jc/manifest.json));
a copy fetched by hand is checked with `sha256sum` against that value. #1486 also changed SmolLM2's split to llama.cpp's `smollm` rule (each digit alone, GPT-2's split between them; before, GPT-2's split alone). Its tokens change only where a whitespace run meets a digit or with non-ASCII digits: 27 of the 516 host-corpus strings, none of the D1 prompts, so its published figures stand. Checked on the host corpus only, not re-run on a board. Adding a
model to the registry means hashing a hand download, checking the hash against
the publisher's, and adding the URL, size, file name and pin to the arrays at
the top of the script.

### Optional: inspect the file

`host-tools/gguf-inspect` prints a GGUF's header, metadata and tensor list:

```bash
cargo run --manifest-path host-tools/gguf-inspect/Cargo.toml -- \
    build/slm-models/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

For Qwen2.5-1.5B-Instruct the metadata reads `general.architecture = qwen2`,
`qwen2.block_count = 28`, `qwen2.embedding_length = 1536`,
`qwen2.attention.head_count = 12`, `qwen2.attention.head_count_kv = 2`, and the
vocabulary has 151,936 entries (the same values `slm load` prints in Step 3).

---

## Step 2 (Jetson): put the model on disk

SLM-OS on the Jetson has no NVMe or SD driver of its own. Instead, its EFI stub
asks the UEFI firmware, before the firmware hands over, to read every
`\slmos\models\*.gguf` file it can see on any FAT or ext4 volume, NVMe first
([ADR 0002](../adr/0002-uefi-model-delivery.md)). The kernel checks each file
again and shows it read-only under `/boot/models`. Models therefore change only
by writing the disk from the board's SD-card Linux and rebooting.

The board must already boot SLM-OS UEFI-direct: build with
`make kernel PLATFORM=JETSON_ORIN_NANO` and deploy with
`scripts/jetson-uefi-deploy.sh <board-ip>` from the host, with the board running
its SD-card Linux and reachable as `root` over SSH with a key. The full guide,
including partitioning the NVMe, is
[`../deploy/jetson-uefi-direct.md`](../deploy/jetson-uefi-direct.md).

Both options below are done with the board running its **SD-card Linux**, and
`<board-ip>` is that Linux's address. How to get there from a running SLM-OS
depends on the board's boot order: a board whose power-on default is SD Linux
gets there with a power cycle; on a board set up to boot SLM-OS by default,
press F11 on the serial console when the firmware prints `F11 to enter Boot
Manager Menu` (about 20 s after power-on) and choose "UEFI SD Device" (deploy
guide, "Ways back to SD Linux").

There are two places to put the file. **A board set up with the deploy guide's
defaults uses B**: its ESP is too small for Qwen. A is for a board whose ESP
was made larger, as the deploy guide's one-time setup describes.

**A. On the SLM-OS EFI system partition (ESP).** This needs an ESP larger than
the model: the 512 MiB ESP the deploy guide creates by default cannot hold the
1.1 GB Qwen file, and jetson-nano-1 had its ESP grown to 4 GiB for
this. (The [deploy guide](../deploy/jetson-uefi-direct.md)'s "Models on disk"
section says the ESP is too small for a model; that is true of the default
size only.) With
the board in SD Linux, from the host:

```bash
scripts/jetson-uefi-deploy.sh --put <board-ip> \
    build/slm-models/qwen2.5-1.5b-instruct-q4_k_m.gguf \
    slmos/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

`--put` copies the file to the board, runs `fsck.vfat -n` on the ESP first,
creates the directory, writes the file, and then reads it back from a fresh
mount and compares its sha256 with the local file's, so a copy that does not
match the verified host file is reported as an error. It does not reboot the
board. D1 put its three models on the ESP this way.

**B. On the NVMe ext4 partition.** In the deploy guide's layout the NVMe has
`nvme0n1p1`, the ext4 `APP` partition, and `nvme0n1p2`, the FAT32 ESP;
`lsblk -f` on the board shows which is which. First copy the verified file
from the host to the NVMe (it needs about 1.1 GB free there):

```bash
ssh root@<board-ip> 'mount /dev/nvme0n1p1 /mnt && mkdir -p /mnt/slmos/models'
scp build/slm-models/qwen2.5-1.5b-instruct-q4_k_m.gguf root@<board-ip>:/mnt/slmos/models/
```

Then log in to the board's SD Linux (`ssh root@<board-ip>`), check the file and
unmount (as the deploy guide's "Models on disk" section shows):

```bash
sync
sha256sum /mnt/slmos/models/*.gguf
umount /mnt
```

The `sha256sum` line must print the pin from Step 1
(`6a1a2eb6...e9407e` for Qwen).

A copy on the SD card's root filesystem under `/slmos/models/` is read only if
no NVMe volume has a file of the same name; it reads far slower (ADR 0002).

**Limits:** 4 files, 2 GiB per file, ASCII file names of at most 63 bytes.

Then boot SLM-OS. `scripts/jetson-uefi-deploy.sh --bootnext <board-ip>` sets
the firmware's one-time boot to the "SLM-OS NVMe" entry and reboots the board
itself, writing nothing; a fresh deploy does the same after writing the image.
On a board that boots SLM-OS by default, a plain `reboot` from SD Linux does
too.

### What the boot shows

The stub prints progress while it reads, and the kernel prints one line per
file it accepted. Board capture, jetson-nano-2, 2026-12
(`docs/evidence/nic-25/final/slmos/final_image_c5e1e44e/raw/boot_console_slmos.txt`;
the stub's read is timed from the medium the file was on):

```
[slmos] model 128 / 1065 MiB
...
[slmos] model 1024 / 1065 MiB
...
[INFO] Boot model qwen2.5-1.5b-instruct-q4_k_m.gguf: 1065 MiB at 0x1fd600000 (stub read 6372 ms, hash 612 ms, clean 38 ms; kernel verify 268 ms)
...
[INFO]   1 boot model(s) at /boot/models
```

"kernel verify" means the kernel re-read the GGUF magic and the stub's hash of
the copy in memory and they matched; it checks that the file arrived intact,
not that it is the pinned file (that is Step 1's check, and `--put`'s
read-back). A file that fails prints `Boot model <name> failed its check (<rc>),
dropped` and does not appear under `/boot/models`. Any read failure in the stub
prints a `[slmos] model` line and the boot continues without that file. The stub
stops reading after 180 s.

---

## Step 3 (Jetson): load it

Board capture, jetson-nano-1, D1 boot 1, 2026-12-07
(`docs/evidence/bench-2026-12/jetson-slmos/boot1/jetson-slmos-probe.txt`, with
all three D1 models on the ESP):

```
slmos> ls /boot/models
/boot/models:
  qwen2.5-1.5b-instruct-q4_k_m.gguf  (1117320736 bytes)
  smollm2-135m-instruct-q4_k_m.gguf  (105454144 bytes)
  llama-3.2-1b-instruct-q4_k_m.gguf  (807694464 bytes)
```

Board capture, D1 boot 3 (`.../boot3/qwen-boot3.txt`):

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
[slm] loaded handle=0  arch=qwen2  blocks=28 hidden=1536 head=12/2 head_dim=128 vocab=151936 ctx=32768 source=1065 MB
[slm] zero-copy from boot memory, 346 ms
```

`slm load` of a `/boot/models` file maps the pages the stub filled; nothing is
copied. `slm unload` leaves those pages reserved, so the file can be loaded
again without a reboot, and the memory is not returned to the system until the
next boot. The handle (`0` here) is what `slm launch` takes. `slm list` shows
every loaded model:

```
slmos> slm list
Loaded SLMs (3):
  Idx  Arch              Vocab     Source(MB)  Name
  ---  ----              -----     ----------  ----
  0    qwen2             151936    1065        qwen2.5-1.5b-instruct-q4_k_m
  1    llama             49152     100         smollm2-135m-instruct-q4_k_m
  2    llama             128256    770         llama-3.2-1b-instruct-q4_k_m
```

(board capture, D1 boot 1, `.../boot1/llama-boot1.txt`). `slm info <handle>`
prints the full metadata.

The next step is [`slm-prompt.md`](slm-prompt.md): open a session with
`slm launch` and run a prompt.

---

## Pi 5 and QEMU: `slm xload`

Without firmware model delivery, a GGUF reaches SLM-OS over the network.
`slm xload <name> <total>` receives exactly `<total>` bytes over the telnet
shell into memory and registers the model; `scripts/tools/slm-xload.py` is the
host side:

```
usage: slm-xload.py [-h] [--port PORT] [--connect-timeout CONNECT_TIMEOUT]
                    [--load-timeout LOAD_TIMEOUT]
                    host name path
```

`name` is the registry name (at most 31 characters); `--port` defaults to 2323.
The board needs networking and the telnet server. Pi 5 builds start both at
boot (`NET_TELNETD_AUTOSTART`); in QEMU (`make run`, which forwards host port
2323 to the guest) they are started by hand at the `slmos>` prompt:

```
slmos> net init
slmos> telnetd start
[TCPSH] Listening on 0.0.0.0:2323 (unauthenticated — trusted networks only)
telnetd: listening on port 2323
```

and on the host, here with the test model (QEMU, this checkout, 2026-12-08):

```
$ python3 scripts/tools/slm-xload.py 127.0.0.1 tiny scripts/fixtures/slm/tiny_qwen2.gguf
[slm-xload] scripts/fixtures/slm/tiny_qwen2.gguf -> 127.0.0.1:2323 as 'tiny' (773280 bytes)
[slm-xload] kernel: SLM-XLOAD ready name=tiny total=773280
[slm-xload] kernel: SLM-XLOAD done received=773280
  [slm] loaded handle=0  arch=qwen2  blocks=2 hidden=256 head=8/2 head_dim=32 vocab=266 ctx=128 source=0 MB
[slm-xload] streamed 773280 bytes in 0.0s (628.30 MB/s)
```

The kernel gives up with `SLM-XLOAD err received=<N> reason=stall` after 5 s
with no bytes, or `reason=closed` if the connection drops. The telnet server
has no authentication; use it only on a trusted network.

On the Pi 5, SmolLM2-135M loads this way. Board capture, pi-5-2, D1, 2026-12-07
(`docs/evidence/bench-2026-12/pi5-slmos/smol-xload-boot2.txt`, progress lines
shortened):

```
[slm-xload] /home/john/models/SmolLM2-135M-Instruct.Q4_K_M.gguf -> 192.168.4.97:2323 as 'smol' (105454144 bytes)
[slm-xload] kernel: SLM-XLOAD ready name=smol total=105454144
  4980736/105454144 (4.7%) | 0.95 MB/s | ETA 101s
  ...
[slm-xload] kernel: SLM-XLOAD done received=105454144
  [slm] loaded handle=0  arch=llama  blocks=30 hidden=576 head=9/3 head_dim=64 vocab=49152 ctx=8192 source=100 MB
[slm-xload] streamed 105454144 bytes in 90.3s (1.11 MB/s)
```

**Qwen2.5-1.5B does not run on the Pi 5.** In D1 its upload stalled at 5 % and
the client timed out (`.../pi5-slmos/qwen-xload-boot1.txt`): the Pi 5 Ethernet
driver does not carry bulk traffic
([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)). Whether
the file would load once uploaded is untested. `slm xload` streams the file
into a buffer that is contiguous in virtual memory but may be built from
scattered 2 MB physical blocks (`kbuf_alloc`, #789), and the registry adopts
those pages without copying, so it needs about the file's size in free 2 MB
blocks, not one large block; SLM-OS uses 4 GB of the Pi 5's RAM (`RAM_SIZE`,
`kernel/include/platform.h`). None of it is the model weight pool.
[`results.md`](../results.md#other-models-the-cpu-path-and-the-pi-5)
gives the 512 MB weight pool as a reason; that pool holds ONNX weights and is
not on the GGUF path ([#1473](https://github.com/SLM-OS/SLM-Operating-System/issues/1473)).

**QEMU** runs the tiny test model and small models only: the guest has 1 GB of
RAM and a 4 MB Rust heap, which holds the CPU path's KV cache
([`../design/slm-integration.md`](../design/slm-integration.md#memory-plan)).

### Loading from a file

`slm load <vfs-path>` also reads a GGUF from any VFS path, such as
`/mnt/files/<name>.gguf` on a Pi 5 SD card. It reads the whole file into one
buffer and then copies it into the registry's own pages, so it needs about
twice the file size free at once; a missing path prints
`slm load: <path>: file not found`. For anything larger than a test model,
`slm xload` (one buffer, adopted without a copy) or, on the Jetson,
`/boot/models` (no copy) are the paths that work.

---

## See also

- [`slm-prompt.md`](slm-prompt.md) — sessions, prompts, telemetry, checking
  the GPU output
- [`slm-component.md`](slm-component.md) — the model as a message-bus service
- [`../design/slm-integration.md`](../design/slm-integration.md) — runtime
  stack, memory plan, forward paths
- [`../deploy/jetson-uefi-direct.md`](../deploy/jetson-uefi-direct.md) — build,
  deploy and boot on the Jetson
- [`../adr/0002-uefi-model-delivery.md`](../adr/0002-uefi-model-delivery.md),
  [`../adr/0015-gguf-model-format.md`](../adr/0015-gguf-model-format.md)
- [`../deploy/slm-put.md`](../deploy/slm-put.md) — uploading other files

*Last updated: 8 December 2026*
