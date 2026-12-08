# `slm-modelctl.py` — Runtime Blob Operator Wrapper

`scripts/tools/slm-modelctl.py` stages, activates, rolls back and autoloads
the **runtime blobs** of SLM-OS's learned scheduler and eviction policies
(formats: [`../contracts/runtime-blob-formats.md`](../contracts/runtime-blob-formats.md)).
The "slm-" prefix means SLM-OS: this tool does not handle language models. A
GGUF goes in with `slm-xload.py` or onto the Jetson ESP
([`../tutorials/slm-models.md`](../tutorials/slm-models.md)); ordinary files go
in with [`slm-put.py`](slm-put.md), which this tool uses for its uploads.

It wraps the shell's `sched model ...` and `eviction model ...` commands. The
CLI is subcommand-based; the old positional upload form still works as
compatibility mode.

**labctl note.** `--labctl`, `--transport serial` and `--tryboot` run the
`labctl` command-line tool (`labctl info`, `labctl connect`, `labctl ssh`). In
the SLM-OS lab, hardware is driven only through the labctl MCP server, not its
CLI, so those modes are for setups where the CLI is allowed. Over the network,
give the board's address with `--target <ip>`; `--target` defaults to
`pi-5-2`, a lab board name, so set it explicitly elsewhere.

## Usage

```bash
python3 scripts/tools/slm-modelctl.py apply [options] <domain> <kind> <local_path> [remote_path]
python3 scripts/tools/slm-modelctl.py load [options] <domain> <kind> <local_path> [remote_path]
python3 scripts/tools/slm-modelctl.py apply [options] --http-url <url> <domain> <kind> [remote_path]
python3 scripts/tools/slm-modelctl.py load [options] --http-url <url> <domain> <kind> [remote_path]
python3 scripts/tools/slm-modelctl.py activate [options] <domain> <kind>
python3 scripts/tools/slm-modelctl.py rollback [options] <domain> <kind>
python3 scripts/tools/slm-modelctl.py clear [options] <domain> <kind>
python3 scripts/tools/slm-modelctl.py autoload-status [options] <domain>
python3 scripts/tools/slm-modelctl.py autoload-set [options] <domain> <kind> <remote_path>
python3 scripts/tools/slm-modelctl.py autoload-clear [options] <domain> <kind>
python3 scripts/tools/slm-modelctl.py status [options] <domain>
python3 scripts/tools/slm-modelctl.py probe [options] {ai_mlp,ai_ppo}
python3 scripts/tools/slm-modelctl.py doctor [options]
```

Compatibility mode still works:

```bash
python3 scripts/tools/slm-modelctl.py [options] <domain> <kind> <local_path> [remote_path]
```

That legacy form is treated as `apply ...`.

Examples:

```bash
python3 scripts/tools/slm-modelctl.py \
  apply \
  --target pi-5-2 \
  --labctl \
  eviction cacheus_config \
  build/policies/cacheus.blob

python3 scripts/tools/slm-modelctl.py \
  load \
  --target pi-5-2 \
  --transport serial \
  --clear-first \
  sched config \
  build/policies/sched-config.blob

python3 scripts/tools/slm-modelctl.py \
  activate \
  --target pi-5-2 \
  sched mlp

python3 scripts/tools/slm-modelctl.py \
  rollback \
  --target pi-5-2 \
  eviction cacheus_config

python3 scripts/tools/slm-modelctl.py \
  autoload-set \
  --target pi-5-2 \
  sched config \
  /mnt/files/models/sched-config.blob

python3 scripts/tools/slm-modelctl.py \
  autoload-status \
  --target pi-5-2 \
  sched

python3 scripts/tools/slm-modelctl.py \
  status \
  --target pi-5-2 \
  sched

python3 scripts/tools/slm-modelctl.py \
  probe \
  --target pi-5-2 \
  --labctl \
  ai_mlp

python3 scripts/tools/slm-modelctl.py \
  apply \
  --target pi-5-2 \
  --labctl \
  --clear-first \
  --probe-raw 7 \
  sched mlp \
  /tmp/sched-mlp-probe.blob

python3 scripts/tools/slm-modelctl.py \
  apply \
  --target pi-5-2 \
  --labctl \
  --http-url http://10.0.2.2:8080/cacheus.blob \
  --sha256 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef \
  eviction cacheus_config
```

## Flags

`<domain>` is `eviction` or `sched`; `<kind>` is a blob kind within it
(`runtime-blob-formats.md`). Common to every subcommand:

| Flag | Default | Meaning |
|---|---|---|
| `--target <name-or-host>` | `pi-5-2` | Board name (with `--labctl` or serial) or host / IP. |
| `--transport {telnet,serial}` | `telnet` | Shell and upload transport. |
| `--protocol {auto,framed,legacy}` | `auto` | Passed to `slm-put.py`; its `auto` also tries the faster `binary` stream. |
| `--labctl` | | Resolve the telnet target through `labctl info`. |
| `--port N` | 2323 | Telnet port. |
| `--prompt TEXT` | `slmos> ` | Shell prompt. |
| `--timeout S` | 10.0 | Prompt timeout in seconds. |
| `--connect-retries N` / `--retry-delay S` | 1 / 1.0 | Shell connection attempts and the delay between them. |
| `--chunk-bytes N` | 512 | Bytes per upload chunk before hex encoding (for `framed` / `legacy`). |
| `--tryboot` | | Reboot a Pi OS maintenance boot into one-shot SLM-OS first (Notes). |
| `--debug` | | Print raw shell responses. |

`load` and `apply`:

| Flag | Meaning |
|---|---|
| `--clear-first` | Run `<domain> model clear <kind>` before loading. |
| `--autoload` | After a successful load, also record the blob for boot autoload. |
| `--http-url <url>` | Fetch the blob on the device with `http get` instead of uploading it. |
| `--sha256 <hex>` | Expected SHA-256 for `--http-url`; the device rejects a mismatch. |

`apply` only (`load` rejects these):

| Flag | Meaning |
|---|---|
| `--probe-raw <n>` | After activating, run a scheduler probe that must return raw action `n`. |
| `--probe-policy {ai_mlp,ai_ppo}` | Scheduler policy for `--probe-raw`. |
| `--probe-sleep-ms <n>` | Probe task run time before sampling (default 50). |

`probe` only: `--expect-raw <n>` (fail unless the raw action matches) and
`--sleep-ms <n>` (probe task run time, default 50).

## Notes

- Default remote path is `/mnt/files/policies/<filename>`.
- For `--http-url`, the default remote path still uses the fetched
  filename under `/mnt/files/policies/`.
- `slm-modelctl.py` now enforces the standard operator-managed blob
  roots from `docs/contracts/device-file-contract.md`:
  - `/mnt/files/policies/`
  - `/mnt/files/models/`
- `/mnt/files/autoload/` is reserved as a system-managed area. The
  wrapper will reject `load`, `apply`, and `autoload-set` paths there
  instead of treating it as a normal upload target.
- Standard writable path conventions under `/mnt/files` are documented
  in `docs/contracts/device-file-contract.md`.
- `slm-put.py` now auto-caps chunk sizes to stay under the shell line
  limit while still allowing larger requested chunk sizes.
- `--tryboot` is intended for dual-boot Pi maintenance workflows such as
  `pi-5-2`. It logs in to the board's Pi OS with `labctl ssh`, sends
  `sudo reboot '0 tryboot'` at the shell prompt and waits for the
  disconnect. An SSH key login is preferred: the shell prompt then appears
  without a password prompt and no password is needed. Agents log in with
  SSH keys from the lab host; passwords are held by the owner and aren't
  stored in the repo. Only if ssh asks for a password does the script take
  one, from the `SLMOS_MODELCTL_PASSWORD` environment variable or, when
  stdin is a terminal, from a `getpass` prompt (not echoed). It never
  prints the password. With neither available it stops at once with an
  error naming the variable; a rejected password is reported, not retried.
  The script holds no password.
- With `--transport serial`, `slm-modelctl.py` now sequences shell
  access and uploads instead of trying to hold two serial-console
  sessions at once.
- This wrapper intentionally does not hide the underlying shell
  contract. It is a workflow convenience layer, not a new control
  plane.
- `--http-url` uses the target's own network path and the shell-level
  `http get` command; it avoids host-side upload entirely.
- `autoload-set` expects a blob path that already exists on the target.
- `autoload-status` now reflects the kernel's authoritative managed
  autoload metadata, including the canonical managed path plus the
  recorded size/checksum identity for each present entry.
- `doctor` checks that the standard writable directories exist on the
  target and reports a basic network state summary from `ifconfig`.
- `load/apply --autoload` is the common operator path when the same
  staged blob should also be used on the next boot.
- for shell-driven `--http-url` flows, `slm-modelctl.py` waits for the
  target network stack to become usable before issuing `http get`
- if the generated `http get ...` shell line would exceed the shell
  limit, `slm-modelctl.py` automatically uploads and runs a tiny Lua
  helper instead so long signed URLs still work
- With `--sha256`, the target computes the downloaded file's SHA-256
  before the final rename and rejects the fetch on mismatch.

## Validation status

The hardware validation below was done on pi-5-2 in April 2026; the script's
blob workflow last changed on 2026-04-25 (a9fe5f05). Since then only the
`--tryboot` login changed (#1423, host-tested). No later board run is
recorded.

- direct-run host-side functional coverage exists in:
  - `python3 scripts/tools/test_slm_tooling.py`
  - `python3 scripts/tools/test_slm_modelctl_tryboot.py` (the `--tryboot`
    login against a fake `labctl`: password from the variable or the
    prompt, key login, missing and rejected password; part of `make test`
    as `test-slm-modelctl-host`)
- hardware-validated on `pi-5-2` for explicit lifecycle subcommands:
  - `load`
  - `activate`
  - `rollback`
  - `clear`
  - `status`
- hardware-validated on `pi-5-2` for both upload/control transports:
  - telnet + `--labctl`
  - serial fallback
- hardware-validated on `pi-5-2` for the maintenance-OS workflow too
  (before the login took its password from the environment or a prompt;
  the new login path is host-tested only):
  - authenticate to Pi OS over `labctl ssh`
  - trigger one-shot `sudo reboot '0 tryboot'`
  - wait for the SLM-OS shell to become ready
  - run the same upload + lifecycle flow automatically
- hardware-validated on `pi-5-2` for on-device HTTP fetch:
  - shell `http get ... <sha256>`
  - Lua/admin `slm.http_get(..., sha256)`
  - `slm-modelctl.py apply --http-url --sha256 ...`
- `probe` is hardware-validated on `pi-5-2` for:
  - `ai_mlp` with a deterministic runtime `sched_mlp` blob forcing raw action `7`
  - `ai_ppo` with a deterministic runtime `sched_ppo` blob forcing raw action `13`
- the multi-step remote-script flow is in place and working for both
  current scheduler AI policies
- `apply --probe-raw` is hardware-validated on `pi-5-2` for the
  `sched mlp` one-shot load + activate + probe flow

*Last updated: 8 December 2026*
