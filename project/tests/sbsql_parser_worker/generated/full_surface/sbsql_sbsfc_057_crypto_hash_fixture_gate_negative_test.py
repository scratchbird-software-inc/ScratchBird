#!/usr/bin/env python3
# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0

"""Negative self-test for sbsql_sbsfc_057_crypto_hash_fixture_gate.py (one code per surface).

The gate reads three files below ``--repo-root`` (the surface registry, the function seed registry and the
SBSFC-057 fixture CSV). This test builds a small root that links the first two and holds a COPY of the fixture CSV,
then feeds the gate deliberately malformed fixtures and asserts the gate FAILS and names the broken fixture. The
unmutated copy must PASS (so a failure is caused by the mutation, not by the harness). Every case asserts that it
really changed the CSV."""

from __future__ import annotations

import csv
import io
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve()
ROOT = HERE.parents[5]
GATE = HERE.with_name("sbsql_sbsfc_057_crypto_hash_fixture_gate.py")
FIXTURES = "project/tests/sbsql_parser_worker/generated/full_surface/SBSFC_057_CRYPTO_HASH_FIXTURES.csv"
LINKED = (
    "public_input_snapshot/SBSQL_SURFACE_REGISTRY.csv",
    "project/src/engine/functions/registry/function_seed_registry.cpp",
)

ARGON2 = "SBSQL-697D0080DA8E"
BCRYPT = "SBSQL-DEAE160F496C"
BLAKE3 = "SBSQL-EDA08840598E"
CRYPT = "SBSQL-38360AA175AA"
CRYPT_SALT = "SBSQL-46DCE02DBE41"
SCRYPT = "SBSQL-C8996122850A"

CODES = {
    ARGON2: "CRYPTO.PASSWORD.ARGON2_PROVIDER_UNAVAILABLE",
    BCRYPT: "CRYPTO.PASSWORD.BCRYPT_PROVIDER_UNAVAILABLE",
    CRYPT: "CRYPTO.PASSWORD.CRYPT_PROVIDER_UNAVAILABLE",
    CRYPT_SALT: "CRYPTO.PASSWORD.CRYPT_PROVIDER_UNAVAILABLE",
}


def load_rows(text: str) -> tuple[list[str], list[dict[str, str]]]:
    # four notes cells carry unquoted commas (extra trailing fields, present at HEAD): keep them so the copy stays faithful
    reader = csv.DictReader(io.StringIO(text, newline=""), restkey="_extra")
    rows = list(reader)
    return list(reader.fieldnames or []), rows


def dump_rows(fields: list[str], rows: list[dict[str, str]]) -> str:
    out = io.StringIO(newline="")
    writer = csv.writer(out, lineterminator="\n")
    writer.writerow(fields)
    for row in rows:
        writer.writerow([row[f] for f in fields] + list(row.get("_extra", [])))
    return out.getvalue()


class FixtureGateNegativeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="sb_crypto_fixture_selftest_"))
        cls.fields, cls.rows = load_rows((ROOT / FIXTURES).read_text(encoding="utf-8"))
        cls.count = 0

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_gate(self, rows: list[dict[str, str]]) -> subprocess.CompletedProcess[str]:
        type(self).count += 1
        root = self.tmp / f"r{self.count}"
        for rel in LINKED:
            target = root / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            os.symlink(ROOT / rel, target)
        csv_path = root / FIXTURES
        csv_path.parent.mkdir(parents=True, exist_ok=True)
        csv_path.write_text(dump_rows(self.fields, rows), encoding="utf-8")
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", LC_ALL="C", TZ="UTC")
        return subprocess.run([sys.executable, "-B", str(GATE), "--repo-root", str(root)],
                              env=env, capture_output=True, text=True, timeout=120)

    def mutated(self, edit) -> list[dict[str, str]]:
        rows = [dict(r) for r in self.rows]
        edit(rows)
        self.assertNotEqual(rows, self.rows, "a malformed-fixture case did not mutate the CSV")
        return rows

    def assert_fails(self, rows: list[dict[str, str]], needle: str) -> None:
        result = self.run_gate(rows)
        self.assertNotEqual(0, result.returncode, "the gate passed a malformed fixture CSV")
        self.assertIn(needle, result.stderr)

    def of(self, rows: list[dict[str, str]], surface_id: str) -> list[dict[str, str]]:
        found = [r for r in rows if r["surface_id"] == surface_id]
        self.assertTrue(found, surface_id)
        return found

    def test_the_real_csv_passes(self):
        result = self.run_gate([dict(r) for r in self.rows])
        self.assertEqual(0, result.returncode, result.stderr[-800:])
        # the real CSV pins one code per surface: the harness expectations must match what the gate accepts
        for surface_id, code in CODES.items():
            got = [r for r in self.rows if r["surface_id"] == surface_id]
            self.assertTrue(got and all(r["case_kind"] == "dependency_unavailable" and r["expected_diagnostic_code"] == code for r in got), surface_id)
        blake3 = [r for r in self.rows if r["surface_id"] == BLAKE3]
        self.assertTrue(blake3 and all(r["case_kind"] == "positive" and not r["expected_diagnostic_code"] for r in blake3))

    def test_wrong_code_for_a_surface_fails(self):
        for surface_id in CODES:
            for wrong in sorted(set(CODES.values()) - {CODES[surface_id]}) + ["SB_DIAG_FUNCTION_DEPENDENCY_UNAVAILABLE", ""]:
                with self.subTest(surface=surface_id, wrong=wrong):
                    def edit(rows, surface_id=surface_id, wrong=wrong):
                        for r in self.of(rows, surface_id):
                            r["expected_diagnostic_code"] = wrong
                    self.assert_fails(self.mutated(edit), f"dependency_unavailable must declare {CODES[surface_id]}")

    def test_blake3_declared_dependency_unavailable_fails(self):
        for code in ("SB_DIAG_FUNCTION_DEPENDENCY_UNAVAILABLE", "CRYPTO.PASSWORD.CRYPT_PROVIDER_UNAVAILABLE"):
            with self.subTest(code=code):
                def edit(rows, code=code):
                    for r in self.of(rows, BLAKE3):
                        r["case_kind"] = "dependency_unavailable"
                        r["expected_diagnostic_code"] = code
                self.assert_fails(self.mutated(edit), "dependency_unavailable is not expected for SBSQL-EDA08840598E")

    def test_blake3_declared_refusal_or_with_a_diagnostic_fails(self):
        def refusal(rows):
            for r in self.of(rows, BLAKE3):
                r["case_kind"] = "refusal"
                r["expected_diagnostic_code"] = "CRYPTO.PGP.PROFILE_UNAVAILABLE"
        self.assert_fails(self.mutated(refusal), "refusal is not expected for SBSQL-EDA08840598E")

        def diag(rows):
            self.of(rows, BLAKE3)[0]["expected_diagnostic_code"] = "SB_DIAG_FUNCTION_DEPENDENCY_UNAVAILABLE"
        self.assert_fails(self.mutated(diag), "positive fixture must not declare diagnostic")

    def test_a_provider_surface_declared_positive_fails(self):
        for surface_id in CODES:
            with self.subTest(surface=surface_id):
                def edit(rows, surface_id=surface_id):
                    for r in self.of(rows, surface_id):
                        r["case_kind"] = "positive"
                        r["expected_diagnostic_code"] = ""
                        r["expected_result_json"] = '"00"'
                        r["expected_result_descriptor"] = "binary"
                self.assert_fails(self.mutated(edit), "dependency-gated surface must use dependency_unavailable case_kind")

    def test_a_code_on_a_surface_that_may_not_declare_it_fails(self):
        def edit(rows):
            r = self.of(rows, SCRYPT)[0]
            r["case_kind"] = "dependency_unavailable"
            r["expected_diagnostic_code"] = CODES[ARGON2]
        self.assert_fails(self.mutated(edit), "dependency_unavailable is not expected for SBSQL-C8996122850A")

    def test_a_missing_surface_fixture_fails(self):
        for surface_id in (*CODES, BLAKE3):
            with self.subTest(surface=surface_id):
                def edit(rows, surface_id=surface_id):
                    rows[:] = [r for r in rows if r["surface_id"] != surface_id]
                self.assert_fails(self.mutated(edit), f"{surface_id}: missing SBSFC-057 fixture")

    def test_the_other_specific_codes_are_still_enforced(self):
        # unchanged by the one-code-per-surface tightening, pinned here so a refactor cannot drop them
        cases = (
            ("SBSFC057-pgp-sym-encrypt", "refusal", "CRYPTO.PGP.INVALID_KEY", "refusal must declare CRYPTO.PGP.PROFILE_UNAVAILABLE"),
            ("SBSFC057-dearmor-invalid", "invalid_input", "SB_DIAG_FUNCTION_INVALID_INPUT", "invalid_input must declare CRYPTO.ARMOR.INVALID_INPUT"),
        )
        for fixture_id, kind, wrong, needle in cases:
            with self.subTest(fixture=fixture_id):
                def edit(rows, fixture_id=fixture_id, kind=kind, wrong=wrong):
                    hit = [r for r in rows if r["fixture_id"] == fixture_id]
                    self.assertEqual(1, len(hit))
                    self.assertEqual(kind, hit[0]["case_kind"])
                    hit[0]["expected_diagnostic_code"] = wrong
                self.assert_fails(self.mutated(edit), needle)


if __name__ == "__main__":
    unittest.main()
