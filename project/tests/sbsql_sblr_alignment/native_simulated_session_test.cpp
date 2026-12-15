// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_SIMULATED_SESSION (SU-1 item 5, owner 2026-12-13 option 1a; SU-1 B restricted open, owner 2026-12-13).
// A memory_simulated session through the REAL server handlers, on production-created single-file databases, per page size:
//   simulated:   the database is served with its write gates CLOSED (the primary stays read_only: the fixture's GateClosedState seam;
//                the real read-only setter is not built). The bootstrap login is approved by HandleAuthHandoff as a SIMULATED session:
//                the AUTH result trailer carries order 0, the memory UUIDv7 and mode byte 1 (decoded by the parser's own decoder); the
//                native attach result ends with mode byte 1. OLD (round 4): READS WERE STOPPED, the engine receipt for transaction 0 was
//                refused (pinned by ReadNotYetBuilt). NEW (SU-1 round 5, SB_SIMULATED_READER_PERMANENT_NO_WRITE): a read BEFORE the startup gate
//                pass is sealed is refused ENGINE.STATEMENT_CONTEXT.SIMULATED_READER_REQUIRES_PERMANENT_NO_WRITE (a gate could still open); the
//                opener then seals the pass without opening a gate (CloseNativeWriteGatePassAtBoundary), OpenWriteGate of the primary is refused
//                DATABASE.WRITE_GATE_STARTUP_PASS_ENDED, and the simulated transaction READS (SimulatedRead): the engine issues a statement receipt
//                for transaction 0 whose snapshot is the memory transaction's begin view over the file's REAL TIP (its high watermark equals the
//                newest committed transaction read offline from the file), whose catalog generation is the committed catalog root's, and a
//                statement (SELECT 1 one) executes under it and returns its vector. After COMMIT the read uses the NEW memory transaction and
//                the old one is refused TRANSACTION_NOT_ACTIVE. (Reads of stored relations are not built natively for ANY session yet: see
//                native_route_b_test, `SELECT 1 FROM t` -> ENGINE.NATIVE.WIRE_NAME_RESOLVE_S5.)
//                COMMIT (RunNativeTransactionBoundary, the server's step) succeeds with transaction_mode memory_simulated and the advisory
//                MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN (decoded by the parser's ParseNativeTransactionBoundary), and gives the next memory
//                transaction (order 0, a new UUID). A durable begin for the session (a write attempt) is
//                refused MGA.TXN.SIMULATED_WRITE_NOT_YET_SUPPORTED; a boundary whose number contradicts the mode is refused. The file is
//                byte-identical from before the login to after the disconnect, and no file appears.
//   restricted_sysarch: a RESTRICTED database (damaged audit chain, the native_serving fixture). The bootstrap principal (a SysArch member)
//                is admitted to a SIMULATED session, READS as above with no seal needed (a restricted database is never writable: NEW, round 5;
//                OLD: reads STOPPED) and commits (advisory) as above; the file is byte-identical.
//                A non-SysArch principal is refused DATABASE.RESTRICTED_SYSARCH_REQUIRED (loop level; see RestrictedSysarchState).
// Reuses native_select_one_test.cpp's helpers (SB_NATIVE_SELECT_ONE_FIXTURE_ONLY hides that file's main).
#define SB_NATIVE_SELECT_ONE_FIXTURE_ONLY 1
#include "native_select_one_test.cpp"

#include "server/sblr_dispatch_server.hpp"
#include "wire/native_result_vector.hpp"

namespace {

std::vector<std::uint8_t> AttachPayloadFor(const std::array<std::uint8_t, 16>& connection, const std::array<std::uint8_t, 16>& auth_context) {
  std::vector<std::uint8_t> out(connection.begin(), connection.end());
  out.insert(out.end(), auth_context.begin(), auth_context.end());
  PutString(&out, "default");
  PutString(&out, "read_write");
  return out;
}

// OLD (round 4): ReadNotYetBuilt pinned the refusal of a READ in a memory_simulated transaction (the engine's receipt looked the owning
// transaction up in the TIP; a memory transaction has none). NEW (SU-1 round 5, SB_SIMULATED_READER_PERMANENT_NO_WRITE): SimulatedRead reads,
// and ReadRefused pins each refusal that remains (before the seal; a replaced memory transaction).
api::EngineRequestContext SimulatedContextFor(Approved& a, const p::Uuid& transaction) {
  const auto generation = served.facts->receipt_source->ReadCatalogEpochs().catalog_generation_id;
  return ContextFor(a.record->database_path, a.record->effective_user_uuid, a.record->session_uuid, transaction, 0, generation);
}
void ReadRefused(Approved& a, PublicSession& ps, const p::Uuid& transaction, const std::string& what, const char* expected_code) {
  auto context = SimulatedContextFor(a, transaction);
  auto receipt = Acquire(ps, context, transaction);  // Acquire also checks the file is byte-identical
  Check(!receipt.ok() && receipt.code == expected_code, what + ": the receipt is refused " + expected_code + ", got " + receipt.code);
  Release(receipt);
}
// The newest committed transaction in the file's TIP, read OFFLINE (the test's own decoder, not the engine's).
std::uint64_t NewestCommittedOffline() {
  std::uint64_t newest = 0;
  for (const auto& [order, word] : off::ReadInventory(served.path, served.facts->page_size_bytes).words)
    if (word.state == pgs::TipStateCode::committed) newest = std::max<std::uint64_t>(newest, order);
  return newest;
}
void SimulatedRead(Approved& a, PublicSession& ps, const std::string& what) {
  const auto epochs = served.facts->receipt_source->ReadCatalogEpochs();
  auto context = SimulatedContextFor(a, a.approval.transaction_uuid);
  auto receipt = Acquire(ps, context, a.approval.transaction_uuid);  // Acquire also checks the file is byte-identical
  Check(receipt.ok(), what + ": the engine issues a statement receipt for the memory_simulated transaction: " + receipt.code);
  if (!receipt.ok()) return;
  Check(receipt.view.owning_local_transaction_id == 0 && receipt.view.owning_transaction_uuid.bytes == a.approval.transaction_uuid.bytes,
        what + ": the receipt's owner is the memory transaction: number 0, its UUID");
  const auto newest = NewestCommittedOffline();
  Check(newest != 0 && receipt.view.visible_committed_high_watermark == newest,
        what + ": the snapshot sees the file's committed transactions (high watermark " + std::to_string(receipt.view.visible_committed_high_watermark) +
            " = the newest committed in the TIP read offline, " + std::to_string(newest) + ")");
  const auto copy = CopyContext(receipt);
  Check(copy.local_transaction_id == 0 && copy.catalog_generation_id == epochs.catalog_generation_id && copy.catalog_generation_id != 0 &&
            copy.security_epoch == epochs.security_epoch,
        what + ": the receipt carries the committed catalog root's generation and security epoch");
  const FileEvidence before;
  const auto got = Run("SELECT 1 one", ps, receipt, a);
  CheckUntouched(before, what + " (SELECT 1 one)");
  Check(got.status == SB_ENGINE_STATUS_OK && got.vector.ok && got.rows_produced == 1 && got.vector.values == std::vector<std::int64_t>{1},
        what + ": a statement executes under the simulated receipt and returns its vector (status " + std::to_string(got.status) + " " +
            got.refusal.code + ")");
  Release(receipt);
}

// The commit (or rollback) through the server's step; the parser's decoder reads the vector.
void SimulatedBoundary(Approved& a, bool commit, const std::string& what) {
  srv::ServerTransactionState finalized;
  finalized.local_transaction_id = 0;
  finalized.transaction_uuid = a.approval.transaction_uuid;
  finalized.memory_simulated = true;
  const auto out = srv::RunNativeTransactionBoundary(*a.record, finalized, commit, false);
  Check(out.ok, what + ": the simulated " + (commit ? "COMMIT" : "ROLLBACK") + " succeeds: " + out.diagnostic_code + " " + out.detail);
  if (!out.ok) return;
  ps::NativeTransactionBoundary boundary;
  Check(ps::ParseNativeTransactionBoundary(out.payload, commit, &boundary) == ps::NativeBoundaryParseStatus::parsed,
        what + ": the parser's strict decoder reads the boundary vector");
  Check(boundary.memory_simulated && boundary.ended_order == 0 && boundary.new_order == 0 &&
            boundary.ended_uuid == std::string(reinterpret_cast<const char*>(a.approval.transaction_uuid.bytes.data()), 16) &&
            boundary.new_uuid != boundary.ended_uuid,
        what + ": orders 0 on both sides, mode memory_simulated, a NEW memory transaction UUID");
  Check(commit ? boundary.advisory == "MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN" : boundary.advisory.empty(),
        what + ": the advisory is MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN on COMMIT and absent on ROLLBACK: " + boundary.advisory);
  Check(out.replacement.memory_simulated && out.replacement.local_transaction_id == 0 && !out.replacement.transaction_uuid.is_nil() &&
            out.replacement.transaction_uuid.bytes[6] >> 4 == 7,
        what + ": the server's replacement transaction state is memory_simulated, order 0, a UUIDv7");
  // The registry publishes the replacement on the execute path; this test drives the step directly, so it carries it the same way.
  auto& rec = const_cast<srv::ServerSessionRecord&>(*a.record);
  rec.transactions_by_local_id.erase(0);
  rec.transactions_by_local_id.emplace(0, out.replacement);
  rec.transaction_uuid = out.replacement.transaction_uuid;
  a.approval.transaction_uuid = out.replacement.transaction_uuid;
}

// The common checks of an approved SIMULATED session: the approval, the AUTH trailer, the attach mode byte.
void CheckSimulatedApproval(Approved& a, const std::string& what) {
  Check(a.approval.transaction_order == 0 && !a.approval.transaction_uuid.is_nil() && a.approval.transaction_uuid.bytes[6] >> 4 == 7,
        what + ": the approval's transaction is order 0 with a memory UUIDv7");
  Check(a.record->native_memory_simulated && a.record->local_transaction_id == 0, what + ": the session record carries the explicit mode");
  const auto tx = a.record->transactions_by_local_id.find(0);
  Check(tx != a.record->transactions_by_local_id.end() && tx->second.memory_simulated && tx->second.transaction_uuid == a.approval.transaction_uuid,
        what + ": the session's transaction state is memory_simulated");
  bool present = false, simulated = false;
  std::uint64_t order = 99;
  std::array<std::uint8_t, 16> uuid{};
  const auto detail_at = std::size_t{2 + 8 + 16 * 4 + 8};
  Check(scratchbird::parser::ipc::ParseAuthResultTailForTest(a.result.payload, detail_at, &present, &order, &uuid, &simulated) && present &&
            simulated && order == 0 && uuid == a.approval.transaction_uuid.bytes && a.result.payload.back() == 1,
        what + ": the AUTH result trailer decodes (parser decoder): order 0, the memory UUID, mode byte 1");
  const auto context = srv::DecodeAuthContextUuidForTest(a.result.payload);
  Check(context.has_value(), what + ": the auth context decodes");
  if (context) {
    const auto attached = srv::HandleAttachDatabase(a.registry.get(), served.started.state,
                                                    MakeFrame(sbps::MessageType::kAttachDatabase, AttachPayloadFor(a.connection, *context), a.connection));
    Check(attached.accepted && !attached.payload.empty() && attached.payload.back() == 1,
          what + ": the native attach is accepted and its result ends with mode byte 1 (memory_simulated)");
  }
}

// SU-1 round 4, item 2: the V2 execute-result and statement-context decoders take the OWNING SESSION's mode (no layout change). Number 0
// in a transaction selector is accepted only for a memory_simulated session; a durable session still refuses it.
void PutU64Le(std::vector<std::uint8_t>* out, std::uint64_t v) { for (int i = 0; i < 8; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
void PutBytes16(std::vector<std::uint8_t>* out, const std::array<std::uint8_t, 16>& v) { out->insert(out->end(), v.begin(), v.end()); }
void DecodersTakeTheSessionMode() {
  const auto txn = NewId();
  // A V2 execute result (the neutral-routing conformance's known-applied COMMIT shape) whose selected and finalized selectors carry number 0.
  const auto request = sbps::MakeUuidV7Bytes();
  std::vector<std::uint8_t> v2;
  PutString(&v2, "rejected");
  PutBytes16(&v2, request);  // the result's request identity equals the frame's
  PutBytes16(&v2, {});
  PutU64Le(&v2, 0);
  PutString(&v2, "transaction.commit");
  PutString(&v2, "");
  PutString(&v2, "");
  v2.push_back((1u << 0) | (1u << 1) | (1u << 2));
  v2.push_back(1);
  v2.push_back(0);
  PutU64Le(&v2, 0);
  PutBytes16(&v2, txn.bytes);
  PutU64Le(&v2, 0);
  PutBytes16(&v2, txn.bytes);
  PutString(&v2, "committed_by_engine_inventory");
  PutString(&v2, "SBWP.COMMIT.POST_INVENTORY_SECONDARY_FAILURE");
  v2.push_back(0);
  pipc::ServerExecutionResult durable_result, simulated_result;
  pipc::MessageVectorSet durable_messages, simulated_messages;
  Check(!pipc::DecodeCanonicalExecuteResultPayload(v2, request, &durable_result, &durable_messages, false, false),
        "a V2 execute result with transaction number 0 is refused for a DURABLE session");
  Check(pipc::DecodeCanonicalExecuteResultPayload(v2, request, &simulated_result, &simulated_messages, false, true) &&
            simulated_result.selected_transaction.local_transaction_id == 0 && simulated_result.selected_transaction.transaction_uuid == txn,
        "the same V2 execute result decodes for a memory_simulated session (number 0, its UUID)");
  // A V1 statement-context result with transaction number 0.
  std::vector<std::uint8_t> v1;
  v1.push_back(1); v1.push_back(0); v1.push_back(1);
  PutBytes16(&v1, NewId().bytes);
  PutU64Le(&v1, 0);
  PutBytes16(&v1, txn.bytes);
  for (int i = 0; i < 4; ++i) PutBytes16(&v1, NewId().bytes);
  PutU64Le(&v1, 1);
  pipc::ParserStatementContext durable_context, simulated_context;
  Check(!pipc::DecodeAcquireStatementContextResultPayloadV1ForTest(v1, &durable_context, false),
        "a statement-context result with transaction number 0 is refused for a DURABLE session");
  Check(pipc::DecodeAcquireStatementContextResultPayloadV1ForTest(v1, &simulated_context, true) &&
            simulated_context.transaction.local_transaction_id == 0,
        "the same statement-context result decodes for a memory_simulated session");
  pipc::ParserTransactionSelector zero;
  zero.transaction_uuid = txn;
  Check(!zero.present() && !zero.present_for(false) && zero.present_for(true), "a selector with number 0 is present only for a memory_simulated session");
}

void SimulatedState() {
  DecodersTakeTheSessionMode();
  const auto image_before = Image(served.path);
  const auto listing_before = ListingOf(served.directory);
  Check(!served.loop->PrimaryWritable(), "the primary is not writable (the write gates are closed)");
  auto s = Approve();
  CheckSimulatedApproval(*s, "simulated");
  auto ps1 = OpenPublicFor(*s);
  // OLD: ReadNotYetBuilt(read 1, EXACT_TRANSACTION_REQUIRED). NEW (round 5): before the seal a gate could still open: refused.
  Check(!served.loop->WriteGatePassEnded(), "the startup gate pass is not sealed yet (the fixture opened no gate and sealed nothing)");
  ReadRefused(*s, *ps1, s->approval.transaction_uuid, "read before the seal", "ENGINE.STATEMENT_CONTEXT.SIMULATED_READER_REQUIRES_PERMANENT_NO_WRITE");
  {
    const auto sealed = srv::CloseNativeWriteGatePassAtBoundary(served.started.state, served.path.string());
    Check(sealed.loop_found && sealed.pass_sealed && !sealed.primary_open && served.loop->WriteGatePassEnded(),
          "the opener seals the startup gate pass WITHOUT opening a gate (the database stays read-only for this process)");
    const auto entries = served.loop->WriteGateEntries();
    const auto late = served.loop->SubmitOpenWriteGate(entries.empty() ? p::Uuid{} : entries.front().filespace_uuid).get();
    Check(late.error == srv::NativeLoopTransactionError::write_gate_startup_pass_ended &&
              std::string(srv::NativeLoopTransactionErrorCode(late.error)) == "DATABASE.WRITE_GATE_STARTUP_PASS_ENDED" && !served.loop->PrimaryWritable(),
          "OpenWriteGate of the primary after the pass is refused DATABASE.WRITE_GATE_STARTUP_PASS_ENDED");
  }
  SimulatedRead(*s, *ps1, "read 1");
  SimulatedRead(*s, *ps1, "read 1 again");
  const auto before_commit = s->approval.transaction_uuid;
  SimulatedBoundary(*s, true, "commit 1");
  // OLD: ReadNotYetBuilt(read 2). NEW: read 2 uses the NEW memory transaction; the replaced one is refused.
  SimulatedRead(*s, *ps1, "read 2");
  ReadRefused(*s, *ps1, before_commit, "a read in the replaced memory transaction", "ENGINE.STATEMENT_CONTEXT.TRANSACTION_NOT_ACTIVE");
  SimulatedBoundary(*s, false, "rollback");
  SimulatedRead(*s, *ps1, "read 3 (after rollback)");
  SimulatedBoundary(*s, true, "commit 2");
  // A write attempt: a durable transaction for the simulated session.
  srv::NativeLoopBeginRequest begin;
  begin.owner_key = s->session();
  begin.isolation_profile = 2;
  const auto refused = served.loop->SubmitBeginWork(begin).get();
  Check(refused.error == srv::NativeLoopTransactionError::simulated_write_not_yet_supported && refused.writes == 0 &&
            std::string(srv::NativeLoopTransactionErrorCode(refused.error)) == "MGA.TXN.SIMULATED_WRITE_NOT_YET_SUPPORTED",
        "a write attempt (a durable begin for the session) is refused MGA.TXN.SIMULATED_WRITE_NOT_YET_SUPPORTED");
  // A boundary whose number contradicts the mode.
  {
    srv::ServerTransactionState bad;
    bad.local_transaction_id = 5;
    bad.transaction_uuid = s->approval.transaction_uuid;
    bad.memory_simulated = true;
    const auto out = srv::RunNativeTransactionBoundary(*s->record, bad, true, false);
    Check(!out.ok && out.detail == "transaction_mode_mismatch", "a simulated transaction with a number is refused transaction_mode_mismatch");
  }
  ps1.reset();
  Disconnect(*s);
  Check(Image(served.path) == image_before, "the file is byte-identical from before the login to after the disconnect");
  Check(ListingOf(served.directory) == listing_before, "and no file appeared");
}

// SU-1 B: a RESTRICTED database (damaged audit chain). The SysArch bootstrap is admitted SIMULATED and reads; nothing is written.
void RestrictedSysarchState() {
  const auto image_before = Image(served.path);
  const auto listing_before = ListingOf(served.directory);
  auto s = Approve();
  CheckSimulatedApproval(*s, "restricted");
  auto ps1 = OpenPublicFor(*s);
  // OLD: ReadNotYetBuilt(restricted read 1, ENGINE.NATIVE.DATABASE_RESTRICTED_READ_ONLY). NEW (round 5): a restricted database is never
  // writable (no seal is needed): the SysArch simulated session reads.
  SimulatedRead(*s, *ps1, "restricted read 1");
  const auto before_commit = s->approval.transaction_uuid;
  SimulatedBoundary(*s, true, "restricted commit");
  SimulatedRead(*s, *ps1, "restricted read 2");
  ReadRefused(*s, *ps1, before_commit, "restricted: a read in the replaced memory transaction", "ENGINE.STATEMENT_CONTEXT.TRANSACTION_NOT_ACTIVE");
  // The loop's restricted admission, directly: a principal the server did not find in the SysArch role, and a provisioned agent principal
  // even when marked SysArch, are refused DATABASE.RESTRICTED_SYSARCH_REQUIRED (no server-level non-SysArch login exists on a created
  // database yet: creating such a user writes, and a restricted file takes no writes; reported).
  const auto open_request = [&](const p::Uuid& principal, bool sysarch) {
    srv::NativeLoopSessionOpenRequest r;
    r.connection_uuid = NewId();
    r.session_uuid = NewId();
    r.attachment_uuid = NewId();
    r.session.principal_uuid = principal;
    r.session.opened_at_utc_ns = 1;
    r.sysarch_member = sysarch;
    return r;
  };
  const auto plain = served.loop->SubmitOpenSession(open_request(NewId(), false)).get();
  Check(plain.error == srv::NativeLoopTransactionError::restricted_sysarch_required && !plain.simulated && plain.writes == 0 &&
            std::string(srv::NativeLoopTransactionErrorCode(plain.error)) == "DATABASE.RESTRICTED_SYSARCH_REQUIRED",
        "a non-SysArch session on the restricted database is refused DATABASE.RESTRICTED_SYSARCH_REQUIRED");
  const auto agent = served.loop->SubmitOpenSession(open_request(served.service, true)).get();
  Check(agent.error == srv::NativeLoopTransactionError::restricted_sysarch_required && !agent.simulated,
        "the service principal (an engine-owned agent principal) is refused even when marked SysArch");
  srv::NativeLoopBeginRequest begin;
  begin.owner_key = s->session();
  begin.isolation_profile = 2;
  const auto refused = served.loop->SubmitBeginWork(begin).get();
  Check(refused.error != srv::NativeLoopTransactionError::none && refused.writes == 0, "a durable begin on the restricted database writes nothing");
  ps1.reset();
  Disconnect(*s);
  Check(Image(served.path) == image_before, "the restricted file is byte-identical from before the login to after the disconnect");
  Check(ListingOf(served.directory) == listing_before, "and no file appeared");
}

std::optional<int> ExtraReceiptStateForTest(const std::string& state, const Offline&) {
  if (state == "simulated") { SimulatedState(); return 0; }
  if (state == "restricted_sysarch") { RestrictedSysarchState(); return 0; }
  return std::nullopt;
}

}  // namespace

// NEW (2026-12-14): SB_NATIVE_SIMULATED_SESSION_FIXTURE_ONLY hides this main so native_embedded_startup_test.cpp reuses these checks on a
// database the SBsql embedded client opened itself (SB_EMBEDDED_RUNS_SERVER_STARTUP). Nothing above changes.
#if !defined(SB_NATIVE_SIMULATED_SESSION_FIXTURE_ONLY)
int main(int argc, char** argv) {
  if (argc == 7 && std::string(argv[1]) == "serve") {
    served.bootstrap = FromHex(argv[5]);
    served.service = FromHex(argv[6]);
    return ServeMode(argv[2], argv[3]);
  }
  if (argc == 3 && std::string(argv[1]) == "size") {
    const std::string self = fs::read_symlink("/proc/self/exe").string();
    scratchbird::tests::OwnedTempDirectory artifacts;
    const auto size = static_cast<std::uint32_t>(std::stoul(argv[2]));
    RunState(self, artifacts.path(), size, "simulated");
    RunState(self, artifacts.path(), size, "restricted_sysarch");
    artifacts.Cleanup();
    std::printf("native_simulated_session: %d driver checks passed\n", checks);
    return 0;
  }
  return 2;
}
#endif  // SB_NATIVE_SIMULATED_SESSION_FIXTURE_ONLY
