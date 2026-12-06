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
  shared function that copies it. This keeps the call site small; Quill copies the text inline.
- The call site is optimized for size (the last table below).
- bte counts a line equal to its thread's previous one instead of writing it again. No other logger here does that,
  so the benchmarks build bte without it (`DISABLE_LOG_REPEAT_CHECK`).

The fork adds to Quill what bte needs: compact records, raw TSC timestamps, a hook run as the backend thread starts,
and a faster first log (queue memory from VirtualAlloc on Windows, its pages faulted in by the backend thread).

## Results: Windows, MSVC

Measured 2026-12-06 on a Windows 11 laptop with 8 logical processors, MSVC 14.52, Release. Quill is upstream and
unmodified: master ce2bb8e, newer than the v14.0.0 release (`quill/`), and v13.0.0 (`third_party/quill_v13`), both
with their default options, and master again with the options its author recommends for the fastest call site: the TSC
clock as the frontend's `clock_type` and no immediate flush check. Every program uses the static runtime (/MT), and
Boost.Log is Boost 1.91 built by b2 (`Boost_DIR`). One run of each program.

The benchmarks log three lines. The first two are upstream's; the third has a string literal, which upstream does not
measure:
- int, int, double: `"Logging int: {}, int: {}, double: {}", i, j, d`
- int, int, std::string: `"Logging int: {}, int: {}, string: {}", i, j, s`, where `s` is a 41 or 42 character
  `std::string`
- int, int, literal: `"Logging int: {}, int: {}, literal: {}", i, j, "Lorem ipsum dolor sit amet, consectetur
  adipiscing elit"`

`i` and `j` change on every call, so no line equals the one before it.

Caller thread latency (`benchmarks/call_site_latency`, the `burst` scenario): each sample is the mean of 20
back-to-back calls of a thread, every 2 to 2.2 ms. Each cell: p50 / p99 in ns, with 1 thread, then with 4 threads.
Upstream's Boost.Log program has no literal line.

| Logger | int, int, double | int, int, std::string | int, int, literal |
|---|---|---|---|
| bte | 13 / 63 · 13 / 48 | 33 / 83 · 32 / 70 | 13 / 45 · 12 / 36 |
| Quill master | 15 / 43 · 15 / 41 | 35 / 64 · 35 / 59 | 98 / 123 · 54 / 112 |
| Quill master, TSC clock type | 14 / 43 · 14 / 38 | 34 / 74 · 34 / 69 | 98 / 119 · 55 / 110 |
| Quill v13.0.0 | 15 / 42 · 18 / 39 | 34 / 70 · 35 / 64 | 96 / 118 · 59 / 109 |
| Boost.Log | 2332 / 5617 · 4904 / 105413 | 1806 / 4150 · 3360 / 103664 | - |
| fmtlog | 17 / 52 · 22 / 44 | 38 / 85 · 36 / 74 | 27 / 54 · 27 / 56 |
| MS BinLog | 58 / 170 · 58 / 135 | 68 / 140 · 76 / 137 | 63 / 121 · 65 / 114 |
| spdlog | 439 / 1051 · 939 / 2448 | 370 / 854 · 928 / 2514 | 406 / 805 · 995 / 2493 |
| g3log | 2441 / 4767 · 6189 / 106626 | 1743 / 3827 · 4652 / 104107 | 1719 / 3829 · 4936 / 104627 |

A thread's first log call in microseconds (`benchmarks/first_log`): the call sets up the thread's queue. 50 processes
for each column; the median over all threads. Quill v13.0.0's start sleeps 100 us in a loop until its backend
thread runs; on Windows such a sleep lasts until the next timer tick, up to 15.6 ms.

| Logger | 1 thread | 4 threads | 16 threads | A later thread's first log |
|---|---|---|---|---|
| bte | 133.3 | 79.5 | 324.8 | 18.5 |
| Quill master | 2134.2 | 2211.8 | 4346.7 | 142.9 |
| Quill v13.0.0 | 8844.0 | 9058.4 | 10947.2 | 198.7 |
| fmtlog | 824.0 | 980.0 | 1545.1 | 479.1 |

Code size of a call site (`benchmarks/call_site_size`, the `call_site_size` target): each line in a function of its
own, compiled for Release with no security cookie, stack protector or control-flow guard. Each cell: bytes / conditional
branches / functions it can call, each counted once. bte's one call is taken only when the queue has no room (and, for
the `std::string`, the copy); spdlog formats the line on the calling thread, in the function it calls.

| Logger | int, int, double | int, int, std::string | int, int, literal |
|---|---|---|---|
| bte | 151 / 1 / 1 | 61 / 1 / 1 | 164 / 1 / 1 |
| Quill master | 296 / 6 / 2 | 462 / 9 / 4 | 730 / 13 / 9 |
| Quill master, TSC clock type | 265 / 4 / 1 | 440 / 7 / 3 | 664 / 11 / 8 |
| Quill v13.0.0 | 457 / 12 / 2 | 530 / 14 / 3 | 799 / 18 / 8 |
| fmtlog | 191 / 3 / 2 | 215 / 4 / 3 | 205 / 3 / 2 |
| MS BinLog | 1906 / 16 / 18 | 1998 / 18 / 19 | 2017 / 16 / 18 |
| spdlog | 125 / 0 / 1 | 115 / 0 / 1 | 122 / 0 / 1 |
| g3log | 241 / 1 / 6 | 225 / 2 / 6 | 225 / 1 / 5 |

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
