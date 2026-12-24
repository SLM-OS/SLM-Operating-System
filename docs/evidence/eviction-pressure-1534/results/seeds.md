# All recorded traces, replayed offline

`tools/seed_table.py`. The share of the run is modelled (see the tool); "its share of the
gain" compares `model_aware` with the best simple policy of the same trace, negative = worse.

## pi-5-2, 1.733 ms per fault

64 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 355 | 62222 | 357 | 62664 | lru | 318 | 0.3% | 331 | 65% |
| 2 | 204 | 38048 | 206 | 38227 | lru | 191 | 0.1% | 204 | 0% |
| 3 | 255 | 53932 | 257 | 54108 | lru | 242 | 0.1% | 255 | 0% |
| 4 | 254 | 77819 | 256 | 77970 | lru | 229 | 0.2% | 242 | 48% |
| 5 | 204 | 35718 | 206 | 35954 | lru | 191 | 0.1% | 204 | 0% |

48 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 30430 | 75647 | 30332 | 82604 | arc | 2426 | 65.3% | 2732 | 99% |
| 2 | 28744 | 46159 | 28678 | 47575 | arc | 2171 | 65.9% | 2461 | 99% |
| 3 | 30189 | 62560 | 30113 | 63091 | arc | 2316 | 65.8% | 2630 | 99% |
| 4 | 28209 | 83052 | 28132 | 85142 | arc | 2178 | 64.9% | 2467 | 99% |
| 5 | 29458 | 47233 | 29392 | 47978 | arc | 2217 | 64.8% | 2524 | 99% |

## jetson-nano-1, 1.233 ms per fault

512 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 1412 | 51386 | 1714 | 54810 | lru | 1283 | 0.3% | 1334 | 60% |
| 2 | 979 | 2740 | 993 | 3940 | lru | 574 | 0.7% | 574 | 100% |
| 3 | 1392 | 103958 | 1788 | 134640 | lru | 957 | 1.4% | 962 | 99% |
| 4 | 1890 | 87863 | 2209 | 93524 | lru | 1356 | 1.0% | 1407 | 90% |
| 5 | 1958 | 150489 | 2153 | 4332 | lru | 647 | 3.8% | 665 | 99% |

448 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 251745 | 226771 | 251439 | 78313 | first_candidate | 13541 | 52.3% | 22948 | 85% |
| 2 | 359323 | 285307 | 359092 | 27415 | first_candidate | 18100 | 11.2% | 36331 | -96% |
| 3 | 110310 | 155581 | 110214 | 161716 | arc | 6330 | 74.0% | 9575 | 97% |
| 4 | 262031 | 255511 | 261724 | 117009 | first_candidate | 14135 | 61.2% | 23871 | 91% |
| 5 | 189618 | 150489 | 189399 | 30316 | first_candidate | 10060 | 32.1% | 15894 | 71% |
