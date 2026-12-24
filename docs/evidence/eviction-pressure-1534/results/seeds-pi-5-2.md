# pi-5-2: all recorded traces, replayed offline

Output of `tools/seed_table.py`, 1.733 ms per fault; the tool says how the columns are made.
"Its share of the gain" compares `model_aware` with the best simple policy of the same
trace; negative = worse. Corrected 2026-12-24: `arc` is now the policy SLM-OS ships
([what changed](../README.md#correction-2026-12-24-the-arc-figures)).

64 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 355 | 62222 | 335 | 62664 | arc | 318 | 0.1% | 4297.0 | 331 | 24% |
| 2 | 204 | 38048 | 206 | 38227 | lru | 191 | 0.1% | 358.0 | 204 | 0% |
| 3 | 255 | 53932 | 257 | 54108 | lru | 242 | 0.1% | 4211.6 | 255 | 0% |
| 4 | 254 | 77819 | 245 | 77970 | arc | 229 | 0.1% | 274.1 | 242 | 19% |
| 5 | 204 | 35718 | 206 | 35954 | lru | 191 | 0.1% | 388.3 | 204 | 0% |

64 blocks, filled from the SD card at 671.013 ms per fault: to gain 4.6 %, 5.6 %, 4.5 %,
5.8 % and 5.5 % of the run for seeds 1 to 5 (the tool's last argument); the other columns
stay the same.

48 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 30430 | 75647 | 5105 | 82604 | arc | 2426 | 15.3% | 0.4 | 2732 | 89% |
| 2 | 28744 | 46159 | 4979 | 47575 | arc | 2171 | 17.0% | 0.4 | 2461 | 90% |
| 3 | 30189 | 62560 | 5073 | 63091 | arc | 2316 | 16.0% | 0.4 | 2630 | 89% |
| 4 | 28209 | 83052 | 4735 | 85142 | arc | 2178 | 15.4% | 0.4 | 2467 | 89% |
| 5 | 29458 | 47233 | 4746 | 47978 | arc | 2217 | 14.6% | 0.5 | 2524 | 88% |
