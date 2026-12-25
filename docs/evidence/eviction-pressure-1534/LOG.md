# Log: changes to the method after METHOD.md

## 2026-12-24, after the trial boots, before any counted run

Trial boots: jetson-nano-1 (twice; the first stopped at the first `slm pager on`) and
pi-5-2 (three; the first two did not reach a paged arm). Image `9b8524955`,
`WEIGHT_PAGER=ON`.

1. **MNIST is unloaded first.** Every boot preloads it into the weight pool, and
   `slm pager on` refuses to take a pool that holds an ONNX model's weights.
2. **The Pi 5 loads its three tenants from `/mnt/files/smol.gguf`,** on a 160 MB file
   store put on the card for these runs, not by network upload: an upload took 245 s
   per copy. The SD arms compare every block of the card's own copy with the loaded
   one, so the two files are shown to be the same.
3. **The card's copy is `0:/slmstore/smol1534.gguf`.**
4. **`over-lru-sd` is not in the counted boots.** One 2 MB block takes 0.69 s to read
   from the card (the driver moves data by PIO at 25 MHz, about 3 MB/s), so this one
   request of 4 tokens takes over 15 minutes. It ran once, in the trial boot, and is
   reported as one uncounted run. Its cost per fault does not depend on the policy; the
   counted `switch-lru-sd` arm measures the same thing five times.
5. **New tools:** `replay.py` (board counts against an offline replay, criterion 2, and
   Belady's count, criterion 4), `trace_run.py` (records the traces),
   `collect_power.py` (copies labctl's replies).
6. **Pager overhead is reported apart from eviction.** On the Jetson the pager itself
   slows decode, because a matrix is multiplied in one piece per block. `fit-lru`
   measures that without evictions. A comparison with `resident` contains both.
7. **The traces** of seeds 1 to 5 are recorded after the arms of the last counted boot.
   Seed 1 was also recorded in the Jetson trial boot, to check the recorder's capacity.

## 2026-12-24, after counted boot 2 of 5 on each board, from the critic's first round

The image and the arms already measured stay as they are. The changes were made with the
results of boots 1 and 2 known; none of them removes an arm or relaxes a criterion.

8. **Whole-request time is compared as well as decode speed.** After a change of tenant,
   all blocks are read before the first token, so decode speed can't show the cost of
   `switch-lru`. The table now compares tokens per second of request time (tokens /
   sum of `total_ms`) and TTFT with `resident`, by the same rule as decode speed.
   METHOD.md's comparison by decode speed alone would have hidden that cost.
9. **Counters after every request, and a new arm `fit2-lru` on the Jetson** (Llama and
   SmolLM2 in the 1024 MB pool, where both fit), from boot 3 on: n=3. `fit-lru` covers
   Qwen only, so those two tenants had no measure of the pager's own overhead. The
   counters are also read in `resident`, so the gaps between prompts are the same in
   every arm; boots 1 and 2 lack these gaps in all arms.
10. **The full cost of a fault is fitted, not taken from the counters.** `fill_ns` +
    `decide_ns` leaves out the snapshot of the pool, the bookkeeping, and the comparison
    of a block's first fill. The cost is the slope of request time on faults, with one
    constant per request, over all paged arms with the same source; requests in which a
    block was compared are left out. Criterion 4 uses this cost.
11. **An offline yardstick, `model_aware`,** in `replay.py`: evict the blocks of models
    that are not running first, then the running model's most recently used block except
    the last two. Belady's count is a bound that needs the future; this rule shows how
    much of the gap can be closed without learning. It is not in SLM-OS and no arm runs
    it. The rule was written, and "except the last two" chosen (from 0, 1, 2 and 4),
    after looking at seed 1; seeds 2 to 5 were not recorded yet and test it.

Items 1 to 7 describe what was done before the counted runs, but this file was first
committed at 01:16 UTC, after boots 1 and 2 had started (00:34 UTC). The runner that carries
those changes was committed before them, at 00:32 UTC (`692d82786`).

## 2026-12-24, after the counted runs

12. **`seed_table.py`** replays all five recorded traces of a board and gives the gain that
    is left on each. The share of the run is modelled there, because only seed 1 was run
    under every arm. On seed 2 of the Jetson the yardstick rule is worse than
    `first_candidate`; it was not changed after that.
13. **Final image.** `72619dbd3` was booted once per board with a shorter arm list
    (`final-image/`): same text and fault counts as the counted boots. On the Jetson the
    script was started before the network was up and stopped with "No route to host"; it
    was started again on the same boot.
14. **Break-even fill cost,** from the critic's second round: `seed_table.py` also gives the
    cost per fault from which criterion 4 would be met. The first write-up said that no
    better policy can matter if any one model fits; that holds for the RAM copy only.

## 2026-12-24, after the merge of #1825

15. **`arc` corrected.** `seed_table.py` counted published ARC under the name of the shipped
    `arc` (#1528). It now takes the shipped policy's counts from `results/arc-timed.csv`,
    written by the new `arc_shipped.py`. A first draft of the correction used the host test's
    counts (`results/shipped-policies.csv`) directly; the critic showed that they hold only
    for that test's clock, which stands still. They now serve to check `arc_shipped.py`.
    The critic's second round showed that four sample timings understate the spread, so the
    tool now sweeps 33 timings and the statements use the swept range.
    `replay.py` calls its column `arc_published`. No recorded run and no other count changed.
    Old and new figures: README.md, "Correction".
16. **The training gate's replay added** (`results/schedule-aware.md`), done after step 0 and
    first posted on #1534 with `arc` counts from the host test with the still clock. They are
    replaced by `results/arc-timed.csv`: the `arc` rows are gone from `kernel-policies.csv`,
    and `schedule_aware.py` and `tight_pool.py` read the modelled counts. New columns: the
    share over `arc`'s timings, and from how many faults of the best shipped policy the rule
    reaches 90 %. The rule's own counts did not change.
17. **The learned policies replayed again,** after the critic of the replay's pull request. The
    first counts came from traces converted with `--weights-only`, not from the committed
    `*.evt.xz`, and were up to 5.3 times as high in the smaller pool. `cacheus_all5`, shipped but
    left out, is added. The critic also found that `tight_pool.py why` took a model's last pass
    with a fault for its last pass: "next pass" and "later" change in seven rows.
18. **Embedding blocks by model** (2026-12-25, after the merge of #1855). `schedule-aware.md`
    says which models' output layers read the embedding blocks, and gives the shares closed if
    the other blocks count as nearest. Both were first posted on #1534. No count changed.
