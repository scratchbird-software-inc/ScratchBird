// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_GROWTH_AGENTS_UNBUILT (native growth S9/S10, owner 2026-12-04; plan 2027-01-25-growth-agents/plan.md section 4; audit P3/P4 2026-12-05).
//
// RED WITH ITS PURPOSE (owner 2026-12-01 item 5: unbuilt features get a full definition and a test that stays red with the recorded cause; tests-must-stay-honest).
// Size-independent (registered once). The pieces of the agent half of growth that are NOT built, each with its cause and spec pointer. The only mechanically
// checked fact WAS the audit-chain page type's prototype-registry status; OLD (durable writers P2, 2027-01-27): that status read is REMOVED, because the
// audit chain now has a producer, a consumer, a verifier and a create-time genesis (proof_r9_audit_* prove FUNCTION, never a status flag: no replacement may
// read a status). The causes below are the survey's findings (plan section 2) and flip only when their writers/surfaces exist and this proof is rewritten
// to exercise them:
//   U.1 (REMOVED, audit P3 2026-12-05) durable agent EVIDENCE after reopen. OLD cause: no native writer (then: the chain existed but the growth path did not call it).
//       NEW: the growth worker writes growth_requested / seal / outcome / seal into the audit chain through its OWN management port in the two-transaction flow, and
//       proof_r2_growth_evidence proves it from the FILE at every size with the independent raw oracle (E1-E6, crash, nearly full file, user-path race). Not kept as RED.
//   U.2 METRIC rows in type-7 metric pages of filespace 0 (F10). Cause: metric_history_page is a body validator with no producer; StageNativeMetricQueuedObservation
//       writes through physical_mga_cow_store (the retired side-file stack, header at offset 0 is the legacy one); rungs 5 and 7 are unbuilt.
//   U.3 (REMOVED, audit P3) growth entries IN the AUDIT CHAIN: written and proven by proof_r2_growth_evidence (kinds growth_requested, completed, refused, quarantined,
//       reconciled and commit_seal, classified by transaction state through the production TIP resolver AND the oracle's own TIP reading).
//   U.4 (NARROWED, audit P4) authorization of agent runs against per-agent-type principals and rights. OLD: "a native file provisions ONE principal; the pack lacks
//       OBS_AGENT_CONTROL / OBS_AGENT_ACTION_APPROVE for the FCMA role". MEASURED (proof_r2_principals, P1): a native create provisions one principal per pack agent type
//       (160), their grants and role memberships, and an agent_principal_binding row for each type that has a policy; the open finds L5's, FCMA's and PAMA's principals by
//       UUID and their rights through the engine's authorization projection; growth authorization = FILESPACE_LIFECYCLE_CONTROL + OBS_AGENT_CONTROL_INTERNAL (owner
//       2026-12-05); the frame's refusals are proven (P3). WHAT STAYS RED: (a) the L4 growth worker has NO principal of its own by UUID (no binding row, no catalog
//       agent-type constant: it acts under its parent FCMA's principal and its entries carry a nil agent type); (b) the pack still gives FCMA and PAMA a DIRECT
//       OBS_AGENT_ACTION_APPROVE grant while the ratified model gives no agent approve (owner question; no code path requires it any more); (c) rights are a SNAPSHOT taken at
//       open: a later grant/revoke is seen at the next open; (d) AGENT.EVIDENCE.PRINCIPAL_MISMATCH has no producer (the frame always writes the session's principal).
//   U.5 the engine API / SBLR growth command with replay and RETRY_CONFLICT at the surface (F13, S8). Only the in-process message entry exists.
//   U.6 the policy carrier (S7): the values are one provisional in-code table, not storage_action v2 rows with universal UUIDs.
//   U.7 shadow growth (H3) and non-zero filespaces (H1/H2): no filespace catalog exists (S11); the shadow hook is not built.
//   U.8 the embedded open without agents (F14). OLD: "the native embedded open is itself refused (DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED)".
//       NEW (owner direction 2026-12-14, option 1; SB_EMBEDDED_RUNS_SERVER_STARTUP): the SBsql embedded client runs the server's startup WITH L5 and
//       its agents (native_embedded_startup_test). An embedded open WITHOUT agents (an embedder supplying no process crypto owner) is still refused
//       DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED, and the embedder-provided "internal equivalent" path of the spec is not built: stays red.
#include <cstdio>

int main() {
  std::printf("PROOF r2_growth_agents_unbuilt (size independent)\n");
  int failures = 0;
  const auto fail = [&](const char* what, const char* cause) {
    std::printf("U FAIL %s: %s\n", what, cause);
    ++failures;
  };
  fail("U.2 metric rows in type-7 pages", "no native metric-page producer (metric_history_page is a validator; the recording helper writes through the retired side-file stack)");
  // OLD: "U.4 the L4 growth worker's own principal (and the rest ...)": no binding row and no constant for the worker. NARROWED (P4a, 2026-12-10): the growth worker now has
  // constant 33 and a binding row (proven in proof_r2_growth_evidence E1 and proof_r2_principals P1); what stays unbuilt is the rest.
  fail("U.4 the rest of per-agent rights", "the other L4 worker / reader types still have no constant and no binding row; the pack still grants FCMA/PAMA approve directly (owner question); rights are an open-time snapshot");
  fail("U.5 engine API / SBLR growth command", "S8 not built: only the in-process message entry exists");
  fail("U.6 policy carrier", "S7 not built: the values are one provisional in-code table");
  fail("U.7 shadow growth and non-zero filespaces", "no filespace catalog (S11)");
  // OLD cause: "the native embedded open is refused (DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED)". NEW (owner 2026-12-14): see U.8 above.
  fail("U.8 embedded open without agents", "an embedder supplying no process crypto owner is refused (DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED); SBsql's embedded open runs L5 and its agents (owner 2026-12-14)");
  std::printf("PROOF_RED r2_growth_agents_unbuilt failures=%d\n", failures);
  std::printf("FIRST_FAILING_LINE U.2 metric rows in type-7 pages: no native metric-page producer (metric_history_page is a validator; the recording helper writes through the retired side-file stack)\n");
  return failures == 0 ? 0 : 1;
}
