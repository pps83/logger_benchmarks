Logger Benchmarks

Performance benchmarks for various C++ logging libraries.

All repo helper scripts live under `tools/`.

## bte

bte is backtest-engine's `LOG` (`bte/` is a copy made by `tools/sync_bte.py`). It is built on a modified Quill
(`third_party/quill_bte`, pps83/quill, based on upstream v14.1.0): it keeps Quill's backend thread and queues and
replaces Quill's front end.
- A LOG's code is generated inline at the call site and writes the record straight into the thread's queue. Numbers
  and string literals cost no call; a literal is stored as its address, with no copy and no length taken.
  The Release build here checks the disassembly of each example.
- Text that is not a literal (a `std::string`) costs one call: the call site passes its pointer and size to one
  shared function that copies it. Quill copies the text inline at the call site; the std::string table shows about
  the same time for both. bte's way is on purpose: its call site is much smaller (the tables under "Code size"
  below), and a very large text cannot be copied inline anyway, because the room for it must first be checked and,
  when the queue is full, waited for.
- The call site is optimized for size (the tables under "Code size" below).
- bte counts a line equal to its thread's previous one instead of writing it again. No other logger here does that,
  so the benchmarks build bte without it (`DISABLE_LOG_REPEAT_CHECK`), except "bte, repeated line counted" in the
  table of the same line logged again.

Run `python tools/sync_bte.py <backtest-engine-checkout>` before checking a logger change. The script updates
the logger and its runtime tests. This repository owns the call sites, the seven size probes and their build checks.
The default Release build and the standalone build of `bte/` both run `bte_log_checks`. To run just these checks,
use `cmake --build <build-dir> --config Release --target bte_log_checks`.

The checks count external calls and tail jumps, including two calls to the same helper. They also compare the
linked sizes of programs using printf, LLOG, LOG and vLOG. A failed check stops the build. In particular, LLOG
must add at most half as many bytes as LOG over printf. Keep these probes here so backtest-engine's tests never
need to run a compiler or linker.

The fork adds to Quill what bte needs: compact records, raw TSC timestamps, a hook run as the backend thread starts,
and a faster first log (queue memory from VirtualAlloc on Windows, its pages faulted in by the backend thread).

## Results: Windows, MSVC

Measured 2026-12-10 on a Windows 11 laptop (Intel i7-11390H, 4 cores, 8 logical processors), MSVC 14.52, Release, the
static runtime (/MT). Quill is upstream and unmodified, master f8d6097 (`quill/`), with its default options, and again
with the options its author recommends for the fastest call site: the TSC clock as the frontend's `clock_type` and no
immediate flush check. Boost.Log is Boost 1.93 built by b2 (`Boost_DIR`).

The benchmarks log these lines. The first two and the last are upstream's; the literal and the repeated line are not:
- int, int, double: `"Logging int: {}, int: {}, double: {}", i, j, d`
- int, int, std::string: `"Logging int: {}, int: {}, string: {}", i, j, s`, where `s` is a 41 or 42 character
  `std::string`
- int, int, literal: `"Logging int: {}, int: {}, literal: {}", i, j, "Lorem ipsum dolor sit amet, consectetur
  adipiscing elit"`
- six arguments: `"req={} latency={:.3f}ms endpoint={} trace={} region={} status={}"` with a `uint64_t`, a `double`,
  two `std::string`, a `std::string_view` and a `char const*` (upstream's `multi_str`)

`i` and `j` change on every call, so no line equals the one before it, except in the repeated line.

### Caller thread latency

`benchmarks/call_site_latency`, the `burst` scenario, in nanoseconds: each sample is the mean of 20 back-to-back calls
of a thread, one burst every 2 to 2.2 ms. `tools/run_all.py --passes 5` ran each program 5 times in a random order;
each cell is the median of the 5 runs. Sorted by the 90th percentile, as upstream's tables are.

#### int, int, double

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 9.9 | 10.3 | 11.8 | 16.8 | 30.3 | 130.5 |
| Quill, TSC clock type | 9.9 | 11.1 | 12.0 | 14.4 | 35.8 | 139.0 |
| Quill | 10.2 | 11.2 | 12.8 | 17.0 | 34.3 | 137.8 |
| fmtlog | 13.1 | 14.6 | 17.3 | 26.4 | 43.6 | 159.5 |
| MS BinLog | 55.6 | 60.0 | 67.3 | 74.8 | 141.2 | 395.8 |
| spdlog | 370.4 | 381.1 | 429.2 | 564.4 | 702.5 | 1114.7 |
| Boost.Log | 2200.4 | 2279.1 | 2432.3 | 2807.3 | 4532.2 | 5627.0 |
| g3log | 2212.9 | 2305.5 | 2495.2 | 2872.1 | 4336.7 | 5294.0 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 8.9 | 10.4 | 12.0 | 14.2 | 27.6 | 123.4 |
| Quill, TSC clock type | 10.6 | 11.2 | 12.9 | 18.9 | 31.7 | 160.0 |
| Quill | 10.9 | 11.5 | 13.2 | 17.5 | 30.9 | 158.7 |
| fmtlog | 17.3 | 20.6 | 22.3 | 25.4 | 39.3 | 166.8 |
| MS BinLog | 55.8 | 59.7 | 64.0 | 70.2 | 128.1 | 362.9 |
| spdlog | 974.4 | 1248.3 | 1465.1 | 1630.0 | 2271.8 | 101648.0 |
| Boost.Log | 5021.0 | 5545.2 | 6279.6 | 6474.2 | 105388.0 | 191307.3 |
| g3log | 6352.2 | 6888.4 | 7410.9 | 7965.2 | 106491.0 | 117059.0 |

#### int, int, std::string

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| Quill, TSC clock type | 26.9 | 28.4 | 29.8 | 33.1 | 48.7 | 145.5 |
| bte | 28.6 | 29.6 | 31.5 | 35.7 | 63.0 | 185.8 |
| Quill | 29.5 | 30.5 | 31.9 | 34.3 | 48.6 | 157.6 |
| fmtlog | 31.5 | 32.5 | 34.5 | 38.5 | 52.6 | 153.4 |
| MS BinLog | 64.9 | 70.5 | 80.5 | 86.6 | 126.4 | 439.2 |
| spdlog | 319.2 | 329.4 | 361.3 | 448.8 | 644.7 | 946.3 |
| g3log | 1701.2 | 1762.1 | 1878.1 | 2058.2 | 3283.8 | 4407.5 |
| Boost.Log | 1761.6 | 1833.4 | 2083.3 | 2918.4 | 3846.6 | 4789.0 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 27.9 | 29.1 | 30.6 | 32.6 | 50.5 | 185.5 |
| Quill, TSC clock type | 27.0 | 32.5 | 34.0 | 35.8 | 45.2 | 173.9 |
| Quill | 29.5 | 35.3 | 36.6 | 38.1 | 46.7 | 158.1 |
| fmtlog | 31.6 | 47.9 | 53.2 | 55.5 | 62.5 | 232.4 |
| MS BinLog | 67.8 | 79.6 | 87.1 | 91.1 | 110.8 | 402.7 |
| spdlog | 980.6 | 1284.0 | 1533.4 | 1728.7 | 2396.5 | 101729.4 |
| Boost.Log | 3816.5 | 4327.9 | 4878.6 | 5055.8 | 103693.8 | 190314.9 |
| g3log | 4890.3 | 5316.8 | 5660.6 | 5955.5 | 104083.1 | 177258.7 |

#### int, int, literal

Upstream's Boost.Log program has no literal line.

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 9.8 | 10.2 | 13.5 | 22.5 | 36.7 | 142.6 |
| fmtlog | 20.8 | 22.4 | 28.2 | 32.2 | 40.6 | 213.1 |
| MS BinLog | 60.0 | 66.8 | 74.2 | 81.1 | 114.8 | 416.4 |
| Quill, TSC clock type | 93.4 | 96.5 | 101.1 | 102.0 | 112.1 | 211.3 |
| Quill | 66.8 | 89.5 | 102.6 | 103.4 | 105.3 | 254.1 |
| spdlog | 344.1 | 355.1 | 378.7 | 418.3 | 647.1 | 1076.6 |
| g3log | 1722.9 | 1780.0 | 1892.5 | 2095.1 | 3293.3 | 4227.3 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 9.0 | 10.7 | 14.5 | 22.0 | 31.2 | 167.1 |
| fmtlog | 21.4 | 33.9 | 37.0 | 39.0 | 51.0 | 280.1 |
| MS BinLog | 64.5 | 72.4 | 78.0 | 83.0 | 103.6 | 415.8 |
| Quill | 49.6 | 64.2 | 89.2 | 94.2 | 103.6 | 205.8 |
| Quill, TSC clock type | 52.5 | 93.1 | 96.5 | 99.3 | 102.8 | 235.8 |
| spdlog | 1022.3 | 1338.3 | 1609.6 | 1816.3 | 2512.4 | 102244.4 |
| g3log | 4836.9 | 5222.0 | 5535.0 | 5799.0 | 104005.8 | 111088.5 |

#### The same line again

The std::string line with `i` and `j` fixed at 0, so every call logs the line before it again. "bte, repeated line
counted" is bte with its repeat count on; the line it writes is then `repeated N times: ...`.

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte, repeated line counted | 17.8 | 18.8 | 19.9 | 22.8 | 38.0 | 55.7 |
| Quill, TSC clock type | 27.1 | 28.3 | 29.9 | 32.8 | 48.5 | 153.0 |
| bte | 28.2 | 29.4 | 31.3 | 34.7 | 61.8 | 158.9 |
| Quill | 29.2 | 30.3 | 31.6 | 34.7 | 49.0 | 135.5 |
| fmtlog | 31.4 | 32.6 | 34.8 | 38.6 | 51.2 | 196.3 |
| MS BinLog | 66.0 | 71.1 | 78.4 | 85.2 | 120.1 | 388.9 |
| spdlog | 299.1 | 310.3 | 339.6 | 405.5 | 604.3 | 931.0 |
| g3log | 1645.7 | 1697.3 | 1807.1 | 1959.4 | 3220.4 | 4272.5 |
| Boost.Log | 1704.5 | 1847.4 | 2053.6 | 2331.1 | 3588.8 | 4450.3 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte, repeated line counted | 16.7 | 17.6 | 18.8 | 19.6 | 30.6 | 52.3 |
| bte | 27.8 | 29.1 | 30.8 | 33.0 | 53.6 | 201.8 |
| Quill, TSC clock type | 27.1 | 32.3 | 33.7 | 35.5 | 45.9 | 155.1 |
| Quill | 29.5 | 35.0 | 36.3 | 37.4 | 46.2 | 186.9 |
| fmtlog | 31.5 | 47.7 | 52.7 | 55.0 | 61.1 | 197.1 |
| MS BinLog | 66.2 | 76.8 | 83.4 | 87.2 | 106.6 | 379.5 |
| spdlog | 951.2 | 1244.4 | 1471.1 | 1648.2 | 2334.5 | 101764.2 |
| Boost.Log | 3792.0 | 4269.6 | 4785.5 | 4952.7 | 103652.4 | 190070.7 |
| g3log | 4862.8 | 5318.4 | 5640.8 | 5921.0 | 103992.1 | 108630.6 |

#### Six arguments, three of them strings

Upstream's `multi_str` line; both `std::string` are too long for the short string buffer.

1 thread:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| Quill, TSC clock type | 44.3 | 47.3 | 51.8 | 58.7 | 80.4 | 224.7 |
| Quill | 45.2 | 48.0 | 52.9 | 58.3 | 79.3 | 198.8 |
| bte | 41.4 | 46.3 | 54.5 | 59.3 | 77.8 | 207.3 |
| fmtlog | 52.9 | 57.5 | 61.1 | 63.9 | 74.0 | 321.5 |
| MS BinLog | 106.4 | 114.1 | 124.7 | 140.5 | 179.3 | 450.3 |
| spdlog | 509.3 | 524.2 | 560.9 | 633.0 | 947.2 | 1419.9 |
| g3log | 2356.0 | 2434.5 | 2603.0 | 3017.4 | 4616.7 | 5697.0 |
| Boost.Log | 2520.7 | 2617.8 | 2840.9 | 3213.4 | 5147.5 | 6086.5 |

4 threads:

| Logger | 50th | 75th | 90th | 95th | 99th | 99.9th |
|---|---:|---:|---:|---:|---:|---:|
| bte | 39.6 | 45.5 | 53.2 | 57.7 | 74.3 | 311.5 |
| Quill, TSC clock type | 45.8 | 49.0 | 53.6 | 59.1 | 74.5 | 208.3 |
| Quill | 45.9 | 49.2 | 54.5 | 61.1 | 77.3 | 220.8 |
| fmtlog | 51.4 | 55.5 | 59.2 | 61.7 | 71.0 | 326.3 |
| MS BinLog | 101.1 | 129.0 | 143.7 | 149.8 | 168.0 | 529.4 |
| spdlog | 1230.2 | 1619.8 | 1930.3 | 2183.2 | 3102.6 | 102587.8 |
| Boost.Log | 4410.1 | 5011.3 | 5978.1 | 6154.9 | 105432.4 | 191482.5 |
| g3log | 5002.0 | 5585.8 | 6057.2 | 6419.1 | 105319.0 | 107510.9 |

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
