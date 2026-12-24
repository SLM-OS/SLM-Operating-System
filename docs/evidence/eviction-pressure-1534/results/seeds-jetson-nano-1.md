# jetson-nano-1: all recorded traces, replayed offline

Output of `tools/seed_table.py`, 1.233 ms per fault; the tool says how the columns are made.
"Its share of the gain" compares `model_aware` with the best simple policy of the same
trace; negative = worse. Corrected 2026-12-24: `arc` is now the policy SLM-OS ships, modelled
([what changed](../README.md#correction-2026-12-24-the-arc-figures)).

512 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1412 | 51386 | 1412 | 54810 | lru | 1283 | 0.3% | 48.0 | 1334 | 60% |
| 2 | 979 | 2740 | 813 | 3940 | arc | 574 | 0.4% | 17.3 | 574 | 100% |
| 3 | 1392 | 103958 | 3345 | 134640 | lru | 957 | 1.4% | 5.1 | 962 | 99% |
| 4 | 1890 | 87863 | 1718 | 93524 | arc | 1356 | 0.7% | 11.4 | 1407 | 86% |
| 5 | 1958 | 150489 | 12926 | 4332 | lru | 647 | 3.8% | 1.7 | 665 | 99% |

448 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 251745 | 226771 | 21304 | 78313 | arc | 13541 | 11.6% | 0.4 | 22948 | -21% |
| 2 | 359323 | 285307 | 34762 | 27415 | first_candidate | 18100 | 11.2% | 0.4 | 36331 | -96% |
| 3 | 110310 | 155581 | 16297 | 161716 | arc | 6330 | 21.5% | 0.2 | 9575 | 67% |
| 4 | 262031 | 255511 | 26652 | 117009 | arc | 14135 | 16.1% | 0.3 | 23871 | 22% |
| 5 | 189618 | 150489 | 34486 | 30316 | first_candidate | 10060 | 32.1% | 0.1 | 15894 | 71% |
