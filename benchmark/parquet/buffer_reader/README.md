# Parquet buffer-reader benchmarks

Compare the storage/cursor refactor with its baseline. These cases isolate reader
work before checking a compressed, multi-column projection. The benchmark files
are interpreted by either runner, they do not require rebuilding the runners.

## Cases

| File | Rows | Input | Timed work |
| --- | ---: | --- | --- |
| `plain_int64.benchmark` | 200 million | PLAIN INT64, no NULLs | `sum(v)`, bulk-copy path |
| `plain_int64_nulls.benchmark` | 200 million | PLAIN INT64, 10% NULLs | `sum(v)`, per-value reads |
| `dbp_int64.benchmark` | 200 million | DELTA_BINARY_PACKED INT64 | Scratch decoding and consumption |
| `bss_double.benchmark` | 200 million | BYTE_STREAM_SPLIT DOUBLE | Scratch decoding and consumption |
| `dictionary_strings.benchmark` | 200 million | 100 short strings, 10% NULLs | Dictionary scan |
| `dictionary_strings_filter.benchmark` | Same file | Same distribution | Select 10% of non-NULL values |
| `dlba_strings.benchmark` | 50 million | Long strings, 10% NULLs | Length decoding and string reads |
| `decimal_projection.benchmark` | 99 million | Four numeric columns, Snappy | Three-column decimal expression |

The first seven cases use uncompressed files. Dictionary encoding is disabled
for the PLAIN, DBP, BSS and DLBA cases. Each case checks its file metadata before
timing and verifies the aggregate result after execution. These assertions do
not replace checking the execution profiles during calibration.

The string queries include `max(s)` so they require values, rather than just
row counts or byte lengths. The dictionary NULL pattern mixes NULLs and values
within batches while keeping all 100 dictionary values. Every row group spans
the predicate's value range, avoiding whole-row-group pruning in the filtered
case. Bloom filters and page indexes are disabled.

The decimal case borrows the expression from
`benchmark/tpch/parquet/parquet_projection_direct.benchmark`, but uses synthetic
data and does not require the TPC-H extension. It is not a TPC-H benchmark.
Its unused fourth column also exercises projection pushdown.

## Inputs and correctness

Generation is deterministic, without `random()` or a shuffle. Each benchmark
uses `cache_file`, so its COPY runs only if its file is absent from
`duckdb_benchmark_data/`. The two dictionary cases share one input file.

Numeric values permute `[0, 1000000)` with multiplier 7919 over 200 complete
cycles. Multiples of ten are removed by the nullable case. BSS divides these
integers by eight, giving exactly representable doubles. The decimal columns
have periods 10000, 11 and 9, so 99 million rows cover 100 complete joint
periods. Expected sums are derived from these distributions, not from either
reader build.

## Running a comparison

1. First verify the refactor's regression tests with a freshly built test runner.
2. When the machine is quiet, use the baseline runner to generate the cached
   files and calibrate each case. Inspect profiles and the metadata assertions
   to confirm that the intended columns and encodings are being read.
3. Aim for a few hundred milliseconds per query with one thread. These sizes
   gave approximately 0.2–0.6 seconds during local calibration, recalibrate on
   other machines. If sizes or distributions change, update
   expected results and cache names together. Do not silently reuse stale files.
4. Record hashes of the seven generated Parquet files. Keep those files and both
   runners unchanged throughout the comparison.
5. Run five interleaved rounds, each with one warmup and two timed runs per build.
   Do not run the versions concurrently. Keep calibration logs separate from
   the comparison logs.
6. Report paired percentage changes, median times, CV and P10–P90. Investigate
   noisy or material differences before drawing conclusions.

Example using the shared comparison harness, after calibration:

```sh
python3 ~/.agents/skills/duckdb-benchmarks/scripts/run_benchmarks.py \
  --baseline /path/to/baseline/benchmark_runner \
  --hypothesis /path/to/hypothesis/benchmark_runner \
  --threads 1 \
  benchmark/parquet/buffer_reader/*.benchmark
```

The harness saves raw logs and timings under `~/ducklabs/benchmark-logs/`.
Preparing these files does not execute data generation or benchmarks.
