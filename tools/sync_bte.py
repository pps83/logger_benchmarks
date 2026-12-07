#!/usr/bin/env python3
"""Copy backtest-engine's logger and its tests into bte/ from a backtest-engine checkout: whole files unchanged, and
of a few files only the parts the logger uses, as the rest needs the engine's code."""

from __future__ import annotations

import argparse
import re
import shutil
import sys
from pathlib import Path

# Every file of the logger and its tests; nothing in them includes a backtest-engine file not listed here
FILES = [
    "src/AsyncLog.cpp",
    "src/AsyncLog.h",
    "src/DestructionManager.cpp",
    "src/DestructionManager.h",
    "src/FmtArgs.h",
    "src/FormatBase.h",
    "src/GetProcAddr.cpp",
    "src/GetProcAddr.h",
    "src/LogRecord.h",
    "src/LogRecordFmt.h",
    "src/SyncLog.cpp",
    "src/SyncLog.h",
    "src/UninitializedMemoryHacks.h",
    "src/date.h",
    "src/debug.h",
    "src/format.cpp",
    "src/format.h",
    "src/libdivide.h",
    "src/log.cpp",
    "src/log.h",
    "src/logfmt.cpp",
    "src/logfmt.h",
    "src/random.cpp",
    "src/random.h",
    "src/sysutil.cpp",
    "src/sysutil.h",
    "src/time.cpp",
    "src/time_tsc.cpp",
    "src/test/LogCallSiteCheck.cmake",
    "src/test/LogCallSites.cpp",
    "src/test/LogCrashTest.cpp",
    "src/test/LogEarlyInit.cpp",
    "src/test/TestFile.h",
]

# Made of the given lines, then each named piece of the file: the whole date.cpp needs the engine's util.h
KEEP = {
    "src/date.cpp": (
        ['#include "date.h"', "#include <assert.h>", "#include <time.h>"],
        ["monthDaysCumulative", "gmtime_x_days", "gmtime_x", "mkgmtime", "localTimeOffset", "putTwoDigits",
         "formatDateTimeMs"],
    ),
}

# The file without the named pieces: LogTest's benchmark needs the engine's bench.h
DROP = {
    "src/test/LogTest.cpp": ['#include "bench.h"', "writeKeptPrefixes", "writePlainPrefixes",
                             "TEST(LogLinePrefixTest, Speed)"],
}


def names(line: str, name: str) -> bool:
    """Whether a top-level line declares `name`, or is `name` itself, as an #include is."""
    if line == name:
        return True
    if not line or line[0] in " \t/#}":
        return False
    if not name[-1].isalnum():
        return name in line
    return re.search(r"\b" + re.escape(name) + r"\s*[\[(]", line) is not None


def piece(lines: list[str], name: str) -> tuple[int, int]:
    """The lines [first, end) of the first top-level declaration of `name`, with the comment lines right above it."""
    for start, line in enumerate(lines):
        if not names(line, name):
            continue
        end = start + 1
        if not line.endswith(";") and not line.startswith("#"):
            while lines[end] not in ("}", "};"):
                end += 1
            end += 1
        while start > 0 and lines[start - 1].startswith("//"):
            start -= 1
        return start, end
    raise LookupError(name)


def read_lines(path: Path) -> tuple[list[str], str]:
    text = path.read_bytes().decode("utf-8")
    return text.splitlines(), "\r\n" if "\r\n" in text else "\n"


def keep(path: Path, head: list[str], pieces: list[str]) -> str:
    lines, newline = read_lines(path)
    spans = sorted(piece(lines, name) for name in pieces)
    out = ["// Only the parts of backtest-engine's " + path.name + " that the logger uses (tools/sync_bte.py)", *head]
    for start, end in spans:
        out += ["", *lines[start:end]]
    return newline.join(out) + newline


def drop(path: Path, pieces: list[str]) -> str:
    lines, newline = read_lines(path)
    for name in pieces:
        start, end = piece(lines, name)
        # The blank line that separated the piece from the code below it goes with it
        if end < len(lines) and lines[end] == "" and (start == 0 or lines[start - 1] == ""):
            end += 1
        del lines[start:end]
    return newline.join(lines) + newline


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bte", type=Path, help="the backtest-engine checkout to copy from")
    args = parser.parse_args()

    source = args.bte.resolve()
    destination = Path(__file__).resolve().parents[1] / "bte"
    every = [*FILES, *KEEP, *DROP]
    missing = [name for name in every if not (source / name).is_file()]
    if missing:
        print("not in " + str(source) + ": " + ", ".join(missing), file=sys.stderr)
        return 1
    for name in every:
        (destination / name).parent.mkdir(parents=True, exist_ok=True)
    for name in FILES:
        shutil.copyfile(source / name, destination / name)
    for name, (head, pieces) in KEEP.items():
        (destination / name).write_bytes(keep(source / name, head, pieces).encode("utf-8"))
    for name, pieces in DROP.items():
        (destination / name).write_bytes(drop(source / name, pieces).encode("utf-8"))
    print(f"copied {len(every)} files from {source} to {destination}, {len(KEEP) + len(DROP)} of them in part")
    return 0


if __name__ == "__main__":
    sys.exit(main())
