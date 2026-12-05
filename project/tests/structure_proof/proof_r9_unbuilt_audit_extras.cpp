// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_UNBUILT_AUDIT_EXTRAS (durable writers P2, tests.md section 5; owner 2026-12-01 item 5).
//
// RED WITH ITS PURPOSE: the parts of the audit chain definition that P0-P2 do NOT build, each with its cause and pointer. Size independent, registered
// once. Nothing here is faked: the lines fail until the thing exists and this proof is rewritten to exercise it.
//   X1 chain signing / attestation and state-root signing: out of the admitted corpus (DR-AUDIT-LOG-SIGNING-001, chapter 08 lines 784-788); the entry
//      carries a signature algorithm id (0) and a zero slot; AUDIT.CHAIN.SIGNATURE_UNSUPPORTED is the typed refusal.
//   X2 moving the chain to another filespace: no filespace catalog (S11); owner decision 2026-12-01 Q3.
//   X3 chain retention, truncation and evict POLICY execution: truncation of the audit log is forbidden until an admitted design exists; only the evict
//      CODEC (zero payload, bit 2, digest kept, chain stays verifiable) is proven (proof_r9_audit_codec, proof_r9_audit_tamper 11a/11b).
//   X4 chain entries for connections, sessions and catalog commits (kinds 3/4/5): needs the loop's catalog write path (code-survey F5) and a hook on commit.
//   X5 (NARROWED, audit P3) transaction-state CLASSIFICATION of entries against the real transaction inventory. OLD cause: "no production resolver over the transaction
//      headers; no commit seal wired to a commit". NEW: the resolver exists (storage/page/audit_txn_resolver.hpp, TipAuditTxnResolver) and is proven by
//      proof_r2_growth_evidence, which classifies every entry through it AND through the oracle's own TIP reading, with seals required. STILL RED: no production CALLER uses
//      it (the open-time verification classifies nothing: its report has no transaction classes), and only the agent frame's own transactions are sealed (no on-commit hook
//      for user transactions).
//   X6 the engine read API / SBLR opcodes for the chain (list, verify, proof export: tests.md A10/A11): S8 not built.
//   X7 (REMOVED, audit P3) growth evidence entries: written by the growth worker and proven from the file (proof_r2_growth_evidence).
//   X8 the anchor row's raw-byte tamper cases (missing, duplicate, invalid, first page mismatch) at the production open: not exercised by byte mutation
//      (proof_r9_audit_open_verify names the cause).
//   X9 (REMOVED, audit P3 follow-up) the TSan child for the audit concurrency: added to public_sanitizer_static_analysis_gate as a separate change.
#include <cstdio>

int main() {
  std::printf("PROOF r9_unbuilt_audit_extras (size independent)\n");
  int failures = 0;
  const auto fail = [&](const char* what, const char* cause) {
    std::printf("X FAIL %s: %s\n", what, cause);
    ++failures;
  };
  fail("X1 chain signing and attestation", "out of the admitted corpus (DR-AUDIT-LOG-SIGNING-001): no scheme, no key custody");
  fail("X2 moving the chain to another filespace", "no filespace catalog (S11)");
  fail("X3 retention / truncation / evict policy execution", "truncation forbidden until an admitted design; only the evict codec is proven");
  fail("X4 session / catalog commit entries (kinds 3, 4, 5)", "no loop catalog write path, no on-commit hook");
  fail("X5 classification at the open and for user transactions", "the resolver is proven in tests only: the open-time verification does not classify entries and user transactions are not sealed (no on-commit hook)");
  fail("X6 engine read API / SBLR opcodes (A10, A11)", "S8 not built");
  fail("X8 anchor-row byte tamper at the production open", "catalog pages cannot be raw-edited without re-sealing; not exercised");
  std::printf("PROOF_RED r9_unbuilt_audit_extras failures=%d\n", failures);
  std::printf("FIRST_FAILING_LINE X1 chain signing and attestation: out of the admitted corpus (DR-AUDIT-LOG-SIGNING-001)\n");
  return failures == 0 ? 0 : 1;
}
