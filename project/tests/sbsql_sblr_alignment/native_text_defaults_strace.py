#!/usr/bin/env python3
# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0
"""SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS_STRACE (text-defaults slice 1, owner decisions 2026-12-02 Q2).

The served text-defaults child (native_text_defaults_test, mode "serve", scenario "bound") run under strace -f at one page size.
The child marks the native text resource reader's phase with two failing access() calls (/sb_text_reader_begin and
/sb_text_reader_end), so the trace itself delimits the reads. Asserts:
  - the child reports TEXT_DEFAULTS_OK;
  - BETWEEN the markers (every resolve, lookup, precedence and refusal case of the reader) the process makes NO open, openat,
    creat, access (the markers themselves aside), stat or readlink syscall of any kind (the reader opens no file: no second
    open of the data file, no pack, no side file) and NO read-class or write-class syscall on a descriptor opened on the data
    file (the reader answers from memory the open captured);
  - for the whole run: no syscall names an initial-resource-pack path (the open never reads the resource pack: the defaults come
    from the file's own rows), no ".sb." path, and the directory is byte-identical afterwards except for what the open itself
    writes (checked by the other strace tests; here only: no file is created or removed).
Control: the script also asserts that at least one openat of the data file and one read-class syscall on it exist OUTSIDE the
markers (the open's own), so an empty or blind trace cannot pass.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from native_serving_strace import SIZES, WRITE_CALLS, data_descriptors, fail, merge_split_lines  # noqa: E402

READ_CALLS = r'(?:pread64|read|readv|preadv|preadv2)'
OPENISH = re.compile(r'\b(open|openat|openat2|creat|access|faccessat|faccessat2|stat|lstat|newfstatat|statx|readlink|readlinkat)\(')


def field(text, key):
    match = re.search(r'\b' + key + r'=([0-9a-f]+)', text)
    return match.group(1) if match else ""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--test-bin", required=True)
    parser.add_argument("--size", type=int, choices=SIZES)
    args = parser.parse_args()
    if shutil.which("strace") is None:
        fail("strace is required")
    work = tempfile.mkdtemp(prefix="sb_native_text_defaults_strace_")
    try:
        for size in ((args.size,) if args.size else SIZES):
            directory = os.path.join(work, f"d{size}")
            os.mkdir(directory)
            path = os.path.join(directory, "text.sdb")
            created = subprocess.run([args.test_bin, "create", path, str(size)], capture_output=True, text=True, timeout=600)
            if created.returncode != 0 or not created.stdout.startswith("CREATED "):
                fail(f"create {size}: {created.stdout[-500:]} {created.stderr[-2000:]}")
            before = sorted(os.listdir(directory))
            log = os.path.join(work, f"reader-{size}.strace")
            command = ["strace", "-f", "-qq", "-s", "256", "-o", log, args.test_bin, "serve", path, "bound",
                       field(created.stdout, "database"), field(created.stdout, "bootstrap"), str(size)]
            ran = subprocess.run(command, capture_output=True, text=True, timeout=1500)
            if ran.returncode != 0 or "TEXT_DEFAULTS_OK" not in ran.stdout:
                fail(f"{size}: exit {ran.returncode}: {ran.stdout[-800:]} {ran.stderr[-2000:]}")
            with open(log, encoding="utf-8", errors="replace") as handle:
                lines = merge_split_lines(handle.readlines())
            begin = [i for i, line in enumerate(lines) if "/sb_text_reader_begin" in line]
            end = [i for i, line in enumerate(lines) if "/sb_text_reader_end" in line]
            if len(begin) != 1 or len(end) != 1 or begin[0] >= end[0]:
                fail(f"{size}: the reader phase markers are not found exactly once and in order: {begin} {end}")
            inside = lines[begin[0] + 1:end[0]]
            offenders = [line.strip() for line in inside if OPENISH.search(line)]
            if offenders:
                fail(f"{size}: {len(offenders)} open/stat-class syscalls inside the reader phase, first: {offenders[0]}")
            spans = data_descriptors(lines, path)
            if not spans:
                fail(f"{size}: no open of the data file was traced (an empty trace cannot pass)")
            writes_inside = []
            reads_inside = []
            writes_outside = 0
            reads_outside = 0
            opens_outside = sum(1 for line in lines if path in line and re.search(r'\bopenat?\(', line))
            for index, line in enumerate(lines):
                match = re.search(r'\b' + WRITE_CALLS + r'\((\d+)', line)
                if match and spans.covers(index):
                    if begin[0] < index < end[0]:
                        writes_inside.append(line.strip())
                    else:
                        writes_outside += 1
                match = re.search(r'\b' + READ_CALLS + r'\((\d+)', line)
                if match and spans.covers(index):
                    if begin[0] < index < end[0]:
                        reads_inside.append(line.strip())
                    else:
                        reads_outside += 1
            if writes_inside:
                fail(f"{size}: {len(writes_inside)} write-class syscalls on the data file inside the reader phase, first: {writes_inside[0]}")
            if reads_inside:
                fail(f"{size}: {len(reads_inside)} read-class syscalls on the data file inside the reader phase, first: {reads_inside[0]}")
            if opens_outside < 1 or reads_outside < 1:
                fail(f"{size}: the detector saw {opens_outside} opens and {reads_outside} reads of the data file outside the reader phase; the open's own must be visible")
            pack = [line.strip() for line in lines if "initial-resource-pack" in line]
            if pack:
                fail(f"{size}: {len(pack)} syscalls name the resource pack during the serve, first: {pack[0]}")
            sb_lines = [line for line in lines if ".sb." in line]
            if sb_lines:
                fail(f"{size}: {len(sb_lines)} syscalls name a .sb. path, first: {sb_lines[0].strip()}")
            if sorted(os.listdir(directory)) != before:
                fail(f"{size}: the directory's file set changed")
            print(f"native_text_defaults_strace {size}: TEXT_DEFAULTS_OK; reader phase {len(inside)} syscalls, 0 open/stat-class, 0 reads and 0 "
                  f"writes on the data file ({opens_outside} opens, {reads_outside} reads and {writes_outside} writes of the open itself outside "
                  f"it); no resource-pack path; no .sb. path; {len(lines)} syscalls traced")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
