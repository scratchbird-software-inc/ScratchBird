#!/usr/bin/env python3
# Copyright (c) 2026 ScratchBird Software Inc.
# SPDX-License-Identifier: MPL-2.0
"""ctest_tmp_hygiene_gate: no NEW hard-coded /tmp path in a test source.

Why: /tmp is a RAM-backed 16 GB tmpfs on the development machine. A full ctest
run once filled it and produced 1,133 false failures.  cmake/CTestPolicy.cmake
exports TMPDIR=<SB_CTEST_TMPDIR> (on disk) to every test, which redirects
everything that asks the platform for a temp directory
(std::filesystem::temp_directory_path, Python tempfile, mktemp).  A literal
"/tmp/..." in a source ignores TMPDIR, so it is reviewed:

  * a tracked source file that contains a hard-coded /tmp (or /var/tmp) path and
    is not on tests/coverage/ctest_tmp_allowlist.json  -> FAIL
  * an allow-listed file that now has MORE such paths than recorded -> FAIL
  * an allow-list entry whose file has none left, or no longer exists -> FAIL
    (stale: delete the entry; the allow-list may only shrink)
  * an entry without category and reason -> FAIL

Fix a finding by deriving the path from the temp directory (TMPDIR /
std::filesystem::temp_directory_path() / tempfile.gettempdir()), or, only when a
test genuinely needs the RAM-backed tmpfs, add an entry with a real reason.

--mode generate rewrites the allow-list from the current tree (review the diff).
"""
import argparse, json, os, re, subprocess, sys

CODE_EXT = re.compile(r'(\.(py|sh|cpp|cc|c|hpp|h|cmake|js|mjs|ts|go|rs|java|rb|php|cs|pl)|(^|/)CMakeLists\.txt)$')
ROOTS = ('tests/', 'tools/', 'drivers/', 'src/', 'examples/', 'ai/', 'cmake/', 'cloud/')
SKIP = ('/fixtures/', '/generated/', '/node_modules/', '/third_party/', 'tests/coverage/',
        'tools/maintenance/', 'tools/ci/ctest_tmp_hygiene_gate.py', 'tests/benchmarks/legacy_execution_plan_10')
HIT = re.compile(r'(?<![\w.$}-])/(?:var/)?tmp(?![\w-])')
CATEGORIES = {'mkdtemp_template', 'allowed_root_list', 'fixed_path_or_literal', 'needs_ram_tmpfs'}
REASON = {
    'mkdtemp_template': 'mkdtemp/mktemp template under a literal /tmp; unique per run and removed by the test, but not redirected by TMPDIR (inventoried 2026-11-30, redirect pending owner question on a shared helper)',
    'allowed_root_list': 'adds /tmp to a list of permitted roots for OwnedTestRuntime-style fixtures; the created directory is under the test TMPDIR when it is given first (inventoried 2026-11-30)',
    'fixed_path_or_literal': 'fixed or literal /tmp path (database/socket name or a string used in an assertion/redaction check); inventoried 2026-11-30, not individually reviewed, redirect pending owner question',
    'needs_ram_tmpfs': 'test intentionally needs the RAM-backed tmpfs',
}


def tracked(root):
    out = subprocess.run(['git', 'ls-files', '-co', '--exclude-standard'], cwd=root, capture_output=True, text=True, check=True).stdout.split('\n')
    # `git ls-files` is relative to cwd (project/): fine, the gate is project-relative.
    return [f for f in out if f and CODE_EXT.search(f) and f.startswith(ROOTS)
            and not any(s in '/' + f or f.startswith(s) for s in SKIP)]


def scan(root):
    res = {}
    for f in tracked(root):
        try:
            lines = open(os.path.join(root, f), errors='replace').read().split('\n')
        except OSError:
            continue
        hits = [l for l in lines if HIT.search(l)]
        n = sum(len(HIT.findall(l)) for l in hits)
        if n:
            if all('XXXXXX' in l for l in hits):
                cat = 'mkdtemp_template'
            elif all(re.search(r'roots\s*\+?=|candidates\s*\+?=|parent\s*=', l) for l in hits):
                cat = 'allowed_root_list'
            else:
                cat = 'fixed_path_or_literal'
            res[f] = (n, cat)
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--project-root', required=True)
    ap.add_argument('--allowlist', required=True)
    ap.add_argument('--mode', choices=('check', 'generate'), default='check')
    a = ap.parse_args()
    found = scan(a.project_root)
    if a.mode == 'generate':
        old = {}
        if os.path.exists(a.allowlist):
            old = {e['path']: e for e in json.load(open(a.allowlist)).get('entries', [])}
        entries = []
        for f, (n, cat) in sorted(found.items()):
            e = old.get(f, {})
            entries.append({'path': f, 'max_count': n,
                            'category': e.get('category', cat), 'reason': e.get('reason', REASON[cat])})
        json.dump({'schema': 1, 'entries': entries}, open(a.allowlist, 'w'), indent=1)
        open(a.allowlist, 'a').write('\n')
        print(f'generated {a.allowlist}: {len(entries)} files')
        return 0
    allow = {e.get('path'): e for e in json.load(open(a.allowlist)).get('entries', [])}
    errors = []
    for f, (n, cat) in sorted(found.items()):
        e = allow.get(f)
        if not e:
            errors.append(f'hard-coded /tmp path not on the allow-list ({n}x): {f}')
        elif n > e.get('max_count', 0):
            errors.append(f'more hard-coded /tmp paths than allowed: {f} has {n}, allow-list says {e.get("max_count")}')
    for p, e in sorted(allow.items()):
        if e.get('category') not in CATEGORIES or not e.get('reason') or not isinstance(e.get('max_count'), int):
            errors.append(f'malformed allow-list entry: {p}')
        elif not os.path.exists(os.path.join(a.project_root, p)):
            errors.append(f'stale allow-list entry, file is gone: {p}')
        elif p not in found:
            errors.append(f'stale allow-list entry, no hard-coded /tmp left: {p} (delete the entry)')
    for e in errors[:200]:
        print(e)
    print(f'ctest_tmp_hygiene_gate={"fail" if errors else "pass"} errors={len(errors)} files_with_tmp={len(found)} allowlisted={len(allow)}')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
