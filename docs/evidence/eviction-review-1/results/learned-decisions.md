| policy | traces | decisions | newest load | LRU block | index 0 | top score tied | newest alone at top |
|---|---|---|---|---|---|---|---|
| mlp | train-exact | 12,401 | 99.7 % | 0.8 % | 29.4 % | 0.0 % | 99.7 % |
| mlp | page-sim | 130,513 | 99.7 % | 0.6 % | 31.2 % | 0.0 % | 99.7 % |
| mlp | family loop | 17,047 | 99.1 % | 0.1 % | 0.4 % | 0.0 % | 99.1 % |
| mlp | family scan | 5,736 | 92.4 % | 0.1 % | 2.6 % | 0.0 % | 92.4 % |
| mlp | family zipf | 18,267 | 100.0 % | 0.0 % | 0.0 % | 0.0 % | 100.0 % |
| mlp | family phase | 34,789 | 100.0 % | 0.0 % | 0.0 % | 0.0 % | 100.0 % |
| mlp | family mixed | 21,442 | 100.0 % | 0.0 % | 17.2 % | 0.0 % | 100.0 % |
| mlp | real | 356,036 | 100.0 % | 0.7 % | 0.0 % | 0.0 % | 100.0 % |
| xgboost | train-exact | 10,858 | 67.4 % | 0.5 % | 3.9 % | 22.7 % | 66.6 % |
| xgboost | page-sim | 116,452 | 67.2 % | 0.6 % | 7.9 % | 21.7 % | 66.5 % |
| xgboost | family loop | 18,824 | 66.4 % | 2.2 % | 0.8 % | 0.2 % | 66.4 % |
| xgboost | family scan | 4,261 | 89.3 % | 10.2 % | 0.0 % | 8.9 % | 89.3 % |
| xgboost | family zipf | 26,275 | 78.2 % | 0.3 % | 1.9 % | 0.1 % | 78.2 % |
| xgboost | family phase | 31,479 | 86.5 % | 6.1 % | 1.1 % | 0.2 % | 86.5 % |
| xgboost | family mixed | 31,058 | 83.7 % | 5.0 % | 1.3 % | 0.0 % | 83.7 % |
| xgboost | real | 365,321 | 60.9 % | 0.2 % | 8.0 % | 6.4 % | 59.2 % |

Shares of eviction decisions, both pools. Traces: the 8 train-exact scenarios, the 80 page-sim instances of the first evaluation (`traces-pagesim-r0`, the control's set), seed 1001 of every family point, and the 8 real traces.
