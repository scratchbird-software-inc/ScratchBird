#!/usr/bin/env python3
# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0
"""SEARCH_KEY: SB_STRUCTURE_PROOF_R0_SINGLE_FILE_STRACE (structure-proof ladder rung 0, R0.2, owner 2026-12-01).

The helper-level single-file assert (NativeProofFixture::AssertSingleFile) compares directory listings; this
gate adds the syscall view: the whole rung-0 proof (create at S, open discovery, serving open in a child, the
mutation copies) is run under `strace -f`, and every path the processes CREATED or opened for WRITING must be
accounted for:
  * inside the fixture directory ("sb-proof-r0_create_reopen-<S>-XXXXXX" under TMPDIR) the only names are the
    database file proof.sdb and the proof's own mutation copies (listed in COPIES);
  * no path argument of any non-data syscall (reads included) names ".sb." (the legacy side-file families), ".sbobs", "publish",
    "journal", ".lock" or ".pid"; creation is followed through open(at) for write, O_TMPFILE, creat, mkdir, rename, link, symlink, mknod;
  * outside the fixture directory only a short allow-list of non-data targets (/dev/null, /dev/tty, /proc,
    /dev/shm anonymous, the strace/loader caches) may be opened for writing.
The proof itself must exit 0: when the production create refuses the size (4096 today) the proof is RED with the
engine's refusal code and this gate reports that same cause rather than passing on a shorter file set.
Skipped is never reported: without strace the gate FAILS (the same rule as the other strace gates).
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sbsql_sblr_alignment"))
from strace_attribution import merge_split_lines  # noqa: E402

COPIES = {"proof.sdb", "bad_magic.sdb", "bad_digest.sdb", "wrong_size.sdb", "unregistered_size.sdb",
          "bad_root_dir.sdb", "short_by_100.sdb", "short_page_zero.sdb"}
FORBIDDEN = (".sb.", ".sbobs", "publish", "journal", ".lock", ".pid")
WRITE_OPEN = re.compile(r'\bopen(?:at2?)?\([^"]*"([^"]+)"[^)]*\b(O_WRONLY|O_RDWR|O_CREAT|O_TRUNC|O_TMPFILE)')
LINK = re.compile(r'\b(?:link|linkat|symlink|symlinkat|mknod|mknodat)\([^"]*"([^"]+)"(?:[^"]*"([^"]+)")?')
# Data-moving syscalls carry arbitrary program text in their quoted arguments, never a path.
DATA_CALLS = ('write(', 'writev(', 'pwrite64(', 'pwritev(', 'read(', 'readv(', 'pread64(', 'sendto(', 'recvfrom(', 'sendmsg(', 'recvmsg(')
ANY_QUOTED = re.compile(r'"((?:[^"\\]|\\.)*)"')
CREAT = re.compile(r'\bcreat\("([^"]+)"')
MKDIR = re.compile(r'\bmkdir(?:at)?\([^"]*"([^"]+)"')
RENAME = re.compile(r'\brename(?:at2?)?\([^"]*"([^"]+)"[^"]*"([^"]+)"')
UNLINK = re.compile(r'\b(?:unlink|unlinkat|rmdir)\([^"]*"([^"]+)"')
# strace -y prints the directory descriptor's path: `openat(5</dir>, "rel", ...)` and `openat(AT_FDCWD</cwd>, "rel", ...)`.
DIRFD = re.compile(r'\b(\w+at2?)\((?:AT_FDCWD|\d+)<([^>]*)>, "([^"/][^"]*)"')
OUTSIDE_OK = re.compile(r'^(/dev/(null|tty|zero|urandom|shm/.*)|/proc/.*|/sys/.*)$')


def fail(message):
    print("FAIL " + message)
    sys.exit(1)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--page-size", type=int, required=True)
    parser.add_argument("--proof-bin", required=True)
    parser.add_argument("--serving-bin", required=True)
    args = parser.parse_args()
    if shutil.which("strace") is None:
        fail("strace is required (the gate is never skipped)")
    work = tempfile.mkdtemp(prefix="sb_r0_strace_")
    try:
        log = os.path.join(work, "proof.strace")
        run = subprocess.run(["strace", "-f", "-y", "-qq", "-s", "256", "-o", log, args.proof_bin, "--page-size", str(args.page_size),
                              "--serving-bin", args.serving_bin], capture_output=True, text=True, timeout=1500)
        with open(log, encoding="utf-8", errors="replace") as handle:
            lines = merge_split_lines(handle.readlines())
        prefix = re.compile(r'/sb-proof-r0_create_reopen-%d-[A-Za-z0-9]{6}(/[^"]*)?$' % args.page_size)
        written, outside, forbidden = set(), set(), []
        for line in lines:
            line = DIRFD.sub(lambda m: '%s(AT_FDCWD, "%s/%s"' % (m.group(1), m.group(2), m.group(3)), line)
            if line.rstrip().endswith("= -1 ENOENT (No such file or directory)") and "O_CREAT" not in line:
                continue
            paths = []
            # A side-file family name in ANY path argument of ANY non-data syscall (open for read included), as
            # native_serving_strace.py rejects ".sb." in any syscall.
            if not re.match(r'^\s*(?:\[pid\s+\d+\]\s+|\d+\s+)?(?:%s)' % '|'.join(re.escape(c) for c in DATA_CALLS), line):
                for quoted in ANY_QUOTED.findall(line):
                    if '/' in quoted and any(token in quoted.lower() for token in FORBIDDEN):
                        forbidden.append((quoted, line.strip()))
            for pattern in (WRITE_OPEN, CREAT, MKDIR, UNLINK):
                found = pattern.search(line)
                if found:
                    paths.append(found.group(1))
            found = RENAME.search(line)
            if found:
                paths.extend(found.groups())
            found = LINK.search(line)
            if found:
                paths.extend(g for g in found.groups() if g)
            for path in paths:
                lowered = path.lower()
                if any(token in lowered for token in FORBIDDEN):
                    forbidden.append((path, line.strip()))
                match = prefix.search(path)
                if match:
                    written.add(os.path.basename(path) if match.group(1) else "<fixture-directory>")
                elif not OUTSIDE_OK.match(path):
                    outside.add(path)
        problems = []
        for path, line in forbidden:
            problems.append(f"a side-file family name appears: {path}")
        extra = sorted(name for name in written if name not in COPIES and name != "<fixture-directory>")
        if extra:
            problems.append(f"files created inside the fixture directory beyond the database file and the proof's mutation copies: {extra}")
        if outside:
            # TMPDIR itself (mkdtemp) and the test's own working files outside the fixture are not written by the engine,
            # but anything else opened for writing is reported.
            unaccounted = sorted(p for p in outside if not re.search(r'/sb-proof-r0_create_reopen-', p))
            if unaccounted:
                problems.append(f"paths opened for writing outside the fixture directory: {unaccounted[:10]}")
        if "proof.sdb" not in written and run.returncode == 0:
            problems.append("the database file proof.sdb was never created in the traced run")
        if run.returncode != 0:
            tail = [l for l in run.stdout.splitlines() if l.startswith(("R0.", "PROOF_RED", "FIRST_FAILING_LINE"))][:3]
            problems.append(f"the proof exited {run.returncode} (cause: {' | '.join(tail)})")
        if problems:
            for problem in problems:
                print("FAIL " + problem)
            sys.exit(1)
        print(f"PASS page_size={args.page_size} files created in the fixture directory: {sorted(written)}; no side-file name; outside writes: none")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
