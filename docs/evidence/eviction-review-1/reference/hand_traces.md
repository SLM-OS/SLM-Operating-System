# Hand-computed Bélády (OPT) checks

Convention: every access to a block not in the cache is a miss, cold misses included.
OPT evicts the resident block whose next use is furthest away; a block never used again
counts as infinitely far. Ties between "never used again" blocks do not change the miss
count.

## H1: A B C D A B E A B C D E, cache 3 (the textbook FIFO-anomaly trace)

| t | access | resident before | next uses of residents | action | misses |
|---|---|---|---|---|---|
| 0 | A | - | - | miss, load | 1 |
| 1 | B | A | - | miss, load | 2 |
| 2 | C | A B | - | miss, load | 3 |
| 3 | D | A B C | A@4 B@5 C@9 | miss, evict C | 4 |
| 4 | A | A B D | | hit | 4 |
| 5 | B | A B D | | hit | 4 |
| 6 | E | A B D | A@7 B@8 D@10 | miss, evict D | 5 |
| 7 | A | A B E | | hit | 5 |
| 8 | B | A B E | | hit | 5 |
| 9 | C | A B E | A never, B never, E@11 | miss, evict A | 6 |
| 10 | D | B E C | B never, E@11, C never | miss, evict B | 7 |
| 11 | E | E C D | | hit | 7 |

**OPT = 7 misses.** (LRU 10, FIFO 9.)

## H2: (A B C D) x 3, cache 3 (a loop one block larger than the cache)

| t | access | resident before | next uses | action | misses |
|---|---|---|---|---|---|
| 0-2 | A B C | | | 3 cold misses | 3 |
| 3 | D | A B C | A@4 B@5 C@6 | miss, evict C | 4 |
| 4 | A | A B D | | hit | 4 |
| 5 | B | A B D | | hit | 4 |
| 6 | C | A B D | A@8 B@9 D@7 | miss, evict B | 5 |
| 7 | D | A D C | | hit | 5 |
| 8 | A | A D C | | hit | 5 |
| 9 | B | A D C | A never, D@11, C@10 | miss, evict A | 6 |
| 10 | C | D C B | | hit | 6 |
| 11 | D | D C B | | hit | 6 |

**OPT = 6 misses.** LRU misses on all 12 (each access evicts the block needed next).

## H3: A A B B C D A E A F A B, cache 3 (a frequently reused block among one-shots)

| t | access | resident before | next uses | action | misses |
|---|---|---|---|---|---|
| 0 | A | | | miss | 1 |
| 1 | A | A | | hit | 1 |
| 2 | B | A | | miss | 2 |
| 3 | B | A B | | hit | 2 |
| 4 | C | A B | | miss | 3 |
| 5 | D | A B C | A@6 B@11 C never | miss, evict C | 4 |
| 6 | A | A B D | | hit | 4 |
| 7 | E | A B D | A@8 B@11 D never | miss, evict D | 5 |
| 8 | A | A B E | | hit | 5 |
| 9 | F | A B E | A@10 B@11 E never | miss, evict E | 6 |
| 10 | A | A B F | | hit | 6 |
| 11 | B | A B F | | hit | 6 |

**OPT = 6 misses.**

`reference/refsim.py` gives the same three OPT counts (7, 6, 6); the Rust harness's Bélády
policy is checked against them in `runtime/src/mm/eviction/research.rs`
(`belady_matches_hand_computed_traces`).
