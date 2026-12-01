# Tests

Implementation tests, conformance tests, compatibility tests, fault-injection
tests, performance tests, and fixtures live here.

## Behavioral test taxonomy

CTest names and labels describe behavior that the test itself executes:

- `fuzz`: generated or mutated inputs are executed against a target;
- `fault_injection`: a runtime fault is actually injected;
- `crash_reopen`: a process is terminated and durable state is reopened;
- `soak`: a workload executes for a sustained duration or iteration budget.

Tests that only read source files, require tokens, hash artifacts, or inventory
coverage use exactly one of `repository_policy`, `source_contract`, or
`evidence_inventory`, plus `source_token_check` and `non_behavioral`. They do
not carry `fuzz`, `fault_injection`, `crash_reopen`, `soak`, or sanitizer
qualification labels. Their filenames and output schemas must state that they
do not execute the stronger behavior. Directory placement indicates the
subject being inventoried, not proof that every file in that directory is
behavioral.

Evidence is reported in descending order of strength: runtime observable
behavior, durable/reopen verification, process-level verification,
model/property testing, static contract checks, then source-token checks. See
`../docs/testing/EVIDENCE_REPORTING.md` for the reporting and promotion rules.

## Running the tests: ctest is the authority

Owner direction 2026-12-10: all tests are in ctest, so a regression cannot hide
behind an unregistered test. There is ONE verification configuration, the
preset `linux-ctest-complete` (Ninja, Release, every option set the owner's
Linux build uses, plus `SB_BUILD_NON_ENGINE_GATES=ON`). `ctest` in that build
directory is the authority: a result from any other configuration is a subset.

```text
cmake --preset linux-ctest-complete            # build/linux-ctest-complete
cmake --build --preset linux-ctest-complete    # ninja -j4
ctest --preset linux-ctest-complete            # everything, -j5, output on failure
tools/ci/run_complete_ctest.sh <build-dir> <out-dir> 5   # same, in two halves,
                                               # writes complete-baseline.failed
```

Subsets keep the same registration (labels, not separate lists):

```text
ctest --test-dir <build> -N                    # the inventory (what would run)
ctest --test-dir <build> -L python_gate -j5    # also: cmake_gate, shell_gate, cxx_test
ctest --test-dir <build> -LE nested_build -j5  # skip the full nested engine builds
ctest --test-dir <build> -L nested_build       # only those (hours; serialised)
ctest --test-dir <build> -R <regex>            # by name
```

Every test carries a class label (`python_gate`, `cmake_gate`, `shell_gate`,
`cxx_test`) and an explicit `TIMEOUT` (an existing value is never changed; a
test without one gets 1500 s, the nested-build gates 3600 s). Both come from
`cmake/CTestPolicy.cmake`, applied to every test at the end of configure.

**Python.** The gates import PyYAML. The preset pins
`-DPython3_EXECUTABLE=/usr/bin/python3`, and configure FAILS, naming the
interpreter, when the selected Python cannot `import yaml`.

**Temporary files.** `/tmp` is a RAM-backed tmpfs and a full one invalidates a
run (a previous run filled 16 GB and produced 1,133 false failures). Every test
runs with `TMPDIR=$SB_CTEST_TMPDIR` (default `/var/tmp/sbct-<hash of the build
directory>`: on disk, and SHORT because tests bind AF_UNIX sockets below it) and
`PYTHONDONTWRITEBYTECODE=1`. Disk is much slower for fsync-bound durable-I/O
tests (one measured 0.09 s on `/tmp`, 41 s on the encrypted disk), so the three
whose explicit TIMEOUT was calibrated on tmpfs keep `/tmp`
(`SB_CTEST_RAM_TMPFS_TESTS` in `cmake/CTestPolicy.cmake`).
Tests that ask the platform for a temp directory follow it automatically; the
fixed roots of `tests/reference_regression` (`sbrpr-*`) and
`tests/parser_family_isolation` (`sb_fbi_*`) are derived from
`SB_CTEST_TMPDIR`. `ctest_tmp_hygiene_gate` fails on a hard-coded `/tmp` in a
source that is not on `tests/coverage/ctest_tmp_allowlist.json` (the list may
only shrink; an entry needs a category and a reason). Wipe
`$SB_CTEST_TMPDIR` between large runs; `run_complete_ctest.sh` does.

**Nothing may be left unregistered.** `tests/coverage/` holds the coverage
manifest:

- `ctest_coverage_manifest.json` and `ctest_test_classes.cmake` are GENERATED
  (`tools/ci/ctest_coverage_gate.py --mode generate`); never edit by hand.
- `ctest_coverage_exclusions.json` is the reviewed list of test-like files that
  are deliberately not run by this configuration (category, reason and owner
  question per entry; categories `needs_toolchain`, `non_linux`, `network`,
  `legacy_artifact`, `helper_not_a_test`, `owner_decision_pending`,
  `dead_registration`). `ctest_excluded_*` are DISABLED placeholders so the
  excluded groups appear in `ctest -N` and in every run's "Not Run" list.
- `ctest_coverage_manifest_gate` fails when a test-like file is neither covered
  by a registered test nor on that list, when the registered set differs from
  the manifest, or when an exclusion is malformed or stale.

To add a test: register it in the CMake file of its directory with `add_test`
(give it a `LABELS` entry and, if it can run long, a `TIMEOUT`), reconfigure,
run `tools/ci/ctest_coverage_gate.py --mode generate`, review the manifest
diff, and commit the manifest with the test. Never leave a test file in the
tree unregistered; if it truly cannot run on this configuration, add an
exclusion entry with a real reason instead. Never delete or weaken a failing
test to make the run green.
