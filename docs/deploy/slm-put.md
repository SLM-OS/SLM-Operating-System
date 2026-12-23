# `slm-put.py` — Upload a File to the SLM-OS Shell

`scripts/tools/slm-put.py` copies a file from the host into a running SLM-OS
instance's filesystem (normally under `/mnt/files`) through the shell, with
no SD card removal, Pi OS or SSH. The "slm-" prefix means SLM-OS: this is the
tool for ordinary files (Lua scripts, inputs, policy blobs, ONNX models). The
related tools are:

| Tool | For |
|---|---|
| `slm-put.py` | any file, into the VFS |
| [`slm-xload.py`](../tutorials/slm-models.md#pi-5-and-qemu-slm-xload) | a GGUF language model, straight into the `slm` registry (no file is written) |
| `slm-put-image.py` | an image, converted to a 28x28 MNIST FP32 input, then uploaded with `slm-put.py` |
| `slm-get.py` | the reverse direction, a file from the device (`xget-bin`) |
| `jetson-uefi-deploy.sh --put` | a file onto the Jetson's ESP from SD Linux, for example a model for `/boot/models` ([`jetson-uefi-direct.md`](jetson-uefi-direct.md)) |

---

## Usage

```bash
python3 scripts/tools/slm-put.py <host> <local_path> <remote_path>
python3 scripts/tools/slm-put.py --labctl <sbc_name> <local_path> <remote_path>
python3 scripts/tools/slm-put.py --transport serial <serial_target> <local_path> <remote_path>
```

QEMU, this checkout, 2026-12-08 (`make run` forwards host port 2323 to the
guest, after `net init` and `telnetd start` in the guest):

```
$ python3 scripts/tools/slm-put.py 127.0.0.1 scripts/fixtures/mock_camera_digit.bin /mnt/files/digit.bin
uploaded 3.1 KB to /mnt/files/digit.bin via telnet:127.0.0.1 protocol=binary in 0s (60.2 KB/s avg)
```

The writable directories under `/mnt/files` are listed in
[`../contracts/device-file-contract.md`](../contracts/device-file-contract.md).

## Options

| Option | Default | Meaning |
|---|---|---|
| `--protocol {auto,binary,framed,legacy}` | `auto` | `binary`: the `xput-bin` raw byte stream, much faster than `framed`, which hex-encodes (#597; no measured ratio is recorded in `results.md`). `framed`: hex-encoded `xput` chunks. `legacy`: `put` / `put -a`. `auto` tries `binary`, then `framed`, then `legacy`, as the kernel supports them. |
| `--transport {telnet,serial}` | `telnet` | `binary` needs telnet; over serial `auto` uses `framed`. |
| `--port N` | 2323 | Telnet port. |
| `--labctl` | | Resolve the target as an SBC name through `labctl info`. |
| `--chunk-bytes N` | 16384 | Raw bytes per `framed` / `legacy` chunk before hex encoding; capped at run time to fit `SHELL_MAX_LINE` (about 16,363 bytes). |
| `--prompt TEXT` | `slmos> ` | Shell prompt to wait for. |
| `--timeout S` | 60 | Seconds to wait for each prompt. Shorter values make large uploads slower, not faster: a timeout forces a reconnect. |
| `--connect-retries N` / `--retry-delay S` | 1 / 1.0 | Connection attempts (telnet or serial) and the delay between them. |
| `--chunk-retries N` | 3 | Recovery attempts after a chunk loses its connection. |
| `--no-resume` | | Send the whole file instead of going on from an interrupted upload. |
| `--no-verify-size` | | Skip the final `stat` size check. |
| `--debug` | | Print raw shell responses to stderr. |

**Existing files (`binary`).** The board writes the upload to
`<remote_path>.xput-tmp` and renames it over `<remote_path>` when all bytes have
arrived. An existing file of any size is replaced, and a failed upload leaves it
as it was. The filesystem needs room for both files at once; if it has none, the
upload fails with `reason=write` and the partial copy is removed. Deleting the
old file first (`rm`) makes the room. The name `<remote_path>.xput-tmp` is
reserved for uploads: any file there is replaced without a question, and a
directory there makes the upload fail. `framed` and `legacy` write into the file
itself, so a failed upload leaves a partial file there.

**Resume.** An interrupted `binary` or `framed` upload goes on where it stopped
when the same command is run again, but only if a checksum shows that the bytes
on the board are the start of the local file; otherwise it starts over (#1706).
For `binary` these are the bytes in `<remote_path>.xput-tmp`, which stay on the
board until the next upload to that path or an `rm`. Checking them takes a while
for a large partial copy, because the tool computes the checksum at a few MB/s.
If the path with `.xput-tmp` added is longer than the 127 characters the shell
allows, the tool cannot check and sends everything. `legacy` cannot check an
existing prefix, so a new run truncates the remote file and starts from 0. Within
one run, `framed` and `legacy` retry a chunk that loses its connection from the
last confirmed offset (for `legacy`, the remote file's `stat` size); `binary`
ends with an error.

**Older kernels and older copies of this tool.** A kernel from before #1706
resumes on the size alone, so against one `binary` and `auto` use `framed`, with
a message. An older `slm-put.py` works with a newer kernel, which makes it send
every file whole. The older tool with an older kernel has the defect: a changed
file that is not smaller keeps old bytes and is reported as uploaded.

## Device-side prerequisites

For `--transport telnet` the target needs networking, the telnet server and a
writable filesystem (`/mnt/files`). Pi 5 and Jetson builds start the network and
telnet server at boot (`NET_TELNETD_AUTOSTART`, default ON there); QEMU and
other builds need, at the `slmos>` prompt:

```text
net init
telnetd start
mkdir /mnt/files/policies      # only if the target directory does not exist
```

The telnet shell has no authentication (`telnetd start` says
`unauthenticated — trusted networks only`); anyone who reaches port 2323 has the
shell. Use it on a trusted network only.

`--transport serial` opens the shell with `labctl connect <target>` and waits
for the `slmos> ` prompt; it is for recovery and bring-up when the network is
not up.

**labctl note.** `--labctl` and `--transport serial` run the `labctl` command-line
tool. In the SLM-OS lab, hardware is driven only through the labctl MCP
server, not its CLI, so those two modes are for setups where the CLI is
allowed; over the network, give the board's address directly.

## Validation status

Host-side tests: `python3 scripts/tools/test_slm_tooling.py`.

Hardware validation, on pi-5-2, was recorded in April 2026, before `binary`
existed: direct telnet, telnet with `--labctl`, serial, `framed` probing and
resume over telnet and serial, `legacy` resume over telnet. `binary` was not part
of that list; the QEMU run above used it, and so did the QEMU checks of #1706
(replacing, resuming and a full filesystem, 2026-12-22).

## Notes

- The transport is the shell itself, framed at the command level, and is not
  authenticated.
- `framed` and `legacy` send hex, so they move half the bytes per line that
  `binary` does and are much slower; `auto` avoids them when it can.
- The uploader waits for the prompt after each chunk and expects a clean
  shell session on the remote end.

*Last updated: 22 December 2026*
