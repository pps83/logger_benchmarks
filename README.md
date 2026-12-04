Logger Benchmarks

Performance benchmarks for various C++ logging libraries.

All repo helper scripts live under `tools/`.

## bte

bte is backtest-engine's `LOG` (`bte/` is a copy made by `tools/sync_bte.py`). It is built on a modified Quill
(`third_party/quill_bte`, pps83/quill): it keeps Quill's backend thread and queues and replaces Quill's front end.
- A LOG's code is generated inline at the call site and writes the record straight into the thread's queue. It calls
  into the logger's .cpp only for a thread's first LOG and when the queue needs room; backtest-engine's tests check
  the disassembly of the Release builds for that.
- The call site is optimized for size (the last table below).
- A line equal to its thread's previous one is counted, not written again.

The fork adds to Quill what bte needs: compact records, raw TSC timestamps, a hook run as the backend thread starts,
and a faster first log (queue memory from VirtualAlloc on Windows, its pages faulted in by the backend thread).

## Results: Windows, MSVC

Measured 2026-12-04 on a Windows 11 laptop with 8 logical processors, MSVC 14.52, Release. bte is backtest-engine's
LOG, "Quill fork" is the Quill it is built on (pps83/quill 5fbeb100), Quill is upstream. Each row is the median of 3
runs, the loggers run in turns. Iyengar NanoLog and BqLog do not build with MSVC here; PlatformLab NanoLog, Reckless
and XTR are built only on Linux; Boost.Log was not built (`LB_BOOST_LOG`).

Caller thread latency in nanoseconds (`benchmarks/call_site_latency`), two ints and a double:

| Logger | Threads | 50th | 75th | 90th | 95th | 99th | 99.9th |
|--------|---------|------|------|------|------|------|--------|
| bte | 1 | 9 | 9 | 10 | 13 | 32 | 469 |
| Quill fork, unbounded | 1 | 9 | 9 | 11 | 14 | 62 | 179 |
| Quill, unbounded | 1 | 9 | 10 | 11 | 14 | 49 | 175 |
| Quill, bounded | 1 | 9 | 10 | 10 | 13 | 50 | 420 |
| fmtlog | 1 | 11 | 12 | 14 | 20 | 64 | 332 |
| MS BinLog | 1 | 23 | 26 | 32 | 37 | 82 | 321 |
| spdlog | 1 | 546 | 605 | 717 | 806 | 1184 | 1742 |
| g3log | 1 | 2355 | 2443 | 2583 | 3218 | 4126 | 8378 |
| bte | 4 | 18 | 19 | 23 | 25 | 45 | 346 |
| Quill fork, unbounded | 4 | 16 | 17 | 19 | 22 | 48 | 497 |
| Quill, unbounded | 4 | 19 | 20 | 26 | 38 | 78 | 492 |
| Quill, bounded | 4 | 19 | 20 | 21 | 23 | 42 | 420 |
| fmtlog | 4 | 25 | 26 | 28 | 30 | 60 | 497 |
| MS BinLog | 4 | 39 | 45 | 52 | 68 | 145 | 1339 |
| spdlog | 4 | 901 | 992 | 1105 | 1316 | 2228 | 4712 |
| g3log | 4 | 3767 | 4127 | 4599 | 5045 | 6221 | 19474 |

Two ints and a large string:

| Logger | Threads | 50th | 75th | 90th | 95th | 99th | 99.9th |
|--------|---------|------|------|------|------|------|--------|
| bte | 1 | 15 | 17 | 20 | 25 | 41 | 356 |
| Quill fork, unbounded | 1 | 13 | 13 | 15 | 19 | 41 | 166 |
| Quill, unbounded | 1 | 13 | 14 | 16 | 18 | 34 | 162 |
| Quill, bounded | 1 | 13 | 14 | 16 | 21 | 35 | 319 |
| fmtlog | 1 | 15 | 16 | 22 | 27 | 39 | 516 |
| MS BinLog | 1 | 32 | 38 | 45 | 49 | 100 | 614 |
| spdlog | 1 | 533 | 635 | 774 | 876 | 1110 | 1844 |
| g3log | 1 | 1909 | 1953 | 2013 | 2087 | 2989 | 6539 |
| bte | 4 | 28 | 31 | 34 | 39 | 87 | 392 |
| Quill fork, unbounded | 4 | 25 | 27 | 29 | 34 | 55 | 289 |
| Quill, unbounded | 4 | 28 | 30 | 33 | 38 | 53 | 325 |
| Quill, bounded | 4 | 27 | 29 | 32 | 36 | 51 | 342 |
| fmtlog | 4 | 31 | 33 | 36 | 39 | 53 | 408 |
| MS BinLog | 4 | 46 | 51 | 58 | 74 | 143 | 1194 |
| spdlog | 4 | 848 | 930 | 1055 | 1259 | 2139 | 4613 |
| g3log | 4 | 2947 | 3290 | 3587 | 3928 | 4885 | 14925 |

A thread's first log call in microseconds (`benchmarks/first_log`, 50 processes for each row; the median over all
threads):

| Logger | 1 thread | 4 threads | 16 threads | A later thread's first log |
|--------|----------|-----------|------------|----------------------------|
| bte | 44.5 | 27.7 | 89.6 | 5.9 |
| Quill fork | 603.5 | 735.5 | 990.9 | 16.9 |
| Quill | 1874.4 | 2034.3 | 2449.9 | 91.0 |
| fmtlog | 321.6 | 454.0 | 767.0 | 156.2 |

The code of one log call of an int and a `uint64_t`, in a function of its own (`benchmarks/call_site_size`, the
`call_site_size` target): its bytes, instructions, conditional branches, and the functions it can call, each counted
once. fmtlog, spdlog and g3log call out on every log.

| Logger | Bytes | Instructions | Branches | Calls |
|--------|-------|--------------|----------|-------|
| bte | 222 | 61 | 4 | 1 |
| Quill fork | 266 | 57 | 6 | 2 |
| Quill | 424 | 107 | 12 | 2 |
| fmtlog | 170 | 41 | 3 | 2 |
| MS BinLog | 1822 | 330 | 16 | 19 |
| spdlog | 111 | 23 | 0 | 1 |
| g3log | 223 | 47 | 1 | 7 |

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

Run the benchmark batch:

```bash
python3 tools/run_all.py
```

Generate markdown tables from the collected results:

```bash
python3 tools/generate_tables.py
```

If you want to save the generated tables to a file:

```bash
python3 tools/generate_tables.py > tables.md
```

## Dependencies

Git-based third-party sources are pinned in `vendor_manifest.json` and managed by `tools/update_vendor.py`.

`third_party/boost` is generated by `tools/setup_boost_simple.py`.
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
`--update`. `fmt` currently stays pinned to the upstream `12.1.0` tag.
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

## Running Benchmarks

`tools/run_all.py` sequentially runs the configured `call_site_latency` and
`backend_total_time` benchmark executables and writes their stdout into
`bench_results_*.txt` files in the repo root. It waits for each executable to finish
before starting the next one and stops if an executable fails.
It expects every benchmark binary to exist and exits with an error if any are missing.

Example:

```bash
python3 tools/run_all.py
```

The benchmarks use CPUs 0-5 for their caller and backend threads, so those CPUs must be
available to the process. The runner gives BqLog's worker an initial CPU 5 affinity because
BqLog creates that worker before the benchmark repins its caller threads.

## Generating Tables

`tools/generate_tables.py` scans the repo root for
`bench_results_*.txt`, parses those benchmark outputs, averages matching rows across files, and prints markdown tables.

Example:

```bash
python3 tools/generate_tables.py
```

To keep the tables:

```bash
python3 tools/generate_tables.py > tables.md
```
