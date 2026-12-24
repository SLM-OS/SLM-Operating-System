# Log

Times in UTC.

- 2026-12-24, about 22:30: folder prepared off the board. No claim, no card, no boot.
  - Tools copied from `../pi5-cpu-final/tools/` and changed: `rules.py` (fast level, tag), both drivers, `board_loop.py`, `summarize.py`,
    `compare.py` (all thread counts), `test_tools.py`. New: `config.json` with `config.py`, `check_rules.py`, and the `probe` steps in both
    drivers. `idle_probe.py` is not needed any more.
  - **`check_rules.py` ran** on the recorded data: `rules-check.txt`.
  - **`test_tools.py` has not run.** The changed drivers, `summarize.py` and `compare.py` have not run either; only their syntax was checked.
- Open before the first boot: the owner's decision on the fan, the SLM-OS image, the test against the stub, the two probe boots, `config.json`.
