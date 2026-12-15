// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_WRITE_GATE_TEST_SUPPORT (SU-1). Shared by the tests that serve a native database through StartHostedEngine
// ALONE (no coordinator, no L5): such an open meets the equivalent boundary (OpenNativeWriteGatesAtBoundary) itself before it writes,
// exactly as an embedded open would. And the one honest way left to make a served database `failed` now that the open writes nothing
// (SU-1 Adopt): a REAL write failure in a transaction BEGIN through the loop's transaction sink seam.
#include "server/engine_host.hpp"
#include "server/native_database_loop.hpp"
#include "uuid.hpp"

#include <memory>
#include <string>

namespace sb_test_support {

// The opener's boundary: every read_only filespace of the open is made read_write (primary first). True when the primary is.
inline bool OpenWriteGatesForTest(const scratchbird::server::HostedEngineState& state, const std::string& database_path) {
  const auto opened = scratchbird::server::OpenNativeWriteGatesAtBoundary(state, database_path);
  return opened.loop_found && opened.primary_open;
}

// The same boundary for a test that serves several states through one path: a SERVING open must open its primary's gate; a restricted or
// failed open never opens one (the gate refuses it) and is left closed. False only when a serving open's gate did not open.
inline bool OpenWriteGatesIfServingForTest(const scratchbird::server::HostedEngineState& state, const std::string& database_path) {
  const auto loop = scratchbird::server::ServedNativeLoopFor(state, database_path);
  if (!loop) return true;  // not a native open: nothing to open
  if (loop->serving_state() != scratchbird::server::NativeServingState::serving) return true;
  return OpenWriteGatesForTest(state, database_path);
}

#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
// OLD: the "failed" fixtures used the Restart seam (a failed dead-marking write at open: DATABASE.RESTART_WRITE_FAILED). NEW (SU-1):
// the open writes nothing, so the database is made failed by its FIRST real transaction write failing. `FailSink` fails its first
// write. Returns true when the begin was refused writer_failed and the database is now `failed`. The gate must be open.
template <class FailSink>
bool FailServedDatabaseByRealBeginWrite(scratchbird::server::NativeDatabaseLoop& loop) {
  namespace srv = scratchbird::server;
  srv::SetNativeTransactionSinkWrapperForTest(
      [](scratchbird::storage::disk::CarefulWriteSink& inner) -> std::unique_ptr<scratchbird::storage::disk::CarefulWriteSink> {
        return std::make_unique<FailSink>(inner);
      });
  srv::NativeLoopBeginRequest begin;
  const auto owner = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  if (owner) begin.owner_key = *owner;
  begin.isolation_profile = 2;  // IsolationProfileKind::read_committed_statement
  const auto result = loop.SubmitBeginWork(begin).get();
  srv::SetNativeTransactionSinkWrapperForTest({});
  return owner && result.error == srv::NativeLoopTransactionError::writer_failed &&
         loop.serving_state() == srv::NativeServingState::failed;
}
#endif

}  // namespace sb_test_support
