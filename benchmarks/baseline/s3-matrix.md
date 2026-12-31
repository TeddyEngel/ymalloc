# Benchmark matrix 2026-12-31

- Date: 2026-12-31
- Machine: Apple M5 Ultra (30 cores, 96 GB RAM)
- OS: macOS 27.0.1
- Load average at start: { 5.35 4.29 4.27 }
- Repetitions: 11

## Speedups against the system allocator (rows 1-11, median ns per op)

```
key                              allocator  system_ns      allocator_ns   speedup  flag
1|alloc|1024|1                   ymalloc    18.79          10.31          1.823        
1|alloc|128|1                    ymalloc    5.01           6.02           0.832    LOSS
1|alloc|16|1                     ymalloc    3.59           1.82           1.973        
1|alloc|16384|1                  ymalloc    18.38          10.91          1.685        
1|alloc|2048|1                   ymalloc    19.38          11.71          1.655        
1|alloc|256|1                    ymalloc    7.39           9.04           0.817    LOSS
1|alloc|32|1                     ymalloc    3.59           1.80           1.994        
1|alloc|32768|1                  ymalloc    27.26          11.88          2.295        
1|alloc|4096|1                   ymalloc    28.02          9.15           3.062        
1|alloc|48|1                     ymalloc    3.58           1.89           1.894        
1|alloc|512|1                    ymalloc    12.10          9.61           1.259        
1|alloc|64|1                     ymalloc    3.63           2.20           1.650        
1|alloc|8|1                      ymalloc    3.73           1.72           2.169        
1|alloc|8192|1                   ymalloc    14.01          10.84          1.292        
1|alloc|96|1                     ymalloc    3.83           2.49           1.538        
1|alloc_free_cycle|1024|1        ymalloc    16.37          3.37           4.858        
1|alloc_free_cycle|128|1         ymalloc    7.20           3.28           2.195        
1|alloc_free_cycle|16|1          ymalloc    6.04           3.36           1.798        
1|alloc_free_cycle|16384|1       ymalloc    14.87          5.19           2.865        
1|alloc_free_cycle|2048|1        ymalloc    13.32          4.70           2.834        
1|alloc_free_cycle|256|1         ymalloc    6.36           3.22           1.975        
1|alloc_free_cycle|32|1          ymalloc    5.88           3.15           1.867        
1|alloc_free_cycle|32768|1       ymalloc    14.87          5.31           2.800        
1|alloc_free_cycle|4096|1        ymalloc    13.06          4.44           2.941        
1|alloc_free_cycle|48|1          ymalloc    6.27           3.20           1.959        
1|alloc_free_cycle|512|1         ymalloc    14.78          3.44           4.297        
1|alloc_free_cycle|64|1          ymalloc    6.23           3.19           1.953        
1|alloc_free_cycle|8|1           ymalloc    5.69           3.27           1.740        
1|alloc_free_cycle|8192|1        ymalloc    14.76          4.81           3.069        
1|alloc_free_cycle|96|1          ymalloc    6.91           3.25           2.126        
1|free|1024|1                    ymalloc    17.02          5.19           3.279        
1|free|128|1                     ymalloc    6.18           1.84           3.359        
1|free|16|1                      ymalloc    4.27           1.72           2.483        
1|free|16384|1                   ymalloc    22.54          5.12           4.402        
1|free|2048|1                    ymalloc    15.64          5.45           2.870        
1|free|256|1                     ymalloc    5.85           4.21           1.390        
1|free|32|1                      ymalloc    4.93           1.44           3.424        
1|free|32768|1                   ymalloc    23.42          5.07           4.619        
1|free|4096|1                    ymalloc    17.61          5.00           3.522        
1|free|48|1                      ymalloc    4.86           1.83           2.656        
1|free|512|1                     ymalloc    9.44           4.89           1.930        
1|free|64|1                      ymalloc    5.25           1.48           3.547        
1|free|8|1                       ymalloc    4.57           1.64           2.787        
1|free|8192|1                    ymalloc    22.57          4.88           4.625        
1|free|96|1                      ymalloc    5.68           1.81           3.138        
10|glibc-simple|0|1              ymalloc    1310000000.00  1130000000.00  1.159        
10|glibc-thread|0|10             ymalloc    1136545825.00  341271084.00   3.330        
10|mstress|0|10                  ymalloc    230000000.00   210000000.00   1.095        
10|rptest|0|10                   ymalloc    728333180.00   282080882.00   2.582        
10|xmalloc-test|0|10             ymalloc    437000000.00   421000000.00   1.038        
11|replay_bimodal|0|4            ymalloc    25.17          3.35           7.513        
11|replay_producer_consumer|0|8  ymalloc    25.59          15.49          1.652        
11|replay_uniform|0|4            ymalloc    30.69          3.59           8.549        
11|replay_webserver|0|8          ymalloc    49.01          37.53          1.306        
2|fixed_alloc_free|1024|1        ym_cache   17.36          6.00           2.893        
2|fixed_alloc_free|1024|1        ymalloc    17.36          7.74           2.243        
2|fixed_alloc_free|128|1         ym_cache   5.88           2.53           2.324        
2|fixed_alloc_free|128|1         ymalloc    5.88           3.60           1.633        
2|fixed_alloc_free|16|1          ym_cache   4.20           1.42           2.958        
2|fixed_alloc_free|16|1          ymalloc    4.20           1.56           2.692        
2|fixed_alloc_free|256|1         ym_cache   6.91           5.51           1.254        
2|fixed_alloc_free|256|1         ymalloc    6.91           6.80           1.016        
2|fixed_alloc_free|32|1          ym_cache   4.30           1.47           2.925        
2|fixed_alloc_free|32|1          ymalloc    4.30           1.60           2.687        
2|fixed_alloc_free|512|1         ym_cache   10.94          5.79           1.889        
2|fixed_alloc_free|512|1         ymalloc    10.94          7.35           1.488        
2|fixed_alloc_free|64|1          ym_cache   4.49           1.74           2.580        
2|fixed_alloc_free|64|1          ymalloc    4.49           1.85           2.427        
3|random_lifo|0|1                ymalloc    16.06          5.46           2.941        
3|random_shuffled|0|1            ymalloc    34.60          6.21           5.572        
4|thread_scaling|0|1             ymalloc    19.44          7.45           2.609        
4|thread_scaling|0|10            ymalloc    8.11           1.71           4.743        
4|thread_scaling|0|16            ymalloc    6.54           1.22           5.361        
4|thread_scaling|0|2             ymalloc    30.66          5.56           5.514        
4|thread_scaling|0|30            ymalloc    5.29           0.72           7.347        
4|thread_scaling|0|4             ymalloc    13.20          3.44           3.837        
4|thread_scaling|0|8             ymalloc    9.72           2.16           4.500        
5|producer_consumer|0|16         ymalloc    37.23          30.58          1.217        
5|producer_consumer|0|2          ymalloc    128.28         92.24          1.391        
5|producer_consumer|0|8          ymalloc    53.35          42.89          1.244        
6|larson|0|16                    ymalloc    25.16          4.67           5.388        
6|larson|0|30                    ymalloc    16.87          3.04           5.549        
6|larson|0|4                     ymalloc    48.97          7.13           6.868        
7|cache_scratch|0|16             ymalloc    66.04          32.50          2.032        
7|cache_scratch|0|2              ymalloc    281.88         150.84         1.869        
7|cache_scratch|0|8              ymalloc    120.57         38.49          3.133        
7|cache_thrash|0|16              ymalloc    33501.88       14762.76       2.269        
7|cache_thrash|0|2               ymalloc    223243.12      113406.88      1.969        
7|cache_thrash|0|8               ymalloc    61475.00       29669.69       2.072        
8|realloc_string|0|1             ymalloc    58.59          16.10          3.639        
8|realloc_vector|0|1             ymalloc    12.21          2.42           5.045        
9|large|1048576|1                ymalloc    70.42          23.75          2.965        
9|large|16777216|1               ymalloc    42.91          25.41          1.689        
9|large|268435456|1              ymalloc    123.75         25.41          4.870        
9|large|4194304|1                ymalloc    42.09          24.17          1.741        
9|large|67108864|1               ymalloc    50.00          25.00          2.000        
compare.py: 2 loss(es) against system
```

## Row 12: peak and steady RSS

In the row-12 CSV lines the median column holds the peak rss in kB and the p95 column the steady rss in kB (see the comment at the top of run_matrix.sh).

| benchmark | peak system (kB) | steady system (kB) | peak ymalloc (kB) | steady ymalloc (kB) | peak ratio | steady ratio |
|---|---:|---:|---:|---:|---:|---:|
| thread_scaling | 8096 | 7552 | 11488 | 10944 | 1.419 | 1.449 |
| producer_consumer | 57760 | 57488 | 12704 | 12416 | 0.220 | 0.216 |
| larson | 55840 | 55312 | 59184 | 58624 | 1.060 | 1.060 |
| cache_thrash | 2496 | 2224 | 3232 | 2944 | 1.295 | 1.324 |
| cache_scratch | 2512 | 2208 | 3456 | 2992 | 1.376 | 1.355 |
| realloc_string | 2928 | 2928 | 2768 | 2768 | 0.945 | 0.945 |
| realloc_vector | 3168 | 3168 | 3024 | 3024 | 0.955 | 0.955 |
| large | 2416 | 2416 | 2416 | 2416 | 1.000 | 1.000 |
| replay_uniform | 18208 | 18128 | 20544 | 20464 | 1.128 | 1.129 |
| replay_bimodal | 19056 | 18960 | 37056 | 36976 | 1.945 | 1.950 |
| replay_webserver | 25648 | 25408 | 59984 | 59616 | 2.339 | 2.346 |
| replay_producer_consumer | 20480 | 20320 | 22704 | 22560 | 1.109 | 1.110 |
