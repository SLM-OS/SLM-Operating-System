# pi-5-2: all recorded traces, replayed offline

Output of `tools/seed_table.py`, 1.733 ms per fault; the tool says how the columns are made.
"Its share of the gain" compares `model_aware` with the best simple policy of the same
trace; negative = worse.

64 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 355 | 62222 | 357 | 62664 | lru | 318 | 0.3% | 55.8 | 331 | 65% |
| 2 | 204 | 38048 | 206 | 38227 | lru | 191 | 0.1% | 358.0 | 204 | 0% |
| 3 | 255 | 53932 | 257 | 54108 | lru | 242 | 0.1% | 4211.6 | 255 | 0% |
| 4 | 254 | 77819 | 256 | 77970 | lru | 229 | 0.2% | 83.6 | 242 | 48% |
| 5 | 204 | 35718 | 206 | 35954 | lru | 191 | 0.1% | 388.3 | 204 | 0% |

48 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 30430 | 75647 | 30332 | 82604 | arc | 2426 | 65.3% | 0.0 | 2732 | 99% |
| 2 | 28744 | 46159 | 28678 | 47575 | arc | 2171 | 65.9% | 0.0 | 2461 | 99% |
| 3 | 30189 | 62560 | 30113 | 63091 | arc | 2316 | 65.8% | 0.0 | 2630 | 99% |
| 4 | 28209 | 83052 | 28132 | 85142 | arc | 2178 | 64.9% | 0.0 | 2467 | 99% |
| 5 | 29458 | 47233 | 29392 | 47978 | arc | 2217 | 64.8% | 0.0 | 2524 | 99% |
