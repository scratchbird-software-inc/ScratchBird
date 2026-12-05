// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_GROWTH_AGENTS_UNBUILT (native growth S9/S10, owner 2026-12-04; plan 2027-01-25-growth-agents/plan.md section 4).
//
// RED WITH ITS PURPOSE (owner 2026-12-01 item 5: unbuilt features get a full definition and a test that stays red with the recorded cause; tests-must-stay-honest).
// Size-independent (registered once). The pieces of the agent half of growth that are NOT built, each with its cause and spec pointer. The only mechanically
// checked fact WAS the audit-chain page type's prototype-registry status; OLD (durable writers P2, 2027-01-27): that status read is REMOVED, because the
// audit chain now has a producer, a consumer, a verifier and a create-time genesis (proof_r9_audit_* prove FUNCTION, never a status flag: no replacement may
// read a status). The causes below are the survey's findings (plan section 2) and flip only when their writers/surfaces exist and this proof is rewritten
// to exercise them:
//   U.1 durable agent EVIDENCE after reopen (growth_requested before the effect, growth_completed before capacity_granted: tests F9/F8). OLD cause: no native
//       writer. NEW cause (2027-01-27): the AUDIT CHAIN writer exists (storage/page/audit_chain.*, appendable from an agent thread through its own
//       ManagementPort and from the loop/user path through the same chain mutex), but the GROWTH path does not call it: the growth worker would need the
//       two-transaction evidence flow (txn A growth_requested + seal, CompleteAndBegin, the growth, txn B growth_completed|refused|quarantined + seal: design
//       3.2), an evidence request path in native_agent_frame, the per-type principal (U.4) and the OBS_AGENT_EVIDENCE_APPEND check; not built. No evidence
//       row is faked and none is kept in process memory as if durable.
//   U.2 METRIC rows in type-7 metric pages of filespace 0 (F10). Cause: metric_history_page is a body validator with no producer; StageNativeMetricQueuedObservation
//       writes through physical_mga_cow_store (the retired side-file stack, header at offset 0 is the legacy one); rungs 5 and 7 are unbuilt.
//   U.3 growth entries IN the AUDIT CHAIN (kinds growth_requested..growth_reconciled in PAGE_TYPE_AUDIT_CHAIN pages, F11). OLD cause: the page type was
//       `reserved`, no producer or consumer. NEW (2027-01-27): the chain, its anchor row (role 6) and its verifier exist and are proven at every size; what is
//       missing is the producer for GROWTH entries (the same missing evidence flow as U.1). To flip it, rewrite this line to run a production growth and
//       look for the entries with the independent raw oracle (tests/support/native_audit_oracle.hpp), never to read a registry status.
//   U.4 authorization of agent runs against per-agent-type principals and rights (F7). Cause: a native file provisions ONE principal (L5's service principal);
//       DR-INTERNAL-PRINCIPAL-001 forbids synthesizing more; the pack lacks OBS_AGENT_CONTROL / OBS_AGENT_ACTION_APPROVE for the FCMA role (design 4.5, N1).
//   U.5 the engine API / SBLR growth command with replay and RETRY_CONFLICT at the surface (F13, S8). Only the in-process message entry exists.
//   U.6 the policy carrier (S7): the values are one provisional in-code table, not storage_action v2 rows with universal UUIDs.
//   U.7 shadow growth (H3) and non-zero filespaces (H1/H2): no filespace catalog exists (S11); the shadow hook is not built.
//   U.8 the embedded open without agents (F14): the native embedded open is itself refused (DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED).
#include <cstdio>

int main() {
  std::printf("PROOF r2_growth_agents_unbuilt (size independent)\n");
  int failures = 0;
  const auto fail = [&](const char* what, const char* cause) {
    std::printf("U FAIL %s: %s\n", what, cause);
    ++failures;
  };
  fail("U.3 growth entries in the audit chain", "the chain writer/verifier/anchor exist; the growth path does not append growth_requested/growth_outcome entries (two-transaction evidence flow not built)");
  fail("U.1 durable agent evidence after reopen", "the growth worker does not call the chain writer: no evidence request path, no per-type principal; nothing is faked or kept in memory as if durable");
  fail("U.2 metric rows in type-7 pages", "no native metric-page producer (metric_history_page is a validator; the recording helper writes through the retired side-file stack)");
  fail("U.4 per-agent principals and rights", "the native file provisions one principal; DR-INTERNAL-PRINCIPAL-001 forbids synthesizing more; pack rights incomplete");
  fail("U.5 engine API / SBLR growth command", "S8 not built: only the in-process message entry exists");
  fail("U.6 policy carrier", "S7 not built: the values are one provisional in-code table");
  fail("U.7 shadow growth and non-zero filespaces", "no filespace catalog (S11)");
  fail("U.8 embedded open without agents", "the native embedded open is refused (DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED)");
  std::printf("PROOF_RED r2_growth_agents_unbuilt failures=%d\n", failures);
  std::printf("FIRST_FAILING_LINE U.3 growth entries in the audit chain: the chain exists, the growth path does not write to it (evidence flow not built)\n");
  return failures == 0 ? 0 : 1;
}
