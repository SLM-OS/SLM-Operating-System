Filed, not fixed, because each is outside the review's scope or would change shipped behaviour:

| issue | what |
|---|---|
| [#1524](https://github.com/SLM-OS/SLM-Operating-System/issues/1524) | `model_mem`: the 8-bit slot generation wraps, so a handle that went stale 256 reuses ago validates again. The replay is now keyed on slots; the allocator is unchanged. |
| [#1527](https://github.com/SLM-OS/SLM-Operating-System/issues/1527) | Learned eviction policies break ties by candidate slot order (stable-sort ranks, first-index argmax). Corrected in round 2: score ties affect XGBoost, not the MLP. |
| [#1528](https://github.com/SLM-OS/SLM-Operating-System/issues/1528) | The shipped `ARCPolicy` sees only faults and keys on slot ids, so in the replay it is not ARC. |
| [#1529](https://github.com/SLM-OS/SLM-Operating-System/issues/1529) | `docs/results.md` and `docs/eviction.md` still give `bench eviction` figures from before #1522. |
| [#1530](https://github.com/SLM-OS/SLM-Operating-System/issues/1530) | The kernel's XGBoost gives 62.7 % on multimodel_skew where page-sim's reaches the optimum (50.6 %). |
