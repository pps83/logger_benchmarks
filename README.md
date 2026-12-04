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
  shared function that copies it. This keeps the call site small, for 1 to 2 ns more than Quill, which copies the text
  inline.
- The call site is optimized for size (the last table below).
- bte counts a line equal to its thread's previous one instead of writing it again. No other logger here does that,
  so the benchmarks build bte without it (`DISABLE_LOG_REPEAT_CHECK`).

The fork adds to Quill what bte needs: compact records, raw TSC timestamps, a hook run as the backend thread starts,
and a faster first log (queue memory from VirtualAlloc on Windows, its pages faulted in by the backend thread).

## Results: Windows, MSVC

Measured 2026-12-04 on an idle Windows 11 laptop with 8 logical processors, MSVC 14.52, Release. Quill is upstream
and unmodified: v14.0.0, the newest release (`quill/`), and v13.0.0 (`third_party/quill_v13`), both with their default
unbounded queues. Iyengar NanoLog and BqLog do not build with MSVC here; PlatformLab NanoLog, Reckless and XTR are
built only on Linux; Boost.Log was not built (`LB_BOOST_LOG`).

The benchmarks log three lines. The first two are upstream's; the third has a string literal, which upstream does not
measure:
- int, int, double: `"Logging int: {}, int: {}, double: {}", i, j, d`
- int, int, std::string: `"Logging int: {}, int: {}, string: {}", i, j, s`, where `s` is a 41 to 44 character
  `std::string`
- int, int, literal: `"Logging int: {}, int: {}, literal: {}", i, j, "Lorem ipsum dolor sit amet, consectetur
  adipiscing elit"`

`i` and `j` change on every call, so no line equals the one before it.

Caller thread latency (`benchmarks/call_site_latency`): the time a thread spends in one log call. Each thread logs a
batch of calls, waits, and logs the next batch. Each cell: p50 / p99 in ns, with 1 thread, then with 4 threads; each
number is the median of 3 runs, the loggers run in turns.

| Logger | int, int, double | int, int, std::string | int, int, literal |
|---|---|---|---|
| bte | 8/27 · 16/41 | 14/41 · 25/60 | 8/27 · 16/36 |
| Quill v14.0.0 | 9/30 · 17/68 | 12/31 · 23/51 | 22/72 · 42/97 |
| Quill v13.0.0 | 10/28 · 19/52 | 13/34 · 27/54 | 23/65 · 47/96 |
| fmtlog | 11/40 · 24/58 | 14/36 · 30/57 | 13/38 · 27/59 |
| MS BinLog | 24/83 · 38/128 | 35/98 · 45/127 | 28/236 · 42/135 |
| spdlog | 546/1170 · 901/2331 | 528/1125 · 843/2025 | 518/986 · 866/2284 |
| g3log | 2327/3908 · 3722/6311 | 1880/3080 · 2878/4277 | 1933/3286 · 3044/7992 |

A thread's first log call in microseconds (`benchmarks/first_log`): the call sets up the thread's queue. 50 processes
for each column; the median over all threads.

| Logger | 1 thread | 4 threads | 16 threads | A later thread's first log |
|--------|----------|-----------|------------|----------------------------|
| bte | 63.5 | 30.4 | 84.5 | 6.9 |
| Quill v14.0.0 | 819.1 | 937.5 | 1290.5 | 73.7 |
| Quill v13.0.0 | 1947.9 | 2053.6 | 2330.6 | 74.7 |
| fmtlog | 367.3 | 496.3 | 964.5 | 173.3 |

Code size of a call site (`benchmarks/call_site_size`, the `call_site_size` target): each line in a function of its
own, compiled for Release with no security cookie, stack protector or control-flow guard. Each cell: bytes / conditional
branches / functions it can call, each counted once. bte's one call is taken only when the queue has no room (and, for
the `std::string`, the copy); spdlog formats the line on the calling thread, in the function it calls.

| Logger | int, int, double | int, int, std::string | int, int, literal |
|---|---|---|---|
| bte | 151 / 1 / 1 | 61 / 1 / 1 | 164 / 1 / 1 |
| Quill v14.0.0 | 296 / 6 / 2 | 462 / 9 / 4 | 730 / 13 / 9 |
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
