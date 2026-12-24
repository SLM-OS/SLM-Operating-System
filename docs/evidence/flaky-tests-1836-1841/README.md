# Flaky tests: the board runs of #1836 and #1841

Three cold boots on jetson-nano-1 and three on pi-5-2, on 2026-12-24 between 13:41 and
13:58 UTC. The production image shows that the board still boots. The test kernel runs the
changed tests. In the third image the litmus test's writer lacks its `dmb` on purpose, to
see whether the test notices.

## Images

| Image | Commit | Board | `slmos.bin` sha256 |
|---|---|---|---|
| 1 production | 28a9ced1e | jetson-nano-1 | `527d227e556484125150dd20c589315f12172e6f198053849a7123a57f62d87d` |
| 1 production | 28a9ced1e | pi-5-2 | `804d0e19bcfcb2246795af1798649240fd18bf3b21db718e181e29d753032fe2` |
| 2 test kernel, 13 tests, 10 times each | 28a9ced1e | jetson-nano-1 | `c7c952e93860424c8c6d4e880891d99233dbbade977da6e642a77f421b7d5325` |
| 2 test kernel, 13 tests, 10 times each | 28a9ced1e | pi-5-2 | `39abb1e9d08b00cffd176f96d10b4748789399a055daf365827c3e2c980dc8b1` |
| 3 `test_litmus_patterns_pass` without the `dmb`, 10 times | 8361fa185 | jetson-nano-1 | `d154e8b52f1d737a174720535e5951a3b42e774eba84d225f73d170e6e0db893` |
| 3 `test_litmus_patterns_pass` without the `dmb`, 10 times | 8361fa185 | pi-5-2 | `a70b391e15e3dcf1de25d104180831b1a713504737f15f40219aac81bf23f5c5` |

28a9ced1e is the head of #1841 with #1836 in it. Its tree, 5e9b27872, is also the tree of
`main` at a595a9832, where both PRs are merged. 8361fa185 is 28a9ced1e with one line
removed (`no-dmb.diff`); it was never pushed. Both test kernels were built with
`TEST_FILTER` and `TEST_REPEAT=10`. Each boot log names the commit it ran.

## Results

| Image | jetson-nano-1 | pi-5-2 |
|---|---|---|
| 1 | prompt, 6 of 6 CPUs, no `[ERROR]` line | prompt, 4 of 4 CPUs; the one `[ERROR]` line is the known pcie1 one (#1622) |
| 2 | 130 of 130 pass, none ignored | 130 of 130 pass, none ignored |
| 3 | 10 of 10 fail: forbidden outcomes in 295 of 300 P2 rows, in no row of P1 and P3 to P6 | 10 of 10 fail: forbidden outcomes in 113 of 120 P2 rows, in no row of P1 and P3 to P6 |

P2 is message passing ordered by `dmb`, so it is the only judged pattern that uses the
removed line. S1 and S2 leave out the barrier between the two accesses on purpose: their
outcomes are allowed, and the test reports them without judging them. QEMU did not show the missing `dmb` (5 of 5 runs passed).

## The rule for image 3

`no-dmb-rule.txt` was written at 06:22 UTC, seven hours before the first boot. In short:

- The same test must first pass 10 of 10 on that board with the `dmb` in place (image 2).
- Then any repeat that fails with forbidden outcomes means the board catches the fault.
- Ten passes mean it does not. Any other failure is neither result.

Both boards met the first condition, and both caught the fault.

## Limits

- This is not a boot series: each image was booted once per board.
- The Jetson log of image 2 lacks a few seconds, because the first capture stopped at the
  prompt while the tests were still running. The totals are the kernel's own, from the
  summary at the end of the log. For the lines that were captured, the count of held rows is
  0 of 90 in each of nine runs.
- On the Pi 5, `pi-5-2-1-production.txt` was taken from the session transcript of the agent
  that ran the boot. The other logs were saved from the serial captures.
- The shell starts beside the tests and prints into a few result rows. A count of rows by
  pattern can therefore come out one to three short for P1.
- pi-5-2 has neither heatsink nor fan. It read 27.9, 33.9 and 33.4 C with throttle word 0x0,
  once per boot, at 1.5 GHz, on the 27 W supply fitted that day at about 04:40 UTC. The times
  in the logs are no speed figures.

## Files

`<board>-<image>-*.txt` are the consoles. The Jetson files start at SLM-OS's first line; the
lines of the board's own firmware before it are left out, and the first line says how many.
MAC and IP addresses are replaced, and the build directory is cut from source paths.
`jetson-nano-1-boot-state-before.txt` and `-after.txt` are the output of
`scripts/jetson-uefi-deploy.sh --check`; they are identical. The Pi 5's card was compared by
hash and is as before: `kernel_2712.img` 26495c0b, `slmstore/files.lfs` ae91ec8f,
`config.txt` b72050f2, `armstub8-2712.bin` d9fdf67d.
