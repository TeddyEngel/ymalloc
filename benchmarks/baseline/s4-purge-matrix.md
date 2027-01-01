# Benchmark matrix 2027-01-01

- Date: 2027-01-01
- Machine: Apple M5 Ultra (30 cores, 96 GB RAM)
- OS: macOS 27.0.1
- Load average at start: { 7.26 5.70 5.13 }
- Repetitions: 11

## Speedups against the system allocator (rows 1-11, median ns per op)

```
key                              allocator  system_ns      allocator_ns   speedup  flag
1|alloc|1024|1                   ymalloc    16.78          9.51           1.764        
1|alloc|128|1                    ymalloc    4.07           4.77           0.853    LOSS
1|alloc|16|1                     ymalloc    3.46           1.70           2.035        
1|alloc|16384|1                  ymalloc    18.85          10.72          1.758        
1|alloc|2048|1                   ymalloc    16.99          9.25           1.837        
1|alloc|256|1                    ymalloc    5.67           6.87           0.825    LOSS
1|alloc|32|1                     ymalloc    3.33           1.71           1.947        
1|alloc|32768|1                  ymalloc    27.38          11.52          2.377        
1|alloc|4096|1                   ymalloc    25.85          8.49           3.045        
1|alloc|48|1                     ymalloc    3.19           1.81           1.762        
1|alloc|512|1                    ymalloc    10.31          8.26           1.248        
1|alloc|64|1                     ymalloc    3.42           2.04           1.676        
1|alloc|8|1                      ymalloc    4.25           1.98           2.146        
1|alloc|8192|1                   ymalloc    12.32          9.17           1.344        
1|alloc|96|1                     ymalloc    3.51           2.33           1.506        
1|alloc_free_cycle|1024|1        ymalloc    15.43          3.16           4.883        
1|alloc_free_cycle|128|1         ymalloc    6.95           3.07           2.264        
1|alloc_free_cycle|16|1          ymalloc    5.65           3.04           1.859        
1|alloc_free_cycle|16384|1       ymalloc    14.11          5.17           2.729        
1|alloc_free_cycle|2048|1        ymalloc    12.27          4.35           2.821        
1|alloc_free_cycle|256|1         ymalloc    6.11           3.08           1.984        
1|alloc_free_cycle|32|1          ymalloc    5.72           3.04           1.882        
1|alloc_free_cycle|32768|1       ymalloc    14.55          5.42           2.685        
1|alloc_free_cycle|4096|1        ymalloc    12.25          4.45           2.753        
1|alloc_free_cycle|48|1          ymalloc    5.86           3.05           1.921        
1|alloc_free_cycle|512|1         ymalloc    13.92          3.06           4.549        
1|alloc_free_cycle|64|1          ymalloc    6.19           3.05           2.030        
1|alloc_free_cycle|8|1           ymalloc    6.09           3.42           1.781        
1|alloc_free_cycle|8192|1        ymalloc    13.47          4.63           2.909        
1|alloc_free_cycle|96|1          ymalloc    6.62           3.05           2.170        
1|free|1024|1                    ymalloc    16.02          4.33           3.700        
1|free|128|1                     ymalloc    5.89           1.73           3.405        
1|free|16|1                      ymalloc    4.36           1.33           3.278        
1|free|16384|1                   ymalloc    20.80          5.03           4.135        
1|free|2048|1                    ymalloc    14.81          4.66           3.178        
1|free|256|1                     ymalloc    5.72           3.53           1.620        
1|free|32|1                      ymalloc    4.63           1.35           3.430        
1|free|32768|1                   ymalloc    23.95          5.21           4.597        
1|free|4096|1                    ymalloc    16.09          4.51           3.568        
1|free|48|1                      ymalloc    4.46           1.39           3.209        
1|free|512|1                     ymalloc    8.88           3.94           2.254        
1|free|64|1                      ymalloc    4.96           1.42           3.493        
1|free|8|1                       ymalloc    5.04           1.52           3.316        
1|free|8192|1                    ymalloc    20.84          4.49           4.641        
1|free|96|1                      ymalloc    5.42           1.56           3.474        
10|glibc-simple|0|1              ymalloc    1300000000.00  1070000000.00  1.215        
10|glibc-thread|0|10             ymalloc    1159970153.00  339298760.00   3.419        
10|mstress|0|10                  ymalloc    220000000.00   200000000.00   1.100        
10|rptest|0|10                   ymalloc    604541558.00   173606244.00   3.482        
10|xmalloc-test|0|10             ymalloc    410000000.00   427000000.00   0.960    LOSS
11|replay_bimodal|0|4            ymalloc    21.14          2.19           9.653        
11|replay_producer_consumer|0|8  ymalloc    18.03          14.75          1.222        
11|replay_uniform|0|4            ymalloc    35.29          2.85           12.382       
11|replay_webserver|0|8          ymalloc    33.44          29.80          1.122        
2|fixed_alloc_free|1024|1        ym_cache   15.33          5.34           2.871        
2|fixed_alloc_free|1024|1        ymalloc    15.33          7.04           2.178        
2|fixed_alloc_free|128|1         ym_cache   5.34           3.02           1.768        
2|fixed_alloc_free|128|1         ymalloc    5.34           3.77           1.416        
2|fixed_alloc_free|16|1          ym_cache   4.06           1.48           2.743        
2|fixed_alloc_free|16|1          ymalloc    4.06           1.56           2.603        
2|fixed_alloc_free|256|1         ym_cache   5.80           4.66           1.245        
2|fixed_alloc_free|256|1         ymalloc    5.80           5.32           1.090        
2|fixed_alloc_free|32|1          ym_cache   4.09           1.49           2.745        
2|fixed_alloc_free|32|1          ymalloc    4.09           1.63           2.509        
2|fixed_alloc_free|512|1         ym_cache   10.35          4.75           2.179        
2|fixed_alloc_free|512|1         ymalloc    10.35          6.41           1.615        
2|fixed_alloc_free|64|1          ym_cache   4.69           1.91           2.455        
2|fixed_alloc_free|64|1          ymalloc    4.69           1.84           2.549        
3|random_lifo|0|1                ymalloc    14.14          4.96           2.851        
3|random_shuffled|0|1            ymalloc    30.44          5.69           5.350        
4|thread_scaling|0|1             ymalloc    18.44          7.04           2.619        
4|thread_scaling|0|10            ymalloc    7.42           1.68           4.417        
4|thread_scaling|0|16            ymalloc    5.94           1.17           5.077        
4|thread_scaling|0|2             ymalloc    31.25          5.43           5.755        
4|thread_scaling|0|30            ymalloc    5.06           0.68           7.441        
4|thread_scaling|0|4             ymalloc    13.11          3.33           3.937        
4|thread_scaling|0|8             ymalloc    8.85           2.10           4.214        
5|producer_consumer|0|16         ymalloc    30.75          26.32          1.168        
5|producer_consumer|0|2          ymalloc    105.87         92.34          1.147        
5|producer_consumer|0|8          ymalloc    57.83          46.29          1.249        
6|larson|0|16                    ymalloc    21.52          4.16           5.173        
6|larson|0|30                    ymalloc    14.35          2.89           4.965        
6|larson|0|4                     ymalloc    41.46          6.73           6.160        
7|cache_scratch|0|16             ymalloc    449.30         30.81          14.583       
7|cache_scratch|0|2              ymalloc    268.95         133.75         2.011        
7|cache_scratch|0|8              ymalloc    322.55         36.41          8.859        
7|cache_thrash|0|16              ymalloc    31303.57       14762.63       2.120        
7|cache_thrash|0|2               ymalloc    222729.38      112023.12      1.988        
7|cache_thrash|0|8               ymalloc    60759.74       29521.56       2.058        
8|realloc_string|0|1             ymalloc    57.35          15.01          3.821        
8|realloc_vector|0|1             ymalloc    11.12          2.36           4.712        
9|large|1048576|1                ymalloc    69.58          16.25          4.282        
9|large|16777216|1               ymalloc    42.50          17.50          2.429        
9|large|268435456|1              ymalloc    97.92          19.17          5.108        
9|large|4194304|1                ymalloc    41.67          16.67          2.500        
9|large|67108864|1               ymalloc    46.67          18.34          2.545        
compare.py: 3 loss(es) against system
```

## Row 12: peak and steady RSS

In the row-12 CSV lines the median column holds the peak rss in kB and the p95 column the steady rss in kB (see the comment at the top of run_matrix.sh).

| benchmark | peak system (kB) | steady system (kB) | peak ymalloc (kB) | steady ymalloc (kB) | peak ratio | steady ratio |
|---|---:|---:|---:|---:|---:|---:|
| thread_scaling | 8000 | 7472 | 11472 | 10944 | 1.434 | 1.465 |
| producer_consumer | 84928 | 84640 | 13440 | 13200 | 0.158 | 0.156 |
| larson | 86944 | 86432 | 59568 | 59056 | 0.685 | 0.683 |
| cache_thrash | 2512 | 2224 | 3264 | 2944 | 1.299 | 1.324 |
| cache_scratch | 2576 | 2224 | 3440 | 2992 | 1.335 | 1.345 |
| realloc_string | 2736 | 2736 | 2768 | 2768 | 1.012 | 1.012 |
| realloc_vector | 3184 | 3184 | 3024 | 3024 | 0.950 | 0.950 |
| large | 2416 | 2416 | 2416 | 2416 | 1.000 | 1.000 |
| replay_uniform | 139616 | 139536 | 145280 | 145200 | 1.041 | 1.041 |
| replay_bimodal | 140672 | 140592 | 156896 | 156800 | 1.115 | 1.115 |
| replay_webserver | 154560 | 154352 | 167216 | 166752 | 1.082 | 1.080 |
| replay_producer_consumer | 155648 | 151696 | 151632 | 151488 | 0.974 | 0.999 |
