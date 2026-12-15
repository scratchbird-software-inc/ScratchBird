// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_EMBEDDED_RUNS_SERVER_STARTUP (owner 2026-12-14: "embedded sbsql should run the same startup steps as the server's open
// process"). The SBsql EMBEDDED client opens a production-created native single-file database ITSELF (EmbeddedEngineClient::EnsureStarted,
// reached through the client's own AuthenticateAndAttach; no BindExternalEngineForTest), per page size, each scenario in its own child
// process (the process crypto owner is once per process, as in SBsrv):
//   normal:     the open runs the server's steps: L5 runs (an `sb-l5` thread exists while the client is open), the write gate opened the
//               primary during the startup pass and the pass is SEALED (WriteGatePassEnded); a later OpenWriteGate of the primary is refused
//               (it is already read_write: DATABASE.WRITE_GATE_NOT_READ_ONLY). The bootstrap login gets a DURABLE session whose begin was
//               WRITTEN (its TIP word reads active offline), and `SELECT 1` runs through the REAL SBsql pipeline (RunPipeline) over that
//               client. Closing the client stops the agents and closes the database: the process has exactly the threads it had before
//               the open, and no `sb-l5` / `sb-db-loop` thread.
//   restricted: the native_serving fixture damaged the audit chain (a critical failure). The embedded open runs the server's no-L5 branch:
//               no `sb-l5` thread, the pass is sealed, the gate is refused (DATABASE.DATABASE_RESTRICTED code of the loop). Through the
//               SAME server handlers the client calls, on the engine state the client opened: the SysArch bootstrap principal is admitted
//               to a memory_simulated session that READS (a statement receipt and `SELECT 1 one` executed) and commits (advisory), a
//               non-SysArch principal is refused DATABASE.RESTRICTED_SYSARCH_REQUIRED (the checks of native_simulated_session_test's
//               RestrictedSysarchState, reused unchanged). The file is byte-identical from before the open to after the close, no file
//               appears, and no thread is left behind.
// NOT covered (reported): a database whose primary stays read_only under L5 (no production setter of the durable read_only state:
// SB_CLARIFY_FILESPACE_READ_ONLY_SETTER_GAP; PAMA-not-good has no production trigger on a verified file); the SBsql embedded client's own
// attach of a memory_simulated session (it refuses transaction number 0: PARSER_SERVER_IPC.ATTACH_TRANSACTION_REQUIRED, pinned below as
// the current behaviour, a parser-side gap).
// TEST-ONLY seams used: EmbeddedEngineClient::OwnEngineStateForTest (SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM, the test-only library),
// SbsqlTestWireSessionTestAccess (SB_SBSQL_TEST_WIRE_SESSION_TEST_ACCESS), and the fixtures' own loop seams (SB_NATIVE_LOOP_TEST_SEAMS).
#define SB_NATIVE_SIMULATED_SESSION_FIXTURE_ONLY 1
#include "native_simulated_session_test.cpp"

#include "embedded/embedded_engine_client.hpp"
#include "wire/sbsql_test_wire.hpp"

#include <dirent.h>

namespace scratchbird::parser::sbsql {
struct SbsqlTestWireSessionTestAccess {
  [[gnu::noinline]] static SessionContext& Session(SbsqlTestWireSession& wire) { return wire.session_; }
  [[gnu::noinline]] static EmbeddedEngineClient* Client(SbsqlTestWireSession& wire) { return wire.embedded_client_.get(); }
  [[gnu::noinline]] static void SetUntypedNullTextDefault(SbsqlTestWireSession& wire, bool on) { wire.untyped_null_text_default_ = on; }
};
}  // namespace scratchbird::parser::sbsql

namespace {
namespace es = scratchbird::parser::sbsql;

// The threads of this process: tid -> name (from /proc/self/task/<tid>/comm).
std::map<std::string, std::string> Threads() {
  std::map<std::string, std::string> out;
  DIR* dir = ::opendir("/proc/self/task");
  Check(dir != nullptr, "/proc/self/task is readable");
  while (const auto* entry = ::readdir(dir)) {
    const std::string tid = entry->d_name;
    if (tid == "." || tid == "..") continue;
    std::ifstream comm("/proc/self/task/" + tid + "/comm");
    std::string name;
    std::getline(comm, name);
    out[tid] = name;
  }
  ::closedir(dir);
  return out;
}
bool HasThreadNamed(const std::map<std::string, std::string>& threads, const std::string& name) {
  for (const auto& [_, n] : threads)
    if (n == name) return true;
  return false;
}
std::string ThreadList(const std::map<std::string, std::string>& threads) {
  std::string out;
  for (const auto& [tid, n] : threads) out += tid + ":" + n + " ";
  return out;
}

// One embedded SBsql session: the REAL wire session over the client it builds (embedded_engine_direct), which opens the database itself.
struct EmbeddedSbsql {
  es::ParserConfig config;
  es::ParserMetrics metrics;
  es::SblrTemplateCache cache;
  std::unique_ptr<es::SbsqlTestWireSession> wire;
  es::EmbeddedEngineClient* client = nullptr;
  explicit EmbeddedSbsql(const fs::path& path) {
    config.parser_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000003114");
    config.bundle_contract_id = "sbp_sbsql@native-embedded-startup";
    config.build_id = "native-embedded-startup";
    config.embedded_engine_direct = true;
    config.embedded_database_path = path.string();
    wire = std::make_unique<es::SbsqlTestWireSession>(config, &metrics, &cache);
    client = es::SbsqlTestWireSessionTestAccess::Client(*wire);
    Check(client != nullptr, "the wire session built its embedded client");
  }
  es::SessionContext& session() { return es::SbsqlTestWireSessionTestAccess::Session(*wire); }
  bool Login(es::MessageVectorSet* messages) {
    srv::NativeLoginThrottle().Clear();
    es::AuthCredentialEnvelope credentials;
    credentials.principal = std::string(kBootstrapName);
    credentials.credential_evidence = std::string(kBootstrapPassword);
    credentials.credential_evidence_present = true;
    credentials.requested_language = "en";
    credentials.application_name = "native_embedded_startup_test";
    return client->AuthenticateAndAttach(credentials, &session(), messages);
  }
};
std::string Codes(const es::MessageVectorSet& messages) {
  std::string out;
  for (const auto& d : messages.diagnostics) out += d.code + " ";
  return out;
}

// The served loop of the engine state the CLIENT opened (never one the test opened).
std::shared_ptr<srv::NativeDatabaseLoop> ClientLoop(es::EmbeddedEngineClient& client, const fs::path& path) {
  const auto* state = client.OwnEngineStateForTest();
  Check(state != nullptr, "the client opened its own engine state (no external engine bound)");
  auto loop = srv::ServedNativeLoopFor(*state, path.string());
  Check(loop != nullptr, "the client's engine state serves the native database loop");
  return loop;
}
srv::NativeWriteGateEntry PrimaryEntry(srv::NativeDatabaseLoop& loop) {
  for (const auto& e : loop.WriteGateEntries())
    if (e.primary) return e;
  Check(false, "the gate lists the primary filespace");
  return {};
}

int EmbeddedNormal(const fs::path& path) {
  served.path = path;
  served.directory = path.parent_path();
  const auto threads_before = Threads();
  Check(!HasThreadNamed(threads_before, "sb-l5") && !HasThreadNamed(threads_before, "sb-db-loop"), "no engine thread before the open");
  {
    EmbeddedSbsql sbsql(path);
    es::MessageVectorSet messages;
    const bool logged_in = sbsql.Login(&messages);
    Check(logged_in && sbsql.session().authenticated, "the embedded client opens the database and logs in: " + Codes(messages));
    const auto during = Threads();
    Check(HasThreadNamed(during, "sb-l5"), "L5 runs in the embedded process (an sb-l5 thread): " + ThreadList(during));
    Check(HasThreadNamed(during, "sb-db-loop"), "the database loop runs (an sb-db-loop thread)");
    auto loop = ClientLoop(*sbsql.client, path);
    Check(loop->serving_state() == srv::NativeServingState::serving, "the database is serving");
    Check(loop->WriteGatePassEnded(), "the startup gate pass is SEALED when the open returns");
    Check(loop->PrimaryWritable(), "the write gate opened the primary during the pass (it is read_write)");
    const auto primary = PrimaryEntry(*loop);
    const auto again = loop->SubmitOpenWriteGate(primary.filespace_uuid).get();
    Check(again.error == srv::NativeLoopTransactionError::write_gate_not_read_only &&
              std::string(srv::NativeLoopTransactionErrorCode(again.error)) == "DATABASE.WRITE_GATE_NOT_READ_ONLY",
          std::string("a later OpenWriteGate of the primary is refused (already read_write): ") + srv::NativeLoopTransactionErrorCode(again.error));
    // A DURABLE session, as under the server: its begin is written (the TIP word reads active offline, through the test's own decoder).
    const auto order = sbsql.session().local_transaction_id;
    Check(order != 0, "the bootstrap login's transaction is durable (number " + std::to_string(order) + ")");
    const auto facts = srv::ServedNativeFactsFor(*sbsql.client->OwnEngineStateForTest(), path.string());
    Check(facts != nullptr, "the client's engine published the served facts");
    const auto inventory = off::ReadInventory(path, static_cast<std::uint32_t>(facts->page_size_bytes));
    const auto word = inventory.words.find(order);
    Check(word != inventory.words.end() && word->second.state == pgs::TipStateCode::active,
          "the session's begin was WRITTEN: its TIP word reads active offline");
    // A read through the REAL SBsql pipeline over this client.
    const auto ran = sbsql.wire->RunPipeline("SELECT 1", true);
    std::vector<std::uint32_t> oids;
    std::vector<std::vector<std::optional<std::string>>> rows;
    std::string codes;
    for (const auto& d : ran.messages.diagnostics) codes += d.code + " ";
    Check(ran.accepted && !ran.messages.has_errors(), "`SELECT 1` runs through the SBsql pipeline on the embedded-opened database: " + codes);
    Check(es::DecodePublicResultRowsForTest(ran.server_result_payload, &oids, &rows) && rows.size() == 1 && rows[0].size() == 1 && rows[0][0] &&
              *rows[0][0] == "1",
          "and returns one row, 1");
    es::MessageVectorSet ended;
    (void)sbsql.wire->DisconnectExecutionRoute(&ended);
    loop.reset();
  }
  const auto threads_after = Threads();
  Check(!HasThreadNamed(threads_after, "sb-l5") && !HasThreadNamed(threads_after, "sb-db-loop"),
        "closing the client stopped L5 and closed the database loop: " + ThreadList(threads_after));
  Check(threads_after == threads_before, "no thread is left behind (the same threads as before the open): before " + ThreadList(threads_before) +
                                             "after " + ThreadList(threads_after));
  std::cout << "EMBEDDED_OK checks=" << checks << " state=normal" << std::endl;
  return 0;
}

int EmbeddedRestricted(const fs::path& path) {
  served.path = path;
  served.directory = path.parent_path();
  const auto image_before = Image(path);
  const auto listing_before = ListingOf(served.directory);
  const auto threads_before = Threads();
  {
    EmbeddedSbsql sbsql(path);
    es::MessageVectorSet messages;
    // The client's own attach of a memory_simulated session: the open runs (the server's steps), the engine approves a SIMULATED session
    // (number 0), and the SBsql embedded client's attach decoder refuses number 0. Pinned as the CURRENT behaviour (a parser-side gap,
    // reported): the engine-side checks below use the same server handlers the client calls.
    const bool logged_in = sbsql.Login(&messages);
    Check(!logged_in && Codes(messages).find("PARSER_SERVER_IPC.ATTACH_TRANSACTION_REQUIRED") != std::string::npos,
          "the embedded client's attach refuses the simulated session's number 0 (current parser gap): " + Codes(messages));
    const auto during = Threads();
    Check(!HasThreadNamed(during, "sb-l5"), "a restricted database runs no L5 (the server's no-L5 branch): " + ThreadList(during));
    Check(HasThreadNamed(during, "sb-db-loop"), "the database loop runs");
    auto loop = ClientLoop(*sbsql.client, path);
    Check(loop->serving_state() == srv::NativeServingState::restricted, "the database is restricted");
    Check(loop->WriteGatePassEnded(), "the startup gate pass is SEALED (no L5: the server's no-L5 branch sealed it)");
    Check(!loop->PrimaryWritable(), "the primary is not writable");
    const auto gate = loop->SubmitOpenWriteGate(PrimaryEntry(*loop).filespace_uuid).get();
    Check(gate.error != srv::NativeLoopTransactionError::none && !loop->PrimaryWritable(),
          std::string("a later OpenWriteGate of the primary is refused: ") + srv::NativeLoopTransactionErrorCode(gate.error));
    // The engine-side checks on THIS engine state (a copy of the client's, sharing its runtime; released before the client closes).
    served.started = {};
    served.started.state = *sbsql.client->OwnEngineStateForTest();
    served.loop = loop.get();
    served.facts = srv::ServedNativeFactsFor(served.started.state, path.string());
    Check(served.facts != nullptr && served.facts->CurrentServingState() == api::NativeServedServingState::restricted,
          "the client's engine published the restricted facts");
    served.database = served.facts->database_uuid;
    srv::NativeLoginThrottle().Clear();
    RestrictedSysarchState();
    served.facts.reset();
    served.loop = nullptr;
    served.started = {};
    loop.reset();
  }
  const auto threads_after = Threads();
  Check(!HasThreadNamed(threads_after, "sb-db-loop"), "closing the client closed the database loop: " + ThreadList(threads_after));
  Check(threads_after == threads_before, "no thread is left behind: before " + ThreadList(threads_before) + "after " + ThreadList(threads_after));
  Check(Image(path) == image_before, "the restricted file is byte-identical from before the embedded open to after the close");
  Check(ListingOf(served.directory) == listing_before, "and no file appeared");
  std::cout << "EMBEDDED_OK checks=" << checks << " state=restricted" << std::endl;
  return 0;
}

void RunEmbedded(const std::string& self, const fs::path& root, std::uint32_t page_size, const std::string& state) {
  const std::string tag = "[" + std::to_string(page_size) + "] ";
  const auto dir = root / (state + std::to_string(page_size));
  fs::create_directory(dir);
  const auto path = dir / "embedded.sdb";
  int status = 0;
  const std::string material = SB_NATIVE_LOGIN_MATERIAL_TEST_BIN;
  const auto created = Capture("'" + material + "' create '" + path.string() + "' " + std::to_string(page_size), &status);
  Check(status == 0 && created.starts_with("CREATED "), tag + state + ": create: " + created);
  if (state == "restricted")
    Check(Capture(std::string("'") + SB_NATIVE_SERVING_TEST_BIN + "' fixture '" + path.string() + "' audit_damaged", &status).find("FIXTURE ok") !=
                  std::string::npos && status == 0,
          tag + "the native_serving fixture damaged the audit chain");
  const auto start = std::chrono::steady_clock::now();
  const auto out = Capture("'" + self + "' embedded '" + path.string() + "' " + state + " " + Field(created, "bootstrap") + " " + Field(created, "service"),
                           &status);
  const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  Check(status == 0 && out.find("EMBEDDED_OK") != std::string::npos, tag + state + ": embedded child: " + out.substr(0, 3000));
  Check(out.find(kBootstrapPassword) == std::string::npos && created.find(kBootstrapPassword) == std::string::npos, tag + "no test password in any child output");
  std::printf("%s%s: %.1f s\n", tag.c_str(), state.c_str(), seconds);
  fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 6 && std::string(argv[1]) == "embedded") {
    served.bootstrap = FromHex(argv[4]);
    served.service = FromHex(argv[5]);
    const std::string state = argv[3];
    if (state == "normal") return EmbeddedNormal(argv[2]);
    if (state == "restricted") return EmbeddedRestricted(argv[2]);
    return 2;
  }
  if (argc == 3 && std::string(argv[1]) == "size") {
    const std::string self = fs::read_symlink("/proc/self/exe").string();
    scratchbird::tests::OwnedTempDirectory artifacts;
    const auto size = static_cast<std::uint32_t>(std::stoul(argv[2]));
    RunEmbedded(self, artifacts.path(), size, "normal");
    RunEmbedded(self, artifacts.path(), size, "restricted");
    artifacts.Cleanup();
    std::printf("native_embedded_startup: %d driver checks passed\n", checks);
    return 0;
  }
  return 2;
}
