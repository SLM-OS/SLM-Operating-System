# A remote session ends when its client is gone (#1695, #1814)

Captures for PR #1827: the boot series on both boards (2026-12-25), and the earlier runs that led to the changes.

**Result.** jetson-nano-1: 14 of 14 cold boots pass. pi-5-1: 15 of 15, the 14 planned ones and one extra (S10b).
The full series was run because the PR changes `kernel/sched/sched.c`.

## Images

All built with the operator library (529920 B, 43 operators).

| Boot | Kernel | Built from |
|---|---|---|
| O | production, default options, main without the PR | 285695bec |
| F | production, default options | 829d3b500 |
| S1 to S10, S10b | production, `NET_SSHD=ON` | 829d3b500 |
| TA, TB | test kernels, `NET_SSHD=ON`, 11 and 10 tests, each repeated 10 times | 829d3b500 |

A boot passes when the prompt comes (TA, TB: every test 10 of 10), all secondary CPUs are online, and there is no new
`[ERROR]` line, no macb `TX timed out` line (#1846) and no failed check. Every boot was a cold one with at least 45 s of
power off before it. The image on the pi-5-1 card was hashed after every deploy (`pi-5-1/deploys.txt`); the Jetson's was
compared by the deploy script (`jetson-nano-1/deploy-*.txt`).

## Checks on the last S boot

| | Check | jetson-nano-1 | pi-5-1 |
|---|---|---|---|
| a | 4,320,000 bytes over SSH, four ways, compared byte for byte (#1814) | 4 of 4 identical | 4 of 4 identical |
| b | OpenSSH session idle for 1200 s, then a command | ok (second try, below) | ok |
| c | clients dropped in 13 situations, SSH and telnet | 13 of 13, 13 of 13 | 13 of 13, 13 of 13 |
| d | 150 SSH clients dropped while `admin` draws | no task left | no task left |
| e | four SSH clients dropped with 40 KB unread | last one gone after 124 s, fifth login ok | last one gone after 184 s, fifth login ok |
| g | the 60 s limit for a paused session that blocks a command | waiting command answered after 60.8 s | 60.5 s |
| h | the 60 s limit for a stalled `slm prompt` (SmolLM2-135M) | prompt ended 61 s after its last token | 62 s, on S10b |
| f | `sshd status`, `tasks`, `canary`, `netstat` | no session left, stacks intact, TX errors 0 | the same, on S10 and S10b |

In h, a client that kept reading with pauses of 20 s got all 3900 tokens (126,750 bytes): in 240 s on jetson-nano-1 and in
636 s on pi-5-1. The stalled prompt stood at 545 tokens and at 111. In both, 15 other prompts were refused until the session
was closed, the next prompts ran, and the Rust heap was unchanged.

## Benches, main against the PR

One boot per side. `bench context 1 1000` six times, `bench ipc same` and `bench ipc cross` ten times each. Means and ranges in ns.

| | jetson-nano-1 O | jetson-nano-1 F | pi-5-1 O | pi-5-1 F |
|---|---|---|---|---|
| context | 161.3 (160-164) | 161.3 (161-162) | 233.7 (233-234) | 233.7 (233-234) |
| ipc same | 692.2 (691-694) | 695.6 (694-697) | 932.1 (927-938) | 929.5 (928-935) |
| ipc cross | 2092.8 (2023-2289) | 2141.8 (2040-2304) | 2934.8 (2934-2936) | 2939.9 (2936-2943) |

jetson-nano-1 ran with `clocks fixed` and no clock change; pi-5-1 at 1500 MHz.

## What did not go as planned

- **Check b on jetson-nano-1 failed at its first try,** before the 20 minutes began: `Permission denied`
  (`S10-b-idle-run1.out`). The host script started b and c at the same moment. A password check needs 32 MB of the SSH
  server's 48 MB heap, so of two logins at once the second is told that its password is wrong (#1838;
  `[PASSWD] wc_scrypt failed: rc=-125` in `S10-con1.log`). b was repeated on the same boot with its login alone
  and passed, and so did c and d beside it. The first outputs are the `*-run1.*` files.
- **The `lua` line on S1 of pi-5-1 printed an empty line instead of `nil` at first** (`S1-lua-first-try-crlf.log`). A sending
  mistake: the line was sent with CR and LF, and the LF stayed in the console input, where `slm.try_getc()` read it. A
  control on the same boot shows it: Enter alone `nil`, CR and LF an empty line, Enter alone `nil` (`S1-lua-1-enter.log`,
  `S1-lua-2-crlf.log`, `S1-lua-3-enter.log`). The command was not run on O, so main's behaviour here is read from the
  code, not measured.
- **Two model uploads stalled on S10 of pi-5-1,** so check h could not run on that boot. S10 stands for checks a to g.
  - The first upload was sent without pacing by mistake, although `docs/pi5-baremetal-status.md` asks for it, and timed out
    after 101 s (`S10-h-prep-unpaced.out`). The second was paced (1.5 MB/s, `SO_SNDBUF` 6144), was tried without asking
    first, and timed out after 43 s (`S10-h-prep-paced-after-stall.out`).
  - Afterwards 60 of 60 pings were answered, 1.7 s on average and 3.8 s at most, with every error counter at 0
    (`S10-ping-after-stall.txt`, `S10-pre-power-*.log`).
  - S10b is a further cold boot of the same image. The paced upload was its first network load and finished in 149.5 s;
    ping before it 5.8 ms on average. Then h and f passed.
  - The stalls match #1425, which has them on main alone. O had no upload in this series, so "not caused by this PR" is a
    conclusion from #1425 and was not measured here.
- **On TB of jetson-nano-1 two console captures ran at the same time** and shared the output. The firmware's first lines are in
  `TB-first-15-s.log`; the SLM-OS boot and all tests are complete in `TB.log`.

## Warnings on the console

- **`[WARN] shell-tcp: session 1 closed with +1552 bytes still on lwIP heap ... suspect leak`**, once, in check a on pi-5-1
  (`S10-con-a.log`). The heap was back at 72 bytes in every later reading. Main prints it on this board too, with the same
  1552 bytes: `../cpu-par-1170/pi-5-1-27w/b1-console.txt`, main at ae8957ea9. The PR does not change that file.
- **`[WARN] mailbox: slow reply to tag 0x00030046`**, 100 to 102 ms, 50 captured lines during h on pi-5-1
  (`S10b-con-h1.log`, `console-110703.log`, `console-110910.log`). This is #1732. The first two captures hold the same 15
  values in the same order. Their time windows do not overlap, the third starts with the same seven values and then
  differs, and the lines carry no time. Whether the board repeated the values or the serial server sent lines again: not known.
- **`[WARN] xhci: ADDRESS_DEVICE(BSR=0) cc=4`, `usb_core: device_open failed`, `usb_core: hotplug enumerate failed`** on every
  boot of jetson-nano-1. Known and expected on that board: its USB-C port is cabled to the lab host for recovery mode
  (#1852, closed with that explanation). Not a fault.
- **`[WARN] sshd: client took no output for over 60 s ...`**: two from g and one from h on each board, as intended. The test
  kernels print it with their shortened limit.
- **`[WARN] /mnt/files: no store on the SD card, starting a new, EMPTY one`** on O of pi-5-1: intended, the board's own store had
  been set aside. The Jetson keeps `/mnt/files` in RAM and says so on each boot.

## Limits

- **Console gaps.** The console was recorded one labctl call at a time. What a board prints between two calls is lost. Known
  gaps: about 12 s in the first check d on jetson-nano-1 (about 08:40:04 to 08:40:16 UTC), and the exit lines of `sshd-145`
  to `sshd-147` in check d on pi-5-1. An `[ERROR]` line that fell into a gap would not be seen. A macb transmit timeout would:
  `netstat` counts it, and `TX errors` was 0 at the end of every O, F and S boot.
- **TA and TB have no TX error count,** on both boards: the test kernels do not start the network (`Network not initialized`).
- **Throttling on pi-5-1 was read on O and F only** (`Throttling: 0x0`, before and after the benches).
- **The power supplies of the Pi 5 boards were swapped on 2026-12-23 at about 20:40 PST.** No power figure may be compared
  across that time. No power was measured in this series.
- One boot per side does not separate a small effect from a difference between boots.

## Earlier runs

**pi-5-1, superseded (`superseded/pi-5-1/`).** Eight boots on 2026-12-25 with images of 285695bec and f545b585b: O, O3 (main built
again), F and S1 to S5. The series was stopped because the limit for prompts changed the kernel. None of these boots counts.
The boot console of S5 was not captured.

**Both boards, 2026-12-23, before the SSH write fix (`before-write-fix/`).** Image: main 177729973 with #1827 at 19e5b97f4, #1828,
#1812 and #1809 (commit 5ee6eedaf of a test branch).

| | pi-5-1 | jetson-nano-1 |
|---|---|---|
| Telnet client dropped in 13 situations | 13 of 13 (`F10-telnet13.out`) | 13 of 13 (`F10-telnet13.out`) |
| SSH client dropped in 13 situations | 13 of 13 (`S11-ssh13.out`) | **12 of 13** (`S11-ssh13.out`, `S11-stuck.log`) |
| SSH session idle for 20 minutes, then a command | ok (`S11-idle.out`) | ok (`S11-idle.out`) |
| Four SSH clients dropped with 40 KB unread | gone after 115 to 172 s (`S11-flood.out`) | not run |

The case that failed is `admin`: its task went on for more than 19 minutes, because the writer took an old wolfSSH error for a
full send buffer. The boots, benches and test kernels of that series are in `../series-1693-1812/`.

**QEMU, with and without the write fix (`qemu/`)**

| File | Kernel | Result |
|---|---|---|
| `write-tests-old-writer.log` | tests of the fix, writer of 19e5b97f4 | the three write tests fail |
| `write-tests-no-peer-check.log` | fix without the check for a closed peer | `test_session_write_ends_when_peer_gone` fails |
| `write-tests-no-worker.log` | fix without handling the client's messages | `test_session_write_waits_for_live_client` fails |
| `clients-old-writer-output.out` | 19e5b97f4 | sessions of live clients end after 1,048,369 bytes, or 144 KB when the client stops reading |
| `clients-old-writer-admin-delay20.out` | 19e5b97f4 with 20 ms before each write | 2 of 3 dropped `admin` clients leave a task |
| `clients-fixed.out` | 14d09f561 | 12 of 12 drops leave nothing; 4 times 4,320,000 bytes identical |
| `admin-drops-201.out` | 14d09f561 | 201 drops in three runs, none leaves a task; 129 more in two runs whose output was not kept |

The kernel code of 14d09f561 and 6faaa30aa differs in one comment. `sched-objects.txt` compares the functions of `sched.c`,
`task.c`, `task_sleep.c` and `context.S` in the production builds of main 55b4e956 and 6faaa30aa, addresses left out: one
function is new (`sched_call_while_stopped`), and `sched_test_find_queued`, which only tests call, has one padding `nop` less.

## Files

In `jetson-nano-1/` and `pi-5-1/`:

| Files | Content |
|---|---|
| `<boot>-boot.log`, `<boot>-end.log` | boot console, and `netstat` as the last command of the boot |
| `TA.log`, `TB.log` | test kernels, boot to test summary |
| `O-bench.*`, `F-bench.*` | benches, summary (`.out`) and full output (`.log`) |
| `S10-*`, `S10b-*`, `S1-lua*`, `S1-end-before-control.log` | the checks and their console captures |
| `console-<hhmmss>.log`, `shutdowns.log`, `TB-first-15-s.log` | console captures that belong to no single check, by their end time in UTC, and the reply to each `shutdown` |
| `series.txt` | verdict per boot |
| `deploy-*.txt`, `check-*.txt`, `session-clear.txt` | Jetson: deploys, and the boot files and variables before each boot and at the end |
| `card-before.txt`, `deploys.txt` | Pi 5: card hashes before the series (the same after it), and after each deploy |

`tools/` has the host scripts of checks a to h.

**Masked in all files:** LAN addresses (`<board>`, `<gateway>`, `<lan-ip>`), MAC addresses (`<mac>`), the test login (`<user>`, also
in `tools/`, which needs a real name there to run), and private paths (`<repo>`, `<scratch>`, `~`). The password was never
printed. `10.0.2.15` and `10.0.2.2` stay: they are the kernel's built-in defaults. Nothing else is changed.
