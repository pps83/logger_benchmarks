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
  than Quill in the std::string table. This is on purpose: bte's call site is much smaller (the tables under "Code
  size" below), and a very large text cannot be copied inline anyway, because the room for it must first be checked
  and, when the queue is full, waited for.
- The call site is optimized for size (the tables under "Code size" below).
- bte counts a line equal to its thread's previous one instead of writing it again. No other logger here does that,
  so the benchmarks build bte without it (`DISABLE_LOG_REPEAT_CHECK`), except "bte, repeated line counted" in the
  table of the same line logged again.

The fork adds to Quill what bte needs: compact records, raw TSC timestamps, a hook run as the backend thread starts,
and a faster first log (queue memory from VirtualAlloc on Windows, its pages faulted in by the backend thread).

## Results: Windows, MSVC

Measured 2026-12-09 on a Windows 11 laptop (Intel i7-11390H, 4 cores, 8 logical processors), MSVC 14.52, Release, the
static runtime (/MT). Quill is upstream and unmodified, master 83e0235 (`quill/`), with its default options, and again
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
| bte | 6.9 | 7.4 | 8.1 | 10.3 | 23.8 | 82.1 |
| Quill, TSC clock type | 7.2 | 8.1 | 8.6 | 9.9 | 23.8 | 77.2 |
| Quill | 7.3 | 8.0 | 8.8 | 10.9 | 25.8 | 50.5 |
| fmtlog | 10.9 | 11.7 | 13.7 | 22.2 | 31.8 | 171.8 |
| MS BinLog | 45.1 | 48.8 | 54.7 | 60.7 | 123.3 | 346.0 |
| spdlog | 452.0 | 469.0 | 482.8 | 501.1 | 661.4 | 1291.1 |
| Boost.Log | 2065.8 | 2258.5 | 2518.0 | 2670.6 | 3723.1 | 4667.4 |
| g3log | 2053.8 | 2317.5 | 2561.1 | 2760.4 | 3752.2 | 4783.3 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 6.6 | 7.7 | 8.9 | 12.6 | 22.4 | 74.6 |
| Quill, TSC clock type | 8.0 | 8.6 | 10.0 | 15.4 | 25.4 | 34.7 |
| Quill | 8.2 | 8.8 | 10.2 | 15.3 | 25.4 | 37.5 |
| fmtlog | 13.8 | 16.9 | 23.8 | 27.3 | 33.4 | 165.9 |
| MS BinLog | 44.4 | 51.6 | 58.5 | 62.3 | 92.5 | 293.3 |
| spdlog | 1052.4 | 1307.8 | 1538.4 | 1693.9 | 2140.5 | 3215.7 |
| Boost.Log | 4318.7 | 4813.8 | 5282.4 | 5415.6 | 5725.3 | 826928.4 |
| g3log | 5309.9 | 5682.9 | 5960.3 | 6213.0 | 6725.0 | 851636.9 |

#### int, int, std::string

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| Quill, TSC clock type | 19.7 | 20.4 | 21.7 | 26.0 | 39.5 | 86.5 |
| Quill | 21.4 | 22.0 | 23.0 | 26.2 | 42.0 | 79.9 |
| fmtlog | 25.6 | 26.2 | 28.3 | 32.6 | 46.7 | 202.7 |
| bte | 20.8 | 22.6 | 30.4 | 32.5 | 52.8 | 132.3 |
| MS BinLog | 58.2 | 63.7 | 71.2 | 77.5 | 131.1 | 384.1 |
| spdlog | 367.5 | 377.9 | 392.3 | 415.7 | 589.7 | 1260.8 |
| g3log | 1639.1 | 1861.2 | 2065.9 | 2147.1 | 2737.5 | 3721.7 |
| Boost.Log | 1752.9 | 1940.1 | 2136.8 | 2235.5 | 3121.9 | 4072.1 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| Quill, TSC clock type | 21.4 | 25.0 | 26.3 | 31.7 | 47.7 | 67.4 |
| Quill | 23.1 | 27.3 | 28.4 | 33.8 | 50.7 | 70.2 |
| bte | 22.4 | 30.6 | 33.0 | 38.1 | 48.4 | 115.5 |
| fmtlog | 26.4 | 40.3 | 45.3 | 49.5 | 74.2 | 199.1 |
| MS BinLog | 58.9 | 70.1 | 79.2 | 83.0 | 106.3 | 302.6 |
| spdlog | 1016.2 | 1298.8 | 1548.3 | 1724.2 | 2263.7 | 3493.8 |
| Boost.Log | 3313.8 | 3731.2 | 4112.5 | 4253.1 | 4578.5 | 790846.9 |
| g3log | 3982.8 | 4257.9 | 4474.0 | 4585.9 | 4889.4 | 826117.1 |

#### int, int, literal

Upstream's Boost.Log program has no literal line.

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 7.1 | 7.4 | 9.3 | 21.6 | 26.9 | 78.0 |
| fmtlog | 16.8 | 18.3 | 27.4 | 30.1 | 40.7 | 194.8 |
| MS BinLog | 51.8 | 58.6 | 66.4 | 72.5 | 154.4 | 401.4 |
| Quill, TSC clock type | 68.3 | 70.6 | 72.9 | 73.6 | 96.8 | 172.4 |
| Quill | 69.7 | 72.4 | 74.5 | 75.7 | 103.2 | 192.4 |
| spdlog | 400.4 | 415.0 | 432.4 | 466.6 | 675.1 | 1282.5 |
| g3log | 1644.1 | 1846.7 | 2061.0 | 2151.0 | 2892.5 | 3833.7 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 6.8 | 7.8 | 11.1 | 18.0 | 24.5 | 92.7 |
| fmtlog | 17.9 | 28.1 | 31.5 | 34.0 | 46.0 | 213.1 |
| MS BinLog | 53.5 | 62.6 | 69.4 | 72.9 | 112.4 | 307.9 |
| Quill, TSC clock type | 63.8 | 72.6 | 75.0 | 76.9 | 84.8 | 109.0 |
| Quill | 62.7 | 73.9 | 76.3 | 78.3 | 85.9 | 126.4 |
| spdlog | 1045.7 | 1321.9 | 1570.0 | 1740.5 | 2232.2 | 3379.7 |
| g3log | 4048.0 | 4328.5 | 4545.0 | 4666.5 | 5063.9 | 838457.8 |

#### The same line again

The std::string line with `i` and `j` fixed at 0, so every call logs the line before it again. "bte, repeated line
counted" is bte with its repeat count on; the line it writes is then `repeated N times: ...`.

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte, repeated line counted | 13.7 | 14.3 | 15.7 | 17.5 | 31.2 | 51.2 |
| Quill, TSC clock type | 19.6 | 20.2 | 21.2 | 24.8 | 38.6 | 78.8 |
| Quill | 21.4 | 22.1 | 23.2 | 26.8 | 42.4 | 92.3 |
| fmtlog | 25.5 | 26.0 | 27.8 | 31.6 | 45.1 | 181.6 |
| bte | 20.8 | 26.4 | 30.8 | 32.5 | 52.2 | 103.2 |
| MS BinLog | 57.4 | 62.2 | 69.2 | 75.4 | 139.5 | 340.5 |
| spdlog | 360.9 | 370.0 | 386.0 | 405.6 | 582.5 | 1177.1 |
| g3log | 1603.8 | 1826.6 | 2017.7 | 2088.0 | 2688.2 | 3698.2 |
| Boost.Log | 1711.1 | 1878.9 | 2063.0 | 2137.2 | 2923.2 | 3912.8 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte, repeated line counted | 14.8 | 16.4 | 22.2 | 23.1 | 26.8 | 44.3 |
| Quill, TSC clock type | 21.5 | 25.0 | 26.4 | 31.9 | 47.1 | 69.6 |
| Quill | 23.2 | 27.1 | 28.2 | 33.1 | 46.9 | 69.2 |
| bte | 23.3 | 30.6 | 32.8 | 38.1 | 48.0 | 100.3 |
| fmtlog | 26.2 | 40.7 | 46.4 | 61.7 | 75.6 | 197.0 |
| MS BinLog | 57.8 | 69.4 | 78.0 | 81.7 | 107.3 | 302.8 |
| spdlog | 1020.5 | 1299.1 | 1545.3 | 1712.6 | 2200.6 | 3480.5 |
| Boost.Log | 3291.5 | 3684.4 | 4070.7 | 4201.0 | 4481.3 | 823730.4 |
| g3log | 4044.6 | 4334.7 | 4561.3 | 4675.6 | 5067.3 | 838873.4 |

### A thread's first log

A thread's first log call in microseconds (`benchmarks/first_log`, `run_first_log.py --runs 200`): the call sets up
the thread's queue. 200 processes for each table; the percentiles are over every thread of every process.

1 thread, the process's first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 78.6 | 116.5 | 135.2 | 150.2 | 174.2 | 204.3 |
| fmtlog | 361.0 | 489.4 | 760.0 | 828.4 | 912.9 | 1079.9 |
| Quill | 1026.3 | 1246.2 | 1549.3 | 1766.8 | 2047.2 | 2205.8 |

4 threads, each thread's first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 42.2 | 62.7 | 80.3 | 98.2 | 159.0 | 187.2 |
| fmtlog | 473.3 | 550.6 | 750.1 | 858.9 | 1033.2 | 1188.8 |
| Quill | 1084.9 | 1194.6 | 1316.2 | 1435.7 | 2085.5 | 2251.7 |

16 threads, each thread's first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 118.6 | 179.1 | 252.1 | 308.8 | 451.3 | 990.0 |
| fmtlog | 1043.4 | 1272.7 | 1472.2 | 1579.6 | 3769.1 | 5082.5 |
| Quill | 1804.4 | 2047.6 | 3308.2 | 4096.8 | 5411.6 | 6864.3 |

A thread started after the first thread has logged, its first log:

| Logger | 50th | 75th | 90th | 95th | 99th | Max |
|---|---:|---:|---:|---:|---:|---:|
| bte | 13.4 | 18.7 | 23.1 | 25.6 | 80.6 | 131.3 |
| Quill | 84.5 | 102.9 | 155.6 | 191.2 | 254.2 | 287.1 |
| fmtlog | 193.5 | 282.6 | 407.0 | 470.1 | 553.7 | 558.0 |

A second run of the same 200 processes, in the other order of loggers, gave medians up to 31% higher (Quill, 1
thread), and 63% for a thread started later (Quill); the order of the loggers did not change.

### Code size

Code size of a call site (`benchmarks/call_site_size`, the `call_site_size` target): each line in a function of its
own, compiled for Release with no security cookie, stack protector or control-flow guard. Branches are the conditional
branches; calls are the functions it can call, each counted once. bte's one call is taken only when the queue has no
room (and, for the `std::string`, the copy); spdlog formats the line on the calling thread, in the function it calls.

#### int, int, double

| Logger | Bytes | Instructions | Branches | Calls |
|---|---:|---:|---:|---:|
| bte | 151 | 37 | 1 | 1 |
| Quill | 296 | 66 | 6 | 2 |
| Quill, TSC clock type | 265 | 58 | 4 | 1 |
| fmtlog | 191 | 44 | 3 | 2 |
| spdlog | 125 | 26 | 0 | 1 |
| g3log | 241 | 50 | 1 | 6 |
| MS BinLog | 1906 | 346 | 16 | 18 |

#### int, int, std::string

| Logger | Bytes | Instructions | Branches | Calls |
|---|---:|---:|---:|---:|
| bte | 61 | 16 | 1 | 1 |
| Quill | 462 | 109 | 9 | 4 |
| Quill, TSC clock type | 440 | 101 | 7 | 3 |
| fmtlog | 215 | 61 | 4 | 3 |
| spdlog | 115 | 24 | 0 | 1 |
| g3log | 225 | 54 | 2 | 6 |
| MS BinLog | 1998 | 368 | 18 | 19 |

#### int, int, literal

| Logger | Bytes | Instructions | Branches | Calls |
|---|---:|---:|---:|---:|
| bte | 164 | 39 | 1 | 1 |
| Quill | 730 | 165 | 13 | 9 |
| Quill, TSC clock type | 664 | 152 | 11 | 8 |
| fmtlog | 205 | 46 | 3 | 2 |
| spdlog | 122 | 25 | 0 | 1 |
| g3log | 225 | 47 | 1 | 5 |
| MS BinLog | 2017 | 359 | 16 | 18 |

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
