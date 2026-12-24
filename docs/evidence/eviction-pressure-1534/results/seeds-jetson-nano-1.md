# jetson-nano-1: all recorded traces, replayed offline

Output of `tools/seed_table.py`, 1.233 ms per fault; the tool says how the columns are made.
"Its share of the gain" compares `model_aware` with the best simple policy of the same
trace; negative = worse. Corrected 2026-12-24: `arc` is now the policy SLM-OS ships
([what changed](../README.md#correction-2026-12-24-the-arc-figures)).

512 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1412 | 51386 | 1412 | 54810 | lru | 1283 | 0.3% | 48.0 | 1334 | 60% |
| 2 | 979 | 2740 | 578 | 3940 | arc | 574 | 0.0% | never | 574 | 100% |
| 3 | 1392 | 103958 | 963 | 134640 | arc | 957 | 0.0% | never | 962 | 17% |
| 4 | 1890 | 87863 | 1487 | 93524 | arc | 1356 | 0.2% | 55.7 | 1407 | 61% |
| 5 | 1958 | 150489 | 672 | 4332 | arc | 647 | 0.1% | never | 665 | 28% |

448 blocks:

| Seed | lru | lfu | arc | first_candidate | best simple | Belady | to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 251745 | 226771 | 23660 | 78313 | arc | 13541 | 14.6% | 0.3 | 22948 | 7% |
| 2 | 359323 | 285307 | 31895 | 27415 | first_candidate | 18100 | 11.2% | 0.4 | 36331 | -96% |
| 3 | 110310 | 155581 | 10922 | 161716 | arc | 6330 | 11.2% | 0.5 | 9575 | 29% |
| 4 | 262031 | 255511 | 24671 | 117009 | arc | 14135 | 13.9% | 0.3 | 23871 | 8% |
| 5 | 189618 | 150489 | 17989 | 30316 | arc | 10060 | 15.6% | 0.3 | 15894 | 26% |
