| board | fill | candidates | slm | xgboost | mlp | cacheus |
|---|---|---|---|---|---|---|
| jetson-nano-1 | 2 MB RAM copy (1.22 ms) | 8 | 0.03 % | 0.22 % | 0.22 % | 0.48 % |
| jetson-nano-1 | 2 MB RAM copy (1.22 ms) | 64 | 0.15 % | 1.46 % | 1.47 % | 2.98 % |
| jetson-nano-1 | 2 MB RAM copy (1.22 ms) | 256 | 0.50 % | 7.27 % | 7.28 % | 13.75 % |
| pi-5-2 | 2 MB RAM copy (2.80 ms) | 8 | 0.02 % | 0.16 % | 0.16 % | 0.35 % |
| pi-5-2 | 2 MB RAM copy (2.80 ms) | 64 | 0.13 % | 1.12 % | 1.12 % | 2.27 % |
| pi-5-2 | 2 MB RAM copy (2.80 ms) | 256 | 0.42 % | 5.34 % | 5.33 % | 10.28 % |
| pi-5-2 | 2 MB littlefs-over-RAM read (5.23 ms) | 8 | 0.01 % | 0.08 % | 0.09 % | 0.19 % |
| pi-5-2 | 2 MB littlefs-over-RAM read (5.23 ms) | 64 | 0.07 % | 0.60 % | 0.60 % | 1.23 % |
| pi-5-2 | 2 MB littlefs-over-RAM read (5.23 ms) | 256 | 0.23 % | 2.92 % | 2.92 % | 5.77 % |

Cell: the fault reduction against the cheapest simple policy (first_candidate, lru or lfu at that size) needed before the learned policy's own decision time is paid back.
