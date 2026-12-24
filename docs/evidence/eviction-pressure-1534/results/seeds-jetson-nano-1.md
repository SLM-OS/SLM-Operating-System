# jetson-nano-1: all recorded traces, replayed offline

Output of `tools/seed_table.py`, 1.233 ms per fault; the tool says how the columns are made.
"Its share of the gain" compares `model_aware` with the best simple policy of the same
trace; negative = worse.

512 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1412 | 51386 | 1714 | 54810 | lru | 1283 | 0.3% | 48.0 | 1334 | 60% |
| 2 | 979 | 2740 | 993 | 3940 | lru | 574 | 0.7% | 9.6 | 574 | 100% |
| 3 | 1392 | 103958 | 1788 | 134640 | lru | 957 | 1.4% | 5.1 | 962 | 99% |
| 4 | 1890 | 87863 | 2209 | 93524 | lru | 1356 | 1.0% | 7.2 | 1407 | 90% |
| 5 | 1958 | 150489 | 2153 | 4332 | lru | 647 | 3.8% | 1.7 | 665 | 99% |

448 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 251745 | 226771 | 251439 | 78313 | first_candidate | 13541 | 52.3% | 0.0 | 22948 | 85% |
| 2 | 359323 | 285307 | 359092 | 27415 | first_candidate | 18100 | 11.2% | 0.4 | 36331 | -96% |
| 3 | 110310 | 155581 | 110214 | 161716 | arc | 6330 | 74.0% | 0.0 | 9575 | 97% |
| 4 | 262031 | 255511 | 261724 | 117009 | first_candidate | 14135 | 61.2% | 0.0 | 23871 | 91% |
| 5 | 189618 | 150489 | 189399 | 30316 | first_candidate | 10060 | 32.1% | 0.1 | 15894 | 71% |
