#!/usr/bin/env bash
# Copyright (c) 2026 ScratchBird Software Inc.
# SPDX-License-Identifier: MPL-2.0
#
# Run the complete ctest set of the canonical configuration (preset
# linux-ctest-complete) in HALVES, wiping the disposable test directory
# (SB_CTEST_TMPDIR from the build cache, exported to every test as TMPDIR) between the halves, and
# record the sorted failed-test list, the not-run list and per-test timings.
#
# usage: run_complete_ctest.sh <build-dir> <out-dir> [jobs=5] [extra ctest args...]
#   out-dir receives: half1.junit.xml half2.junit.xml half*.log, results.tsv
#   (name, status, seconds), complete-baseline.failed, complete-baseline.notrun,
#   summary.txt.
# Extra ctest arguments (for example -LE nested_build, -L python_gate) apply to
# both halves; the halves split the SELECTED set, so subsets work too.
set -u
build=${1:?build dir}; out=${2:?out dir}; jobs=${3:-5}; shift 3 2>/dev/null || shift $#
mkdir -p "$out"
tmpdir=$(sed -n 's/^SB_CTEST_TMPDIR:PATH=//p' "$build/CMakeCache.txt")
[ -n "$tmpdir" ] || tmpdir="$build/ctest-tmp"

# -I indexes are the global test numbers shown by `ctest -N`, so the halves split
# the whole registered set; extra -L/-LE filters intersect with each half.
total=$(ctest --test-dir "$build" -N | sed -n 's/^Total Tests: //p')
half=$(( total / 2 ))
echo "total=$total half=$half jobs=$jobs" | tee "$out/summary.txt"

wipe() { mkdir -p "$tmpdir"; find "$tmpdir" -mindepth 1 -maxdepth 1 -exec rm -rf {} + 2>/dev/null || true; }

run_half() {  # name first last [extra ctest args...]
  local name=$1 first=$2 last=$3; shift 3
  df -h / | tee -a "$out/summary.txt"
  wipe
  ctest --test-dir "$build" -j"$jobs" --output-on-failure -I "$first,$last" \
        --output-junit "$out/$name.junit.xml" "$@" > "$out/$name.log" 2>&1
  echo "$name ctest exit=$?" | tee -a "$out/summary.txt"
  du -sh "$tmpdir" 2>/dev/null | tee -a "$out/summary.txt"
  wipe
}

run_half half1 1 "$half" "$@"
run_half half2 $(( half + 1 )) "$total" "$@"

python3 - "$out" <<'PY'
import sys, xml.etree.ElementTree as ET, os
out = sys.argv[1]
rows = []
for h in ('half1', 'half2'):
    p = os.path.join(out, h + '.junit.xml')
    if not os.path.exists(p):
        continue
    for tc in ET.parse(p).getroot().iter('testcase'):
        name = tc.get('name'); t = tc.get('time') or '0'
        st = 'passed'
        if tc.find('failure') is not None or tc.find('error') is not None:
            st = 'failed'
        elif tc.find('skipped') is not None or tc.get('status') in ('notrun', 'disabled'):
            st = 'notrun'
        rows.append((name, st, t))
open(os.path.join(out, 'results.tsv'), 'w').write(''.join('%s\t%s\t%s\n' % r for r in sorted(rows)))
failed = sorted(n for n, s, _ in rows if s == 'failed')
notrun = sorted(n for n, s, _ in rows if s == 'notrun')
open(os.path.join(out, 'complete-baseline.failed'), 'w').write(''.join(n + '\n' for n in failed))
open(os.path.join(out, 'complete-baseline.notrun'), 'w').write(''.join(n + '\n' for n in notrun))
line = 'registered_in_results=%d passed=%d failed=%d notrun=%d' % (
    len(rows), sum(1 for r in rows if r[1] == 'passed'), len(failed), len(notrun))
print(line); open(os.path.join(out, 'summary.txt'), 'a').write(line + '\n')
PY
