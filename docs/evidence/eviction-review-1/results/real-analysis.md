## Set `real`: 8 traces, 8 points, 0 comparisons

### real (split: ood-real)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| llama-3.2-1b@0.25 | 1 | 0.7688 | 0.6855 | **0.6426** | 0.6575 | 0.7688 | 0.7099 | 0.6990 | 0.6990 | 0.7688 | 0.7695 | 0.6990 | 0.7636 | 0.4834 |
| llama-3.2-1b@0.5 | 1 | 0.6122 | 0.3576 | 0.6110 | **0.3560** | 0.6122 | 0.5448 | 0.4555 | 0.4555 | 0.6122 | 0.5056 | 0.4555 | 0.5355 | 0.3095 |
| llama-3.2-1b@0.75 | 1 | 0.6078 | 0.3341 | 0.3091 | 0.6075 | 0.6114 | 0.3060 | 0.2223 | **0.2223** | 0.6078 | 0.2822 | 0.2223 | 0.2884 | 0.1556 |
| llama-3.2-1b@0.9 | 1 | 0.6078 | 0.3209 | 0.1271 | 0.6065 | 0.6109 | 0.1284 | **0.0874** | 0.0903 | 0.6078 | 0.1145 | 0.0903 | 0.1117 | 0.0641 |
| qwen2.5-1.5b@0.25 | 1 | 0.6398 | 0.5895 | 0.6398 | **0.5213** | 0.6398 | 0.6388 | 0.7511 | 0.7624 | 0.6398 | 0.6954 | 0.7624 | 0.6978 | 0.4798 |
| qwen2.5-1.5b@0.5 | 1 | 0.6352 | 0.5543 | 0.6362 | 0.5213 | 0.6352 | 0.5164 | 0.4863 | **0.4863** | 0.6352 | 0.4563 | 0.4863 | 0.4653 | 0.3204 |
| qwen2.5-1.5b@0.75 | 1 | 0.6307 | 0.5259 | 0.3204 | 0.5213 | 0.6335 | 0.2940 | **0.2101** | 0.2169 | 0.6307 | 0.2138 | 0.2169 | 0.2367 | 0.1618 |
| qwen2.5-1.5b@0.9 | 1 | 0.6296 | 0.4998 | 0.1308 | 0.6287 | 0.6332 | 0.1245 | 0.0755 | **0.0755** | 0.6296 | 0.0737 | 0.0755 | 0.0881 | 0.0666 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| llama-3.2-1b@0.25 | arc | slm | +0.1262 | – | – | n = 1 | – |
| llama-3.2-1b@0.25 | arc | xgboost | +0.1269 | – | – | n = 1 | – |
| llama-3.2-1b@0.25 | arc | mlp | +0.0564 | – | – | n = 1 | – |
| llama-3.2-1b@0.25 | arc | cacheus | +0.1209 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | slm | +0.2561 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | xgboost | +0.1496 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | mlp | +0.0995 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | cacheus | +0.1795 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | slm | +0.3855 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | xgboost | +0.0599 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | mlp | +0.0000 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | cacheus | +0.0662 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | slm | +0.5204 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | xgboost | +0.0271 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | mlp | +0.0029 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | cacheus | +0.0243 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | slm | +0.1185 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | xgboost | +0.1741 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | mlp | +0.2412 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | cacheus | +0.1766 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | slm | +0.1490 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | xgboost | -0.0300 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | mlp | +0.0000 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | cacheus | -0.0210 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | slm | +0.4206 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | xgboost | +0.0037 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | mlp | +0.0068 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | cacheus | +0.0266 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | slm | +0.5541 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | xgboost | -0.0018 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | mlp | +0.0000 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | cacheus | +0.0126 | – | – | n = 1 | – |

## Headline: pooled over each split

| set | split | traces | mean best-simple fault rate | policy | mean diff vs best simple | 95 % CI |
|---|---|---|---|---|---|---|
| real | ood-real | 8 | 0.3252 | belady | -0.0700 | [-0.1199, -0.0201] |
| real | ood-real | 8 | 0.3252 | cacheus | +0.0732 | [+0.0089, +0.1375] |
| real | ood-real | 8 | 0.3252 | mlp | +0.0509 | [-0.0202, +0.1219] |
| real | ood-real | 8 | 0.3252 | slm | +0.3163 | [+0.1678, +0.4648] |
| real | ood-real | 8 | 0.3252 | xgboost | +0.0637 | [-0.0007, +0.1281] |

## Tally (95 % CI verdicts)

| set | policy | better | no difference shown | worse | n = 1 |
|---|---|---|---|---|---|
| real | cacheus | 0 | 0 | 0 | 8 |
| real | mlp | 0 | 0 | 0 | 8 |
| real | slm | 0 | 0 | 0 | 8 |
| real | xgboost | 0 | 0 | 0 | 8 |
