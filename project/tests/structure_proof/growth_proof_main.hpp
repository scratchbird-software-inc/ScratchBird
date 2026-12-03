// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
#pragma once
// Shared reporting scaffold of the proof_r0_growth_* proofs (growth steps S1-S3): the finding reporter and the closing single-file
// assertion every proof ends with ("only the database file exists").
#include "native_proof_fixture.hpp"

#include <cstdio>
#include <string>

namespace scratchbird::tests::growth {
struct Reporter {
  int failures = 0;
  std::string first_failure;
  void Report(const std::string& rung, const ProofFinding& finding) {
    for (const auto& note : finding.notes) std::printf("  note %s: %s\n", rung.c_str(), note.c_str());
    if (finding.ok) {
      std::printf("%s PASS\n", rung.c_str());
      return;
    }
    for (const auto& failure : finding.failures) {
      std::printf("%s FAIL %s\n", rung.c_str(), failure.c_str());
      if (first_failure.empty()) first_failure = rung + " " + failure;
      ++failures;
    }
  }
  int Finish(const std::string& proof, unsigned page_size, const NativeProofFixture& fixture) {
    Report("Z.1 only the database file exists", fixture.AssertSingleFile());
    std::printf("PROOF_%s %s page_size=%u failures=%d\n", failures == 0 ? "GREEN" : "RED", proof.c_str(), page_size, failures);
    if (failures != 0) std::printf("FIRST_FAILING_LINE %s\n", first_failure.c_str());
    return failures == 0 ? 0 : 1;
  }
};
}  // namespace scratchbird::tests::growth
