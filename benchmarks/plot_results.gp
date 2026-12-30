# Gnuplot script for slab allocator benchmarks
# Usage: gnuplot -e "datafile='benchmark.csv'; outdir='results'" plot_results.gp

if (!exists("datafile")) datafile = "benchmarks/results/benchmark.csv"
if (!exists("outdir")) outdir = "benchmarks/results"

set datafile separator ","
set terminal svg size 800,500 font "Arial,12"

# Throughput comparison - Allocation (warm cache)
set output outdir."/throughput_alloc_warm.svg"
set title "Allocation Throughput (Warm Cache)"
set xlabel "Object Size (bytes)"
set ylabel "Operations per Second"
set style data histogram
set style histogram clustered gap 1
set style fill solid 0.8 border -1
set boxwidth 0.9
set key outside right top
set xtics rotate by -45
set format y "%.0s%c"
set grid y

plot datafile using 7:xtic(4) every ::1 \
    index 0 \
    title "Throughput" \
    with histogram

# Throughput comparison by allocator - warm cache alloc
set output outdir."/throughput_comparison_warm.svg"
set title "Allocation Throughput: Slab vs malloc (Warm Cache)"

plot "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"warm\" && $1==\"malloc\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "malloc" with histogram, \
     "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"warm\" && $1==\"slab\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "slab" with histogram

# Free throughput comparison - warm cache
set output outdir."/throughput_free_warm.svg"
set title "Free Throughput: Slab vs malloc (Warm Cache)"

plot "<awk -F',' 'NR>1 && $2==\"free\" && $3==\"warm\" && $1==\"malloc\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "malloc" with histogram, \
     "<awk -F',' 'NR>1 && $2==\"free\" && $3==\"warm\" && $1==\"slab\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "slab" with histogram

# Alloc/Free cycle comparison - warm cache
set output outdir."/throughput_cycle_warm.svg"
set title "Alloc/Free Cycle Throughput: Slab vs malloc (Warm Cache)"

plot "<awk -F',' 'NR>1 && $2==\"alloc_free_cycle\" && $3==\"warm\" && $1==\"malloc\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "malloc" with histogram, \
     "<awk -F',' 'NR>1 && $2==\"alloc_free_cycle\" && $3==\"warm\" && $1==\"slab\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "slab" with histogram

# Cold vs Warm cache comparison for slab
set output outdir."/slab_cold_vs_warm.svg"
set title "Slab Allocator: Cold vs Warm Cache (Allocation)"

plot "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"cold\" && $1==\"slab\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "cold" with histogram, \
     "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"warm\" && $1==\"slab\" {print $4,$7}' ".datafile \
        using 2:xtic(1) title "warm" with histogram

# Memory usage (Peak RSS)
set output outdir."/memory_usage.svg"
set title "Peak RSS by Object Size (Warm Cache, Allocation)"
set ylabel "Peak RSS (KB)"
set format y "%.0f"

plot "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"warm\" && $1==\"malloc\" {print $4,$8}' ".datafile \
        using 2:xtic(1) title "malloc" with histogram, \
     "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"warm\" && $1==\"slab\" {print $4,$8}' ".datafile \
        using 2:xtic(1) title "slab" with histogram

# Fragmentation ratio
set output outdir."/fragmentation.svg"
set title "Memory Fragmentation Ratio (Warm Cache, Allocation)"
set ylabel "Fragmentation Ratio (RSS / Allocated)"
set format y "%.2f"

plot "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"warm\" && $1==\"malloc\" {print $4,$9}' ".datafile \
        using 2:xtic(1) title "malloc" with histogram, \
     "<awk -F',' 'NR>1 && $2==\"alloc\" && $3==\"warm\" && $1==\"slab\" {print $4,$9}' ".datafile \
        using 2:xtic(1) title "slab" with histogram

# Speedup ratio (slab / malloc)
set output outdir."/speedup.svg"
set title "Slab Speedup vs malloc (Warm Cache)"
set ylabel "Speedup (slab ops/sec / malloc ops/sec)"
set format y "%.2fx"
set yrange [0:*]

# This requires post-processing the CSV to compute ratios
# For now, create a line chart showing relative performance

print "Graphs generated in ".outdir
