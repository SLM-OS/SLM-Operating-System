# pi-5-2: all recorded traces, replayed offline

Output of `tools/seed_table.py`, 1.733 ms per fault; the tool says how the columns are made.
"Its share of the gain" compares `model_aware` with the best simple policy of the same
trace; negative = worse. Corrected 2026-12-24: `arc` is now the policy SLM-OS ships, modelled
([what changed](../README.md#correction-2026-12-24-the-arc-figures)).

64 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 355 | 62222 | 6308 | 62664 | lru | 318 | 0.3% | 55.8 | 331 | 65% |
| 2 | 204 | 38048 | 204 | 38227 | lru | 191 | 0.1% | 358.0 | 204 | 0% |
| 3 | 255 | 53932 | 255 | 54108 | lru | 242 | 0.1% | 4211.6 | 255 | 0% |
| 4 | 254 | 77819 | 6992 | 77970 | lru | 229 | 0.2% | 83.6 | 242 | 48% |
| 5 | 204 | 35718 | 204 | 35954 | lru | 191 | 0.1% | 388.3 | 204 | 0% |

48 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 30430 | 75647 | 5040 | 82604 | arc | 2426 | 15.0% | 0.5 | 2732 | 88% |
| 2 | 28744 | 46159 | 4646 | 47575 | arc | 2171 | 15.3% | 0.4 | 2461 | 88% |
| 3 | 30189 | 62560 | 4915 | 63091 | arc | 2316 | 15.2% | 0.4 | 2630 | 88% |
| 4 | 28209 | 83052 | 4607 | 85142 | arc | 2178 | 14.7% | 0.5 | 2467 | 88% |
| 5 | 29458 | 47233 | 4758 | 47978 | arc | 2217 | 14.7% | 0.5 | 2524 | 88% |
