Logger Benchmarks

Performance benchmarks for various C++ logging libraries.

All repo helper scripts live under `tools/`.

## bte

bte is backtest-engine's `LOG` (`bte/` is a copy made by `tools/sync_bte.py`). It is built on a modified Quill
(`third_party/quill_bte`, pps83/quill, based on upstream v14.0.0): it keeps Quill's backend thread and queues and
replaces Quill's front end.
- A LOG's code is generated inline at the call site and writes the record straight into the thread's queue. Numbers
  and string literals cost no call; a literal is stored as its address, with no copy and no length taken.
  backtest-engine's tests check the disassembly of the Release builds for that.
- Text that is not a literal (a `std::string`) costs one call: the call site passes its pointer and size to one
  shared function that copies it. Quill copies the text inline at the call site, so bte is usually a little slower
  than Quill in the std::string table. This is on purpose: bte's call site is much smaller (the last table below),
  and a very large text cannot be copied inline anyway, because the room for it must first
  be checked and, when the queue is full, waited for.
- The call site is optimized for size (the last table below).
- bte counts a line equal to its thread's previous one instead of writing it again. No other logger here does that,
  so the benchmarks build bte without it (`DISABLE_LOG_REPEAT_CHECK`), except "bte, repeated line counted" in the
  table of the same line logged again.

The fork adds to Quill what bte needs: compact records, raw TSC timestamps, a hook run as the backend thread starts,
and a faster first log (queue memory from VirtualAlloc on Windows, its pages faulted in by the backend thread).

## Results: Windows, MSVC

Measured 2026-12-07 on a Windows 11 laptop (Intel i7-11390H, 4 cores, 8 logical processors), MSVC 14.52, Release, the
static runtime (/MT). Quill is upstream and unmodified, master ce2bb8e (`quill/`), with its default options, and again
with the options its author recommends for the fastest call site: the TSC clock as the frontend's `clock_type` and no
immediate flush check. Boost.Log is Boost 1.93 built by b2 (`Boost_DIR`).

The benchmarks log these lines. The first two are upstream's; the literal and the repeated line are not:
- int, int, double: `"Logging int: {}, int: {}, double: {}", i, j, d`
- int, int, std::string: `"Logging int: {}, int: {}, string: {}", i, j, s`, where `s` is a 41 or 42 character
  `std::string`
- int, int, literal: `"Logging int: {}, int: {}, literal: {}", i, j, "Lorem ipsum dolor sit amet, consectetur
  adipiscing elit"`

`i` and `j` change on every call, so no line equals the one before it, except in the repeated line.

### Caller thread latency

`benchmarks/call_site_latency`, the `burst` scenario, in nanoseconds: each sample is the mean of 20 back-to-back calls
of a thread, one burst every 2 to 2.2 ms. `tools/run_all.py --passes 5` ran each program 5 times in a random order;
each cell is the median of the 5 runs. Sorted by the 90th percentile, as upstream's tables are.

#### int, int, double

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 8.8 | 9.8 | 12.8 | 18.1 | 34.8 | 140.7 |
| Quill | 10.5 | 11.1 | 14.3 | 20.1 | 32.1 | 73.5 |
| Quill, TSC clock type | 10.1 | 11.1 | 15.3 | 20.7 | 33.8 | 157.0 |
| fmtlog | 13.6 | 15.7 | 21.8 | 29.0 | 38.0 | 126.3 |
| MS BinLog | 49.0 | 54.7 | 64.8 | 76.8 | 141.7 | 531.4 |
| spdlog | 505.4 | 529.6 | 564.9 | 615.6 | 832.9 | 1537.5 |
| Boost.Log | 2126.4 | 2365.2 | 2735.2 | 3323.5 | 4313.7 | 5435.9 |
| g3log | 2064.3 | 2349.0 | 2757.5 | 3211.7 | 4162.2 | 5129.4 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 8.7 | 10.5 | 15.0 | 19.2 | 32.0 | 123.2 |
| Quill, TSC clock type | 11.1 | 12.4 | 16.1 | 22.7 | 30.1 | 44.6 |
| Quill | 11.3 | 12.7 | 16.5 | 23.1 | 30.3 | 47.2 |
| fmtlog | 18.5 | 21.9 | 29.2 | 34.4 | 42.9 | 168.1 |
| MS BinLog | 46.7 | 54.6 | 61.3 | 69.4 | 107.3 | 363.4 |
| spdlog | 1047.6 | 1299.0 | 1508.7 | 1652.7 | 2051.8 | 3196.4 |
| Boost.Log | 4337.2 | 4948.5 | 5337.7 | 5524.6 | 6038.5 | 840583.4 |
| g3log | 5212.0 | 5606.1 | 5904.1 | 6159.3 | 6738.4 | 852411.6 |

#### int, int, std::string

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| Quill, TSC clock type | 24.1 | 25.4 | 28.9 | 35.4 | 49.1 | 92.3 |
| Quill | 25.5 | 26.5 | 29.7 | 36.0 | 51.8 | 205.8 |
| bte | 24.5 | 26.1 | 34.2 | 38.7 | 71.7 | 239.6 |
| fmtlog | 29.6 | 30.6 | 34.3 | 41.2 | 53.4 | 147.2 |
| MS BinLog | 60.0 | 66.4 | 77.5 | 91.5 | 140.1 | 585.6 |
| spdlog | 425.7 | 437.6 | 470.9 | 550.1 | 755.2 | 1427.9 |
| g3log | 1680.1 | 1926.4 | 2165.3 | 2485.9 | 3354.0 | 4197.2 |
| Boost.Log | 1814.7 | 2043.0 | 2325.6 | 2781.4 | 3693.0 | 4491.8 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| Quill, TSC clock type | 26.7 | 30.4 | 33.5 | 38.1 | 55.8 | 92.9 |
| Quill | 28.3 | 32.3 | 35.6 | 40.0 | 59.7 | 142.8 |
| bte | 25.1 | 34.8 | 38.1 | 40.9 | 58.7 | 144.1 |
| fmtlog | 31.6 | 46.6 | 51.0 | 53.7 | 77.2 | 209.0 |
| MS BinLog | 60.1 | 73.6 | 82.5 | 87.2 | 119.2 | 335.8 |
| spdlog | 1066.8 | 1342.0 | 1567.9 | 1722.3 | 2200.9 | 3462.4 |
| Boost.Log | 3068.7 | 3614.4 | 4029.1 | 4206.9 | 4609.1 | 692559.5 |
| g3log | 3949.3 | 4245.2 | 4474.6 | 4607.0 | 5102.9 | 826220.8 |

#### int, int, literal

Upstream's Boost.Log program has no literal line.

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 8.9 | 9.9 | 14.8 | 22.0 | 38.9 | 107.2 |
| fmtlog | 21.6 | 23.9 | 30.7 | 35.2 | 49.2 | 325.6 |
| MS BinLog | 54.2 | 62.6 | 76.1 | 89.1 | 145.3 | 667.4 |
| Quill, TSC clock type | 71.5 | 74.6 | 77.1 | 88.8 | 107.4 | 336.3 |
| Quill | 72.5 | 75.1 | 79.3 | 94.8 | 109.2 | 411.4 |
| spdlog | 456.7 | 471.5 | 494.4 | 562.5 | 759.9 | 1523.5 |
| g3log | 1696.9 | 1947.4 | 2181.4 | 2498.8 | 3434.5 | 4406.6 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 8.8 | 10.6 | 15.7 | 21.1 | 32.2 | 119.8 |
| fmtlog | 24.1 | 34.2 | 38.4 | 40.6 | 56.4 | 227.2 |
| MS BinLog | 56.3 | 67.4 | 76.3 | 81.3 | 118.5 | 449.6 |
| Quill | 54.6 | 76.0 | 79.0 | 81.2 | 91.0 | 204.5 |
| Quill, TSC clock type | 55.8 | 75.7 | 79.1 | 81.2 | 91.2 | 205.6 |
| spdlog | 1043.5 | 1313.6 | 1541.4 | 1696.3 | 2158.2 | 3454.3 |
| g3log | 3993.1 | 4305.6 | 4539.4 | 4721.8 | 5157.7 | 838753.3 |

#### The same line again

The std::string line with `i` and `j` fixed at 0, so every call logs the line before it again. "bte, repeated line
counted" is bte with its repeat count on; the line it writes is then `repeated N times: ...`.

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte, repeated line counted | 16.6 | 18.7 | 22.6 | 29.7 | 46.1 | 68.7 |
| Quill, TSC clock type | 24.0 | 25.1 | 28.5 | 35.7 | 50.2 | 190.6 |
| Quill | 25.5 | 26.6 | 29.3 | 36.6 | 50.7 | 114.9 |
| fmtlog | 29.7 | 30.8 | 34.3 | 41.3 | 56.1 | 186.6 |
| bte | 24.4 | 26.1 | 34.4 | 38.1 | 69.7 | 162.2 |
| MS BinLog | 59.5 | 65.1 | 75.6 | 87.9 | 145.3 | 467.1 |
| spdlog | 411.4 | 422.7 | 453.8 | 529.0 | 728.8 | 1397.3 |
| g3log | 1650.4 | 1881.2 | 2115.7 | 2433.8 | 3280.4 | 4280.7 |
| Boost.Log | 1790.2 | 2003.0 | 2263.4 | 2683.3 | 3630.4 | 4492.4 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte, repeated line counted | 19.3 | 20.5 | 26.8 | 27.9 | 41.2 | 62.4 |
| Quill, TSC clock type | 26.6 | 30.3 | 33.5 | 37.8 | 56.3 | 155.1 |
| Quill | 28.1 | 32.3 | 35.1 | 39.6 | 59.2 | 83.2 |
| bte | 25.1 | 35.9 | 38.1 | 39.7 | 58.1 | 151.8 |
| fmtlog | 31.5 | 46.8 | 51.6 | 54.8 | 78.5 | 217.4 |
| MS BinLog | 59.8 | 72.3 | 81.0 | 86.1 | 122.7 | 356.4 |
| spdlog | 996.6 | 1259.7 | 1483.8 | 1634.6 | 2086.1 | 3249.9 |
| Boost.Log | 3259.1 | 3781.4 | 4221.7 | 4378.5 | 4772.9 | 792257.4 |
| g3log | 4059.1 | 4375.2 | 4608.8 | 4759.1 | 5204.1 | 792017.4 |

### A thread's first log

A thread's first log call in microseconds (`benchmarks/first_log`, `run_first_log.py --runs 200`): the call sets up
the thread's queue. 200 processes for each table; the percentiles are over every thread of every process.

1 thread, the process's first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 76.6 | 121.5 | 141.1 | 161.7 | 176.4 | 178.8 |
| fmtlog | 353.3 | 504.1 | 685.4 | 816.7 | 910.8 | 1147.1 |
| Quill | 1183.2 | 1775.7 | 2044.1 | 2189.8 | 2405.7 | 3657.3 |

4 threads, each thread's first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 56.1 | 76.0 | 99.6 | 118.6 | 148.6 | 162.6 |
| fmtlog | 469.4 | 539.1 | 706.8 | 800.7 | 944.4 | 1086.5 |
| Quill | 1070.8 | 1250.8 | 1532.0 | 1916.3 | 2498.2 | 2891.8 |

16 threads, each thread's first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 147.6 | 200.7 | 278.8 | 356.4 | 489.6 | 824.2 |
| fmtlog | 1086.2 | 1298.3 | 1540.1 | 1794.1 | 4976.2 | 26691.1 |
| Quill | 1720.4 | 1899.2 | 2088.0 | 2272.4 | 3643.2 | 4518.2 |

A thread started after the first thread has logged, its first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 13.6 | 17.9 | 21.2 | 24.9 | 32.9 | 69.4 |
| Quill | 157.6 | 219.1 | 259.9 | 277.8 | 337.2 | 401.8 |
| fmtlog | 179.5 | 242.1 | 416.9 | 486.1 | 604.9 | 705.7 |

A second run of the same 200 processes, in the other order of loggers, gave medians up to 22% higher (fmtlog, 4
threads); the order of the loggers did not change.

### Code size

Code size of a call site (`benchmarks/call_site_size`, the `call_site_size` target): each line in a function of its
own, compiled for Release with no security cookie, stack protector or control-flow guard. Branches are the conditional
branches; calls are the functions it can call, each counted once. bte's one call is taken only when the queue has no
room (and, for the `std::string`, the copy); spdlog formats the line on the calling thread, in the function it calls.

| Logger | Line | Bytes | Instructions | Branches | Calls |
|---|---|---:|---:|---:|---:|
| bte | int, int, double | 151 | 37 | 1 | 1 |
| Quill | int, int, double | 296 | 66 | 6 | 2 |
| Quill, TSC clock type | int, int, double | 265 | 58 | 4 | 1 |
| fmtlog | int, int, double | 191 | 44 | 3 | 2 |
| spdlog | int, int, double | 125 | 26 | 0 | 1 |
| g3log | int, int, double | 241 | 50 | 1 | 6 |
| MS BinLog | int, int, double | 1906 | 346 | 16 | 18 |
| bte | int, int, std::string | 61 | 16 | 1 | 1 |
| Quill | int, int, std::string | 462 | 109 | 9 | 4 |
| Quill, TSC clock type | int, int, std::string | 440 | 101 | 7 | 3 |
| fmtlog | int, int, std::string | 215 | 61 | 4 | 3 |
| spdlog | int, int, std::string | 115 | 24 | 0 | 1 |
| g3log | int, int, std::string | 225 | 54 | 2 | 6 |
| MS BinLog | int, int, std::string | 1998 | 368 | 18 | 19 |
| bte | int, int, literal | 164 | 39 | 1 | 1 |
| Quill | int, int, literal | 730 | 165 | 13 | 9 |
| Quill, TSC clock type | int, int, literal | 664 | 152 | 11 | 8 |
| fmtlog | int, int, literal | 205 | 46 | 3 | 2 |
| spdlog | int, int, literal | 122 | 25 | 0 | 1 |
| g3log | int, int, literal | 225 | 47 | 1 | 5 |
| MS BinLog | int, int, literal | 2017 | 359 | 16 | 18 |

## Quick Start

Restore the pinned dependencies:

```bash
python3 tools/bootstrap_deps.py
```

Configure and build everything:

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S . -B cmake-build-release
cmake --build cmake-build-release
```

Run every benchmark, five passes:

```bash
python3 tools/run_all.py
```

Generate markdown tables from the collected results:

```bash
python3 tools/generate_tables.py --stat median > tables.md
```

## Dependencies

Git-based third-party sources are pinned in `vendor_manifest.json` and managed by `tools/update_vendor.py`.

`third_party/boost` is generated by `tools/setup_boost_simple.py`. To refresh an existing Boost installation, run `python3 tools/setup_boost_simple.py` before configuring CMake.
`tools/bootstrap_deps.py` is the one-shot wrapper that restores both the git-based dependencies and Boost.Log.
If `third_party/boost` is missing during CMake configure, the build now bootstraps Boost.Log automatically so the Boost benchmarks are always added.

### Download The Pinned Versions

Use this when you want the exact versions already recorded in the manifest, without advancing anything upstream:

```bash
python3 tools/bootstrap_deps.py
```

If you only want to resync the git-based vendored repos and leave Boost alone:

```bash
python3 tools/update_vendor.py sync --all
```

### Update To The Latest Upstream Tips

Use this when you want to move the manifest and the vendored trees to the latest remote branch tips:

```bash
python3 tools/update_vendor.py sync --all -update
```

`-update` and `--update` are equivalent.

For each selected dependency, the updater:

1. fetches the remote into `.vendor-cache/`
2. resolves the latest commit from the configured update branch
3. uses `origin/master` by default, unless a dependency declares `"update_branch"` in `vendor_manifest.json`
4. falls back to the remote default branch if the selected branch does not exist
5. replaces the vendored directory with the raw upstream snapshot
6. writes the resolved commit back to `vendor_manifest.json`
7. stages the affected manifest and vendor paths so `git commit` can include them directly

Dependencies with `"skip_update": true` in `vendor_manifest.json` are left on their pinned refs during
`--update`. `fmt` currently stays pinned to the upstream `12.2.1` release.
`spdlog` currently tracks `origin/v1.x` during `--update`.

You can also update a single dependency:

```bash
python3 tools/update_vendor.py sync fmtlog -update
```

### Useful Vendor Commands

```bash
python3 tools/update_vendor.py list
python3 tools/update_vendor.py resolve --all
python3 tools/update_vendor.py capture-patch --all
python3 tools/update_vendor.py sync fmtlog
python3 tools/update_vendor.py sync fmtlog --ref v2.3.0
python3 tools/update_vendor.py sync fmtlog -update
```

Treat every `target_dir` listed in `vendor_manifest.json` as vendor-owned. Local fixes should live in
`vendor_patches/<name>/`, not as undocumented manual edits inside vendored source trees.
If you intentionally change a vendored tree and want to re-record that delta, run `capture-patch`.
The `--update` path does not reapply or refresh `vendor_patches`; it stages the raw upstream tree.

## Benchmarks

### Call Site Latency

`benchmarks/call_site_latency` times the log call on the calling thread. Every library is built once per payload
(`int_int_double`, `int_int_largestr`, `vector_largestr`, `multi_str`) and scenario, as
`benchmark_<library>_call_site_latency_<payload>_<scenario>`. `multi_str` logs six arguments: a `uint64_t`, a
`double`, two `std::string` too long for the short string optimization, a `std::string_view` and a `char const*`.
Every library prints the `double` with three decimals. Libraries without `std::string_view` support log the string
it views: PlatformLab NanoLog as a C string, Iyengar NanoLog and Reckless as a `std::string`.

| Scenario | Threads | What a sample is |
|----------|---------|------------------|
| `single` | 1 and 4 | One call, every 100 to 300 us |
| `burst` | 1 and 4 | The mean of 20 back-to-back calls per thread, every 2 to 2.2 ms |
| `cold` | 1 | One call after the caller has read a buffer four times the size of its L2 cache (at least 4 MiB), so the logger's data comes from L3 or memory |
| `disabled` | 1 | A debug statement while the level is info: the mean of 1,000 calls (`disabled_hot`) and one call after the cache sweep (`disabled_cold`) |
| `disabled_argument` | 1 | The `disabled_hot` statement with an argument that takes tens of nanoseconds to compute, and whether the logger computed it |

- All threads follow the same schedule, so with four threads the calls of a sample are made at the same time.
- Payloads are built before timing, and the first iterations are a warm-up that is not recorded.
- Results are printed in nanoseconds with one decimal, including the worst sample.
- The cold sweep reads its buffer in 2 MiB pages when the system has them: on Linux reserve them before the runs
  with `sudo sysctl vm.nr_hugepages=8`, on Windows give the user the "Lock pages in memory" privilege. Otherwise
  the buffer is a default allocation, mostly in 4 KiB pages, and in some runs, depending on where the buffer and
  the logger fall, the sweep also evicts some of the logger's address translations, which makes those runs slower.
- Before its warm-up, the thread of the `cold` and `disabled_cold` scenarios prints whether its sweep buffer is in
  2 MiB pages or the default allocation, and how long a line read before the sweep takes to reload, to show that
  the sweep evicts the L2 cache. `tools/generate_tables.py` names on stderr the runs whose buffer differs from the
  others: do not publish runs of both kinds together.
- A disabled statement is a load of the logger's level, a comparison and a branch. The level does not change
  during a run, as in an application, so the branch is predicted correctly on every call: `disabled_hot` is the
  steady cost of the check and `disabled_cold` its cost when the level is loaded from L3, never a misprediction.
  The `timer_only` binary measures the loop and the timer themselves, which are part of every number.
- `disabled_argument` passes `bench_expensive_argument()` as the last argument of the `disabled_hot` statement and
  prints whether the logger computed it. A logger that checks the level before it evaluates the arguments skips
  the computation; a logger whose log call is a function computes the argument on every call. The `timer_only`
  binary computes the argument on every call: it is the cost of the argument.

Every scenario gives every library the same settings where it has them:

- The backend never sleeps: Quill `sleep_duration = 0`, BqLog `log.worker_interval_ms=0`, and loops that never
  sleep for fmtlog and MS BinLog, whose applications own the backend loop.
- Each library's default queue capacity, blocking when full (fmtlog `FMTLOG_BLOCK=1`).
- Timestamps read on the calling thread where the library offers it (XTR `XTR_LOGL_TSC`).

These are not every library's defaults: Quill's backend sleeps 500 us when idle, BqLog's worker up to 66 ms,
fmtlog's polling thread polls once a second and its queue drops messages when full, and XTR uses io_uring. The
Quill benchmarks page describes each library's defaults in its notes.

### Throughput

`benchmarks/backend_total_time` logs 4,000,000 messages and times until every message has been written to the
file. `BENCHMARK_<library>_backend_total_time` uses one producer thread and
`BENCHMARK_<library>_backend_total_time_4_threads` four, each logging a quarter of the messages. Both report when the
producers finished and when the last message was written.

- Each library keeps its default queue type and size, as in the latency benchmarks, blocking when a queue is full
  so no message is dropped.
- The clock stops once the data has been handed to the kernel: XTR uses a storage without `fsync`, and spdlog stops
  when its worker has flushed, before the thread pool shuts down.

The messages come from 256 distinct statements with one to five mixed arguments each (integers, doubles, strings
and chars), in a fixed pseudo-random order. An application has hundreds of statements, so the backend sees many
format strings, argument types and call sites rather than the same few. Every library writes the same messages with
the same pattern. The statements are generated by
`tools/gen_many_statements.py` into `benchmarks/backend_total_time/many_statements/`, one file per call style:
`{fmt}` format strings, C conversions for PlatformLab NanoLog, Reckless's conversions, and streams.

## Running Benchmarks

`tools/run_all.py` finds every benchmark binary in the build directory and runs them one at a time, writing
`bench_results_run<pass>_<n>.txt` files in the repo root. By default it makes five passes.

```bash
python3 tools/run_all.py
python3 tools/run_all.py --passes 3 --scenarios single throughput
```

- Each pass runs the binaries in a random order. The seed is printed and recorded in every results file; pass
  `--seed` to repeat an order.
- Dirty pages are written back between binaries, so one benchmark's log file is not written to disk during the
  next one.
- Every results file starts with the system configuration (kernel, CPU, kernel command line, governor, turbo, idle
  states) and ends with a delivery check: the lines of each text log against the lines the benchmark should have
  written. A `FAIL` is also printed while running. The log files are deleted afterwards unless `--keep-logs` is
  given.

The benchmarks use CPUs 0-5 for their caller and backend threads, so those CPUs must be available to the process.
The runner gives BqLog's worker an initial CPU 5 affinity because BqLog creates that worker before the benchmark
repins its caller threads. Do not run anything else on the machine at the same time.

## Generating Tables

`tools/generate_tables.py` scans the repo root for `bench_results_*.txt` and prints markdown tables for every
scenario, the disabled statement and throughput with one and four producers.

```bash
python3 tools/generate_tables.py --stat median > tables.md
```

`--stat` chooses how the passes of each library are combined:

- `mean` (the default): the mean of every value.
- `median`: the median of every value, recommended with five or more passes.
- `best` (or `--best-of-runs`): each library's best run, the lowest 90th percentile (then 95th, 99th and 99.9th)
  for latency and the highest msg/s for throughput.

The same rule applies to every library.

`--format rst` prints reStructuredText `list-table` blocks instead, as the
[Quill benchmarks page](https://quillcpp.readthedocs.io/en/latest/benchmarks.html) uses:

```bash
python3 tools/generate_tables.py --stat median --format rst > tables.rst
```

`--format json` prints every table's rows as data. The Quill documentation builds its benchmark pages, with
the Linux and Windows results side by side, from one such file per platform:

```bash
python3 tools/generate_tables.py --stat best --format json > results_linux.json
```

## Windows (MSVC)

The benchmarks also build and run on Windows with MSVC. Linux builds are unaffected: every
Windows change is behind a `WIN32`/`MSVC` CMake condition, an `#if defined(_WIN32)` block or an
`os.name == "nt"` check.

### Build

Use an x64 Visual Studio developer environment (`x64 Native Tools Command Prompt`, or
`vcvars64.bat`) with the Ninja generator that ships with Visual Studio.

Boost.Log is built by `tools/setup_boost_simple.py` using the default CMake generator. Set
`CMAKE_GENERATOR=Ninja` so it is built and installed as a single-configuration Release build:

```bat
set CMAKE_GENERATOR=Ninja
python tools\setup_boost_simple.py
```

Configure and build:

```bat
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -S . -B cmake-build-release
cmake --build cmake-build-release
```

With MSVC the compile flags are `/DWIN32 /D_WINDOWS /EHsc /GR /utf-8 /arch:AVX2` plus the CMake
Release defaults `/O2 /Ob2 /DNDEBUG`. `/arch:AVX2` is the MSVC equivalent of the Linux
`-march=x86-64-v3` build and `/utf-8` is required by the bundled `fmt` in spdlog.

### Libraries Excluded On Windows

| Library             | Reason                                                                                                  |
|---------------------|---------------------------------------------------------------------------------------------------------|
| XTR                 | Linux only (POSIX file descriptors, `mmap`, io_uring)                                                    |
| PlatformLab NanoLog | Linux only (POSIX AIO, `unistd.h`)                                                                      |
| Iyengar NanoLog     | Does not compile with MSVC (`flag{ ATOMIC_FLAG_INIT }` in `NanoLog.cpp`)                                |
| Reckless            | Does not compile with MSVC and the current Windows SDK (its Win32 API redeclarations conflict with the SDK) |

Their targets are not added on Windows and `tools/run_all.py` skips their benchmarks.

### CPU Affinity

There is no `taskset` on Windows. On Windows `tools/run_all.py` starts each benchmark directly with
`HIGH_PRIORITY_CLASS`, and the benchmarks pin their threads in-process with
`SetThreadAffinityMask`.

The benchmark CPU numbers (0 main thread, 1-4 caller threads, 5 backend thread) are mapped by
`bench_cpu()` in `benchmarks/bench_platform.h` to the first logical processor of distinct physical
cores, preferring the highest performance efficiency class (P-cores on hybrid CPUs), so the
benchmark threads never share an SMT sibling. On Linux `bench_cpu()` is the identity mapping.

Windows threads start with the process affinity rather than the affinity of the thread that
created them. For loggers that do not expose their worker thread (BqLog, g3log), the benchmarks
call `pin_other_threads_on_windows(5)` after the logger is initialised, which pins every other
thread of the process to the backend CPU. It is a no-op on Linux.

### Run

```bat
python tools\run_all.py
python tools\generate_tables.py
```
