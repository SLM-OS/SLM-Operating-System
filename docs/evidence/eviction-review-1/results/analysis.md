## Set `families`: 150 traces, 15 points, 60 comparisons

### loop (split: ood-literature)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| loop-1.1 | 10 | 0.9998 | 0.9997 | 0.2390 | 0.9997 | 0.9998 | 0.3359 | 0.1588 | **0.1587** | 0.9998 | 0.3721 | 0.2161 | 0.3721 | 0.1233 |
| loop-1.5 | 10 | 0.9998 | 0.9997 | 0.6421 | 0.9997 | 0.9998 | 0.6409 | 0.3876 | **0.3876** | 0.9998 | 0.5010 | 0.4277 | 0.5010 | 0.3619 |
| loop-3.0 | 10 | 0.9997 | 0.9994 | 0.9937 | 0.9994 | 0.9997 | 0.9496 | **0.6963** | 0.6963 | 0.9997 | 0.7243 | 0.7088 | 0.7233 | 0.6845 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| loop-1.1 | load_mru | slm | +0.8411 | 0.0180 | [+0.8282, +0.8540] | worse | worse |
| loop-1.1 | load_mru | xgboost | +0.2134 | 0.0271 | [+0.1940, +0.2328] | worse | worse |
| loop-1.1 | load_mru | mlp | +0.0573 | 0.0452 | [+0.0250, +0.0897] | worse | – |
| loop-1.1 | load_mru | cacheus | +0.2134 | 0.0271 | [+0.1940, +0.2328] | worse | worse |
| loop-1.5 | load_mru | slm | +0.6123 | 0.0098 | [+0.6053, +0.6193] | worse | worse |
| loop-1.5 | load_mru | xgboost | +0.1134 | 0.0105 | [+0.1059, +0.1209] | worse | worse |
| loop-1.5 | load_mru | mlp | +0.0401 | 0.0333 | [+0.0163, +0.0639] | worse | – |
| loop-1.5 | load_mru | cacheus | +0.1134 | 0.0105 | [+0.1059, +0.1209] | worse | worse |
| loop-3.0 | first_candidate | slm | +0.3034 | 0.0064 | [+0.2988, +0.3080] | worse | worse |
| loop-3.0 | first_candidate | xgboost | +0.0281 | 0.0060 | [+0.0238, +0.0323] | worse | worse |
| loop-3.0 | first_candidate | mlp | +0.0126 | 0.0143 | [+0.0023, +0.0228] | worse | – |
| loop-3.0 | first_candidate | cacheus | +0.0270 | 0.0069 | [+0.0221, +0.0319] | worse | worse |

### mixed (split: ood-literature)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed-30-50-20 | 10 | 0.7812 | 0.6577 | 0.7539 | **0.5237** | 0.7932 | 0.7412 | 0.6194 | 0.6167 | 0.7812 | 0.8643 | 0.6148 | 0.8643 | 0.3795 |
| mixed-40-30-30 | 10 | 0.8985 | 0.8150 | 0.8001 | **0.5117** | 0.9057 | 0.7916 | 0.6168 | 0.6155 | 0.8985 | 0.9019 | 0.6146 | 0.9019 | 0.4073 |
| mixed-50-30-20 | 10 | 0.8570 | 0.7289 | 0.5605 | **0.3685** | 0.8262 | 0.6884 | 0.4825 | 0.4734 | 0.8570 | 0.8531 | 0.4723 | 0.8531 | 0.3076 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| mixed-30-50-20 | arc_ref | slm | +0.2575 | 0.0140 | [+0.2475, +0.2675] | worse | worse |
| mixed-30-50-20 | arc_ref | xgboost | +0.3405 | 0.0143 | [+0.3303, +0.3508] | worse | worse |
| mixed-30-50-20 | arc_ref | mlp | +0.0911 | 0.0310 | [+0.0689, +0.1133] | worse | worse |
| mixed-30-50-20 | arc_ref | cacheus | +0.3405 | 0.0143 | [+0.3303, +0.3508] | worse | worse |
| mixed-40-30-30 | arc_ref | slm | +0.3868 | 0.0416 | [+0.3571, +0.4165] | worse | worse |
| mixed-40-30-30 | arc_ref | xgboost | +0.3901 | 0.0407 | [+0.3610, +0.4193] | worse | worse |
| mixed-40-30-30 | arc_ref | mlp | +0.1029 | 0.0518 | [+0.0658, +0.1400] | worse | worse |
| mixed-40-30-30 | arc_ref | cacheus | +0.3901 | 0.0407 | [+0.3610, +0.4193] | worse | worse |
| mixed-50-30-20 | arc_ref | slm | +0.4885 | 0.0101 | [+0.4813, +0.4957] | worse | worse |
| mixed-50-30-20 | arc_ref | xgboost | +0.4846 | 0.0069 | [+0.4797, +0.4896] | worse | worse |
| mixed-50-30-20 | arc_ref | mlp | +0.1039 | 0.0256 | [+0.0856, +0.1222] | worse | worse |
| mixed-50-30-20 | arc_ref | cacheus | +0.4846 | 0.0069 | [+0.4797, +0.4896] | worse | worse |

### phase (split: ood-literature)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| phase-1000 | 10 | 0.5182 | 0.9135 | 0.5213 | **0.5020** | 0.5234 | 0.5947 | 0.9721 | 0.9723 | 0.5182 | 0.8922 | 0.9721 | 0.8922 | 0.4381 |
| phase-3000 | 10 | 0.5083 | 0.9332 | 0.5122 | **0.4713** | 0.5130 | 0.5844 | 0.9720 | 0.9722 | 0.5083 | 0.8774 | 0.9721 | 0.8774 | 0.4253 |
| phase-6000 | 10 | 0.5047 | 0.9329 | 0.5091 | **0.4549** | 0.5095 | 0.5803 | 0.9719 | 0.9722 | 0.5047 | 0.8704 | 0.9721 | 0.8704 | 0.4192 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| phase-1000 | arc_ref | slm | +0.0162 | 0.0025 | [+0.0144, +0.0179] | worse | worse |
| phase-1000 | arc_ref | xgboost | +0.3902 | 0.0057 | [+0.3861, +0.3943] | worse | worse |
| phase-1000 | arc_ref | mlp | +0.4701 | 0.0021 | [+0.4686, +0.4716] | worse | worse |
| phase-1000 | arc_ref | cacheus | +0.3902 | 0.0057 | [+0.3862, +0.3943] | worse | worse |
| phase-3000 | arc_ref | slm | +0.0370 | 0.0024 | [+0.0352, +0.0387] | worse | worse |
| phase-3000 | arc_ref | xgboost | +0.4061 | 0.0051 | [+0.4025, +0.4097] | worse | worse |
| phase-3000 | arc_ref | mlp | +0.5008 | 0.0043 | [+0.4977, +0.5039] | worse | worse |
| phase-3000 | arc_ref | cacheus | +0.4061 | 0.0051 | [+0.4025, +0.4097] | worse | worse |
| phase-6000 | arc_ref | slm | +0.0497 | 0.0013 | [+0.0488, +0.0507] | worse | worse |
| phase-6000 | arc_ref | xgboost | +0.4155 | 0.0069 | [+0.4105, +0.4204] | worse | worse |
| phase-6000 | arc_ref | mlp | +0.5172 | 0.0025 | [+0.5154, +0.5190] | worse | worse |
| phase-6000 | arc_ref | cacheus | +0.4155 | 0.0069 | [+0.4105, +0.4204] | worse | worse |

### scan (split: ood-literature)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| scan-128 | 10 | 0.2680 | **0.1960** | 0.2680 | 0.1960 | 0.2680 | 0.3119 | 0.1975 | 0.1960 | 0.2680 | 0.1966 | 0.2339 | 0.1966 | 0.1960 |
| scan-32 | 10 | 0.1224 | **0.0627** | 0.0984 | 0.0627 | 0.1287 | 0.1446 | 0.0645 | 0.0627 | 0.1224 | 0.0640 | 0.1126 | 0.0640 | 0.0627 |
| scan-64 | 10 | 0.1907 | **0.1107** | 0.1907 | 0.1107 | 0.1907 | 0.2171 | 0.1123 | 0.1107 | 0.1907 | 0.1113 | 0.1568 | 0.1113 | 0.1107 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| scan-128 | lfu | slm | +0.0720 | 0.0000 | [+0.0720, +0.0720] | worse | worse |
| scan-128 | lfu | xgboost | +0.0006 | 0.0002 | [+0.0004, +0.0007] | worse | worse |
| scan-128 | lfu | mlp | +0.0379 | 0.0083 | [+0.0320, +0.0439] | worse | worse |
| scan-128 | lfu | cacheus | +0.0006 | 0.0002 | [+0.0004, +0.0007] | worse | worse |
| scan-32 | lfu | slm | +0.0597 | 0.0013 | [+0.0588, +0.0606] | worse | worse |
| scan-32 | lfu | xgboost | +0.0014 | 0.0012 | [+0.0005, +0.0022] | worse | – |
| scan-32 | lfu | mlp | +0.0500 | 0.0174 | [+0.0375, +0.0624] | worse | worse |
| scan-32 | lfu | cacheus | +0.0013 | 0.0011 | [+0.0005, +0.0021] | worse | – |
| scan-64 | lfu | slm | +0.0800 | 0.0000 | [+0.0800, +0.0800] | worse | worse |
| scan-64 | lfu | xgboost | +0.0006 | 0.0003 | [+0.0004, +0.0008] | worse | worse |
| scan-64 | lfu | mlp | +0.0461 | 0.0118 | [+0.0376, +0.0545] | worse | worse |
| scan-64 | lfu | cacheus | +0.0006 | 0.0003 | [+0.0004, +0.0008] | worse | worse |

### zipf (split: ood-literature)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| zipf-0.7 | 10 | 0.6831 | **0.5989** | 0.6905 | 0.6158 | 0.6952 | 0.7192 | 0.6857 | 0.6849 | 0.6831 | 0.8446 | 0.6867 | 0.8447 | 0.4084 |
| zipf-1.0 | 10 | 0.4250 | **0.3490** | 0.4352 | 0.3675 | 0.4400 | 0.4842 | 0.4415 | 0.4244 | 0.4250 | 0.7697 | 0.4250 | 0.7699 | 0.2451 |
| zipf-1.3 | 10 | 0.1913 | **0.1520** | 0.1969 | 0.1633 | 0.2013 | 0.2380 | 0.2322 | 0.1978 | 0.1913 | 0.5793 | 0.2905 | 0.5793 | 0.1084 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| zipf-0.7 | lfu | slm | +0.0841 | 0.0084 | [+0.0781, +0.0901] | worse | worse |
| zipf-0.7 | lfu | xgboost | +0.2457 | 0.0075 | [+0.2404, +0.2510] | worse | worse |
| zipf-0.7 | lfu | mlp | +0.0878 | 0.0208 | [+0.0729, +0.1027] | worse | worse |
| zipf-0.7 | lfu | cacheus | +0.2458 | 0.0074 | [+0.2405, +0.2510] | worse | worse |
| zipf-1.0 | lfu | slm | +0.0759 | 0.0063 | [+0.0714, +0.0805] | worse | worse |
| zipf-1.0 | lfu | xgboost | +0.4207 | 0.0055 | [+0.4168, +0.4246] | worse | worse |
| zipf-1.0 | lfu | mlp | +0.0760 | 0.0211 | [+0.0609, +0.0911] | worse | worse |
| zipf-1.0 | lfu | cacheus | +0.4208 | 0.0058 | [+0.4167, +0.4250] | worse | worse |
| zipf-1.3 | lfu | slm | +0.0394 | 0.0036 | [+0.0368, +0.0419] | worse | worse |
| zipf-1.3 | lfu | xgboost | +0.4273 | 0.0079 | [+0.4217, +0.4329] | worse | worse |
| zipf-1.3 | lfu | mlp | +0.1386 | 0.0694 | [+0.0889, +0.1882] | worse | worse |
| zipf-1.3 | lfu | cacheus | +0.4273 | 0.0079 | [+0.4217, +0.4329] | worse | worse |

## Set `pagesim`: 80 traces, 8 points, 32 comparisons

### pagesim (split: id-heldout-scenario)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| gpu_contention | 10 | 0.7278 | 0.7278 | 0.7278 | 0.7278 | 0.7278 | 0.7275 | **0.6694** | 0.6694 | 0.7278 | 0.6798 | 0.6696 | 0.6797 | 0.6404 |
| hot_swap | 10 | 0.7776 | 0.7776 | 0.7369 | 0.7776 | 0.7776 | 0.7110 | **0.6745** | 0.6745 | 0.7776 | 0.6462 | 0.6745 | 0.6501 | 0.5540 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| gpu_contention | first_candidate | slm | +0.0583 | 0.0039 | [+0.0555, +0.0611] | worse | worse |
| gpu_contention | first_candidate | xgboost | +0.0103 | 0.0049 | [+0.0068, +0.0138] | worse | worse |
| gpu_contention | first_candidate | mlp | +0.0001 | 0.0003 | [-0.0001, +0.0003] | no difference shown | – |
| gpu_contention | first_candidate | cacheus | +0.0102 | 0.0046 | [+0.0069, +0.0135] | worse | worse |
| hot_swap | first_candidate | slm | +0.1031 | 0.0349 | [+0.0781, +0.1281] | worse | worse |
| hot_swap | first_candidate | xgboost | -0.0283 | 0.0217 | [-0.0438, -0.0128] | better | – |
| hot_swap | first_candidate | mlp | +0.0000 | 0.0000 | [+0.0000, +0.0000] | no difference shown | – |
| hot_swap | first_candidate | cacheus | -0.0244 | 0.0205 | [-0.0391, -0.0097] | better | – |

### pagesim (split: id-new-instance)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| adversarial | 10 | 1.0000 | 1.0000 | 0.4457 | 1.0000 | 1.0000 | 0.3966 | 0.2355 | **0.2353** | 1.0000 | 0.2273 | 0.2353 | 0.2270 | 0.2259 |
| burst_load | 10 | 0.4560 | 0.4512 | 0.4216 | 0.4512 | 0.4636 | **0.4030** | 0.5019 | 0.5019 | 0.4560 | 0.3317 | 0.3312 | 0.3330 | 0.3292 |
| mixed_priority | 10 | 0.8646 | 0.8646 | 0.7866 | 0.8646 | 0.8646 | 0.6976 | **0.5608** | 0.5608 | 0.8646 | 0.5669 | 0.5587 | 0.5601 | 0.4382 |
| multi_model | 10 | 0.7701 | 0.7701 | 0.7694 | 0.7701 | 0.7701 | 0.7617 | **0.6945** | 0.6945 | 0.7701 | 0.6962 | 0.6940 | 0.6950 | 0.6215 |
| multimodel_skew | 10 | 0.6381 | **0.4813** | 0.5556 | 0.4813 | 0.6694 | 0.6282 | 0.4913 | 0.4813 | 0.6381 | 0.6723 | 0.9846 | 0.6690 | 0.4813 |
| single_inference | 10 | 0.7997 | 0.7997 | 0.6542 | 0.7997 | 0.7997 | 0.5999 | **0.4372** | 0.4372 | 0.7997 | 0.4378 | 0.4372 | 0.4427 | 0.4314 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| adversarial | load_mru | slm | +0.7647 | 0.0968 | [+0.6955, +0.8339] | worse | worse |
| adversarial | load_mru | xgboost | -0.0080 | 0.0030 | [-0.0102, -0.0058] | better | better |
| adversarial | load_mru | mlp | +0.0000 | 0.0000 | [+0.0000, +0.0000] | no difference shown | – |
| adversarial | load_mru | cacheus | -0.0083 | 0.0032 | [-0.0106, -0.0060] | better | better |
| burst_load | random | slm | +0.0530 | 0.0590 | [+0.0108, +0.0952] | worse | – |
| burst_load | random | xgboost | -0.0712 | 0.0488 | [-0.1061, -0.0363] | better | better |
| burst_load | random | mlp | -0.0717 | 0.0495 | [-0.1071, -0.0363] | better | better |
| burst_load | random | cacheus | -0.0700 | 0.0479 | [-0.1042, -0.0358] | better | better |
| mixed_priority | first_candidate | slm | +0.3038 | 0.0289 | [+0.2831, +0.3244] | worse | worse |
| mixed_priority | first_candidate | xgboost | +0.0060 | 0.0313 | [-0.0164, +0.0284] | no difference shown | – |
| mixed_priority | first_candidate | mlp | -0.0022 | 0.0008 | [-0.0027, -0.0016] | better | better |
| mixed_priority | first_candidate | cacheus | -0.0008 | 0.0321 | [-0.0237, +0.0222] | no difference shown | – |
| multi_model | first_candidate | slm | +0.0757 | 0.0267 | [+0.0566, +0.0947] | worse | worse |
| multi_model | first_candidate | xgboost | +0.0018 | 0.0063 | [-0.0027, +0.0063] | no difference shown | – |
| multi_model | first_candidate | mlp | -0.0005 | 0.0008 | [-0.0010, +0.0001] | no difference shown | – |
| multi_model | first_candidate | cacheus | +0.0005 | 0.0060 | [-0.0038, +0.0048] | no difference shown | – |
| multimodel_skew | lfu | slm | +0.1569 | 0.1178 | [+0.0726, +0.2411] | worse | – |
| multimodel_skew | lfu | xgboost | +0.1910 | 0.0838 | [+0.1310, +0.2510] | worse | worse |
| multimodel_skew | lfu | mlp | +0.5033 | 0.0626 | [+0.4586, +0.5481] | worse | worse |
| multimodel_skew | lfu | cacheus | +0.1877 | 0.1121 | [+0.1075, +0.2680] | worse | worse |
| single_inference | first_candidate | slm | +0.3626 | 0.1713 | [+0.2400, +0.4851] | worse | worse |
| single_inference | first_candidate | xgboost | +0.0006 | 0.0082 | [-0.0053, +0.0065] | no difference shown | – |
| single_inference | first_candidate | mlp | +0.0000 | 0.0000 | [+0.0000, +0.0000] | no difference shown | – |
| single_inference | first_candidate | cacheus | +0.0055 | 0.0051 | [+0.0018, +0.0091] | worse | – |

## Set `train`: 8 traces, 8 points, 0 comparisons

### pagesim (split: train-exact)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| adversarial | 1 | 1.0000 | 1.0000 | 0.0584 | 1.0000 | 1.0000 | **0.0418** | 0.0432 | 0.0430 | 1.0000 | 0.0286 | 0.0430 | 0.0284 | 0.0284 |
| burst_load | 1 | 0.5406 | 0.5406 | 0.4631 | 0.5406 | 0.5627 | **0.4114** | 0.6697 | 0.6697 | 0.5406 | 0.3266 | 0.3229 | 0.3229 | 0.3192 |
| gpu_contention | 1 | 0.7277 | 0.7277 | 0.7277 | 0.7277 | 0.7277 | 0.7270 | **0.6690** | 0.6690 | 0.7277 | 0.6760 | 0.6690 | 0.6760 | 0.6396 |
| hot_swap | 1 | 0.7594 | 0.7594 | 0.7594 | 0.7594 | 0.7594 | 0.7470 | **0.6930** | 0.6930 | 0.7594 | 0.6722 | 0.6930 | 0.6738 | 0.6245 |
| mixed_priority | 1 | 0.8647 | 0.8647 | 0.7617 | 0.8647 | 0.8647 | 0.7030 | **0.5629** | 0.5629 | 0.8647 | 0.5102 | 0.5605 | 0.5018 | 0.4431 |
| multi_model | 1 | 0.8210 | 0.8210 | 0.8156 | 0.8210 | 0.8210 | 0.7937 | **0.6980** | 0.6980 | 0.8210 | 0.6951 | 0.6961 | 0.6912 | 0.5839 |
| multimodel_skew | 1 | 0.7500 | **0.5062** | 0.5977 | 0.5062 | 0.7500 | 0.6771 | 0.5164 | 0.5062 | 0.7500 | 0.6266 | 0.9857 | 0.5932 | 0.5062 |
| single_inference | 1 | 0.7905 | 0.7905 | 0.7905 | 0.7905 | 0.7905 | 0.7477 | **0.5572** | 0.5572 | 0.7905 | 0.5568 | 0.5572 | 0.5584 | 0.5535 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| adversarial | random | slm | +0.9582 | – | – | n = 1 | – |
| adversarial | random | xgboost | -0.0132 | – | – | n = 1 | – |
| adversarial | random | mlp | +0.0012 | – | – | n = 1 | – |
| adversarial | random | cacheus | -0.0134 | – | – | n = 1 | – |
| burst_load | random | slm | +0.1292 | – | – | n = 1 | – |
| burst_load | random | xgboost | -0.0849 | – | – | n = 1 | – |
| burst_load | random | mlp | -0.0886 | – | – | n = 1 | – |
| burst_load | random | cacheus | -0.0886 | – | – | n = 1 | – |
| gpu_contention | first_candidate | slm | +0.0587 | – | – | n = 1 | – |
| gpu_contention | first_candidate | xgboost | +0.0070 | – | – | n = 1 | – |
| gpu_contention | first_candidate | mlp | +0.0000 | – | – | n = 1 | – |
| gpu_contention | first_candidate | cacheus | +0.0070 | – | – | n = 1 | – |
| hot_swap | first_candidate | slm | +0.0664 | – | – | n = 1 | – |
| hot_swap | first_candidate | xgboost | -0.0208 | – | – | n = 1 | – |
| hot_swap | first_candidate | mlp | +0.0000 | – | – | n = 1 | – |
| hot_swap | first_candidate | cacheus | -0.0192 | – | – | n = 1 | – |
| mixed_priority | first_candidate | slm | +0.3018 | – | – | n = 1 | – |
| mixed_priority | first_candidate | xgboost | -0.0527 | – | – | n = 1 | – |
| mixed_priority | first_candidate | mlp | -0.0024 | – | – | n = 1 | – |
| mixed_priority | first_candidate | cacheus | -0.0611 | – | – | n = 1 | – |
| multi_model | first_candidate | slm | +0.1229 | – | – | n = 1 | – |
| multi_model | first_candidate | xgboost | -0.0029 | – | – | n = 1 | – |
| multi_model | first_candidate | mlp | -0.0020 | – | – | n = 1 | – |
| multi_model | first_candidate | cacheus | -0.0068 | – | – | n = 1 | – |
| multimodel_skew | lfu | slm | +0.2438 | – | – | n = 1 | – |
| multimodel_skew | lfu | xgboost | +0.1203 | – | – | n = 1 | – |
| multimodel_skew | lfu | mlp | +0.4794 | – | – | n = 1 | – |
| multimodel_skew | lfu | cacheus | +0.0870 | – | – | n = 1 | – |
| single_inference | first_candidate | slm | +0.2333 | – | – | n = 1 | – |
| single_inference | first_candidate | xgboost | -0.0004 | – | – | n = 1 | – |
| single_inference | first_candidate | mlp | +0.0000 | – | – | n = 1 | – |
| single_inference | first_candidate | cacheus | +0.0012 | – | – | n = 1 | – |

## Headline: pooled over each split

| set | split | traces | mean best-simple fault rate | policy | mean diff vs best simple | 95 % CI |
|---|---|---|---|---|---|---|
| families | ood-literature | 150 | 0.3696 | belady | -0.0577 | [-0.0667, -0.0487] |
| families | ood-literature | 150 | 0.3696 | cacheus | +0.2585 | [+0.2298, +0.2872] |
| families | ood-literature | 150 | 0.3696 | mlp | +0.1555 | [+0.1271, +0.1839] |
| families | ood-literature | 150 | 0.3696 | slm | +0.2269 | [+0.1874, +0.2664] |
| families | ood-literature | 150 | 0.3696 | xgboost | +0.2586 | [+0.2298, +0.2873] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | belady | -0.0748 | [-0.1025, -0.0471] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | cacheus | -0.0071 | [-0.0178, +0.0036] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | mlp | +0.0001 | [-0.0000, +0.0002] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | slm | +0.0807 | [+0.0651, +0.0963] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | xgboost | -0.0090 | [-0.0207, +0.0027] |
| pagesim | id-new-instance | 60 | 0.4687 | belady | -0.0474 | [-0.0608, -0.0341] |
| pagesim | id-new-instance | 60 | 0.4687 | cacheus | +0.0191 | [-0.0052, +0.0435] |
| pagesim | id-new-instance | 60 | 0.4687 | mlp | +0.0715 | [+0.0201, +0.1229] |
| pagesim | id-new-instance | 60 | 0.4687 | slm | +0.2861 | [+0.2186, +0.3536] |
| pagesim | id-new-instance | 60 | 0.4687 | xgboost | +0.0200 | [-0.0034, +0.0435] |
| train | train-exact | 8 | 0.5175 | belady | -0.0551 | [-0.0967, -0.0136] |
| train | train-exact | 8 | 0.5175 | cacheus | -0.0117 | [-0.0549, +0.0315] |
| train | train-exact | 8 | 0.5175 | mlp | +0.0485 | [-0.0994, +0.1963] |
| train | train-exact | 8 | 0.5175 | slm | +0.2643 | [+0.0187, +0.5099] |
| train | train-exact | 8 | 0.5175 | xgboost | -0.0060 | [-0.0558, +0.0438] |

## Tally (95 % CI verdicts)

| set | policy | better | no difference shown | worse | n = 1 |
|---|---|---|---|---|---|
| families | cacheus | 0 | 0 | 15 | 0 |
| families | mlp | 0 | 0 | 15 | 0 |
| families | slm | 0 | 0 | 15 | 0 |
| families | xgboost | 0 | 0 | 15 | 0 |
| pagesim | cacheus | 3 | 2 | 3 | 0 |
| pagesim | mlp | 2 | 5 | 1 | 0 |
| pagesim | slm | 0 | 0 | 8 | 0 |
| pagesim | xgboost | 3 | 3 | 2 | 0 |
| train | cacheus | 0 | 0 | 0 | 8 |
| train | mlp | 0 | 0 | 0 | 8 |
| train | slm | 0 | 0 | 0 | 8 |
| train | xgboost | 0 | 0 | 0 | 8 |
