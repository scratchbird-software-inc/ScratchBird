// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_FILESPACE_ADD_RUN (filespace catalog P4a; owner 2026-12-10: careful write in ONE snapshot transaction; plan v3 sections 2, 10, 12).
// The body of ADD FILESPACE, thread-agnostic: it runs on the L4 filespace_capacity_growth_worker thread (a task kind of that worker, launched by FCMA),
// under the worker type's OWN principal. One internal session, ONE snapshot transaction T, ONE commit:
//   S1 session + T; S2 admission (authorization, replay by request UUID, profile, locator policy, bound locator, names, directory room);
//   S3 identities; S4 the member file (O_EXCL, native reservation, the production initializer, identity stamp first, page zero last);
//   S5 independent verify (re-open read-only, page zero); forced-end check (T still live, else the own file is unlinked);
//   S6-S9 ONE serialized loop step (NativeDatabaseLoop::PublishFilespaceAdd): slot + cohort declaration, catalog rows + event, evidence + seal, commit;
//   S10 the result vector (code + UUIDs + numbers + admission).
//   OLD (P4a): admission = at_next_open always. NEW (P4b, SB_FILESPACE_LIVE_ADMISSION): admission = live (the publish step admitted the member into the
//   serving cohort after the commit) or one deferred_* value naming the cause (committed; the next open admits it). A file that is no longer the member
//   the worker verified when the step reopens it is VERIFY_FAILED detail 10/11/12 and is NEVER unlinked (it is not the file this run made; owner Q2).
//   A replay reports live when this process supplies the member, else deferred_not_supplied_at_replay, with no retry (owner Q4).
// A failure before the commit point leaves the old state plus, at most, orphans; the run unlinks only a file it created itself in this run.
// NOT built here (RED-by-design, recorded in the P4a report): refusal evidence for admission refusals (a refusal writes nothing), the user + role
// authorization projection (a non-agent caller is refused PERMISSION_DENIED), multi-component kind-1 locators, kinds 2/3, reuse of an existing file at the
// locator (cases ii/iii: LOCATOR_IN_USE), the A6 directory successor page (DIRECTORY_FULL), orphan reclaim.
#include "native_agent_principal_facts.hpp"
#include "native_database_loop.hpp"
#include "native_filespace_add_request.hpp"
#include "native_loop_growth_kit.hpp"
#include "uuid.hpp"

#include <atomic>
#include <functional>
#include <cstdint>
#include <string>

namespace scratchbird::server {

struct FilespaceAddAuthorization {
  core::platform::Uuid principal_uuid;  // the caller (user or agent principal)
  core::platform::Uuid role_uuid;       // the one role the caller acts in (nil = none)
};

struct FilespaceAddRunInputs {
  NativeDatabaseLoop* loop = nullptr;
  const NativeLoopGrowthKit* kit = nullptr;
  std::string database_path;  // the ROOT file (relative locators resolve against its directory); DATA, never an identifier
  NativeAgentPrincipalFact actor;  // the worker's own principal and type
  core::platform::Uuid instance_uuid, run_uuid;
  std::uint64_t policy_generation = 0;
  FilespaceAddAuthorization authorization;
  storage::database::FilespaceAddRequest request;
  const std::atomic<bool>* cancel = nullptr;
};

storage::database::FilespaceAddResult RunFilespaceAdd(const FilespaceAddRunInputs& inputs) noexcept;

#if defined(SB_FILESPACE_ADD_TEST_SEAMS)
// SB_TEST_SEAM (compiled ONLY into a test target that defines SB_FILESPACE_ADD_TEST_SEAMS and compiles native_filespace_add_run.cpp itself; sb_server_core has
// none of these symbols): called on the worker thread at the named phase with the run's session/transaction, so a test can act at an exact point (no timing).
// 1 = T begun (S1), 2 = the member file built (S4), 3 = verified (S5), before the forced-end check. Nothing set = nothing happens.
enum class FilespaceAddPhase : int { transaction_begun = 1, file_built = 2, verified = 3 };
void SetFilespaceAddPhaseHookForTest(
    std::function<void(FilespaceAddPhase, const core::platform::Uuid& session, std::uint64_t order, const core::platform::Uuid& transaction)> hook);
#endif

}  // namespace scratchbird::server
