// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19, A = 1, B = 1, C = 1). A server opens exactly ONE
// database. A client connected to it creates a new standalone database file through it (the detached create: the SBsql worker's
// EmbeddedEngineClient::CreateDatabaseDetached -> the server's PlanCreateNamesForEmbedded / CreateDatabaseDetachedForEmbedded ->
// the engine's EnginePlanCreateNames / EngineCreateLifecycle); the server writes the file, closes it and returns its UUID and
// path; it NEVER opens it. Only another server process or an embedded client opens it. One child process per scenario (the
// process crypto owner is once per process, as in SBsrv). Page size 16384.
//   host    (1) the create, from an authenticated session on a running embedded host (L5 and the database loop running, a forged
//               filespace member admitted): ok, UUID + path; the host's state is unchanged (hosted databases, runtimes, ownership
//               locks, loop state and serving state, the startup pass, the sb-l5 / sb-db-loop threads, the session's transaction),
//               and the host never opened the new file (no descriptor of this process names it, this process holds no flock on
//               it, no file other than it appeared);
//           (3) a target that is the host's own file (by its path, a symlink, a hard link) or its filespace member is refused
//               DATABASE.CREATE_TARGET_IS_HOST_FILE with the class token, the host undamaged (same file identity and size, still
//               serving, SELECT 1 still runs); an unrelated existing file keeps the O_EXCL refusal (DATABASE.CREATE_FAILED);
//           (4) planned names through the route: every request-level case-variant case of native_create_lifecycle_api (10) and the
//               reserved ROOT as root / Root are refused by the PARSER with their SBSQL.CREATE.* codes before any create is sent
//               (no file); the same requests sent to the server route WITHOUT the parser step are created by the byte-exact
//               engine; the service principal named exactly ROOT is still the engine's refusal;
//           (5) CREATE DATABASE as a session statement through the real SBsql pipeline is still refused (Q125), no file.
//   open    (2) the created file, opened by a FRESH embedded client in a new process: logs in, serves, SELECT 1. Also two of the raw
//               engine-accepted files (service root; bootstrap nodeservice beside service NodeService).
//   sbsrv   (2) the created file, opened by a second server process (the real SBsrv binary): it reaches its SBPS endpoint.
// TEST-ONLY seams used: EmbeddedEngineClient::OwnEngineStateForTest / OwnRegistryForTest (SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM),
// SbsqlTestWireSessionTestAccess (SB_SBSQL_TEST_WIRE_SESSION_TEST_ACCESS). The member is forged by tests/support/native_member_forge.hpp
// (production writers; the engine's ADD FILESPACE is not used here).
#define SB_NATIVE_SIMULATED_SESSION_FIXTURE_ONLY 1
#include "native_simulated_session_test.cpp"

#include "embedded/embedded_engine_client.hpp"
#include "wire/sbsql_test_wire.hpp"
#include "local_password_verifier.hpp"
#include "../support/native_member_forge.hpp"
#include "../support/native_database_create_fixture.hpp"
#include "engine/sblr/sblr_dispatch.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <thread>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>

namespace scratchbird::parser::sbsql {
struct SbsqlTestWireSessionTestAccess {
  [[gnu::noinline]] static SessionContext& Session(SbsqlTestWireSession& wire) { return wire.session_; }
  [[gnu::noinline]] static EmbeddedEngineClient* Client(SbsqlTestWireSession& wire) { return wire.embedded_client_.get(); }
};
}  // namespace scratchbird::parser::sbsql

namespace {
namespace es = scratchbird::parser::sbsql;

constexpr std::uint32_t kPageSize = 16384;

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
int CountThreads(const std::string& name) {
  int n = 0;
  for (const auto& [_, t] : Threads())
    if (t == name) ++n;
  return n;
}
// Every descriptor of this process whose target is `path` (by device and inode).
int DescriptorsOn(const fs::path& path) {
  struct stat want {};
  if (::stat(path.c_str(), &want) != 0) return 0;
  int n = 0;
  for (const auto& entry : fs::directory_iterator("/proc/self/fd")) {
    struct stat got {};
    if (::stat(entry.path().c_str(), &got) == 0 && got.st_dev == want.st_dev && got.st_ino == want.st_ino) ++n;
  }
  return n;
}
// The flocks process `holder` (default: this process) holds on `path` (/proc/locks: FLOCK, the pid, the file's major:minor:inode).
int FlocksOn(const fs::path& path, pid_t holder = ::getpid()) {
  struct stat want {};
  if (::stat(path.c_str(), &want) != 0) return 0;
  char id[64];
  std::snprintf(id, sizeof id, "%02x:%02x:%llu", major(want.st_dev), minor(want.st_dev), static_cast<unsigned long long>(want.st_ino));
  std::ifstream locks("/proc/locks");
  std::string line;
  int n = 0;
  while (std::getline(locks, line)) {
    std::istringstream f(line);
    std::string ordinal, type, advisory, mode, pid, identity;
    f >> ordinal >> type;
    if (type == "->") f >> type;
    f >> advisory >> mode >> pid >> identity;
    if (type == "FLOCK" && identity == id && pid == std::to_string(holder)) ++n;
  }
  return n;
}
std::vector<std::string> Names(const fs::path& dir) {
  std::vector<std::string> out;
  for (const auto& e : fs::directory_iterator(dir)) out.push_back(e.path().filename().string());
  std::sort(out.begin(), out.end());
  return out;
}

struct EmbeddedSbsql {
  es::ParserConfig config;
  es::ParserMetrics metrics;
  es::SblrTemplateCache cache;
  std::unique_ptr<es::SbsqlTestWireSession> wire;
  es::EmbeddedEngineClient* client = nullptr;
  explicit EmbeddedSbsql(const fs::path& path) {
    config.parser_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000003215");
    config.bundle_contract_id = "sbp_sbsql@native-create-detached";
    config.build_id = "native-create-detached";
    config.embedded_engine_direct = true;
    config.embedded_database_path = path.string();
    // The embedding program is the server: it supplies the server's pack roots (SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR).
    config.embedded_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
    config.embedded_resource_seed_pack_root = scratchbird::tests::DefaultNativeFixtureResourcePackRoot();
    wire = std::make_unique<es::SbsqlTestWireSession>(config, &metrics, &cache);
    client = es::SbsqlTestWireSessionTestAccess::Client(*wire);
    Check(client != nullptr, "the wire session built its embedded client");
  }
  es::SessionContext& session() { return es::SbsqlTestWireSessionTestAccess::Session(*wire); }
  bool Login(std::string_view principal, es::MessageVectorSet* messages) {
    srv::NativeLoginThrottle().Clear();
    es::AuthCredentialEnvelope credentials;
    credentials.principal = std::string(principal);
    credentials.credential_evidence = std::string(kBootstrapPassword);
    credentials.credential_evidence_present = true;
    credentials.requested_language = "en";
    credentials.application_name = "native_create_detached_test";
    return client->AuthenticateAndAttach(credentials, &session(), messages);
  }
  bool SelectOne() {
    const auto ran = wire->RunPipeline("SELECT 1", true);
    std::vector<std::uint32_t> oids;
    std::vector<std::vector<std::optional<std::string>>> rows;
    return ran.accepted && !ran.messages.has_errors() && es::DecodePublicResultRowsForTest(ran.server_result_payload, &oids, &rows) &&
           rows.size() == 1 && rows[0].size() == 1 && rows[0][0] && *rows[0][0] == "1";
  }
};
std::string Codes(const es::MessageVectorSet& messages) {
  std::string out;
  for (const auto& d : messages.diagnostics) {
    out += d.code;
    for (const auto& f : d.fields) out += "[" + f.name + "=" + f.value + "]";
    out += " ";
  }
  return out;
}
std::string Verifier() {
  std::string verifier;
  Check(scratchbird::core::crypto::DeriveLocalPasswordVerifier(kBootstrapPassword, &verifier), "the bootstrap verifier is derived");
  return verifier;
}
es::DetachedCreateDatabaseSpec Spec(const fs::path& target, const std::string& bootstrap = std::string(kBootstrapName),
                                    const std::string& service = "NodeService", const std::string& name = "detached_database") {
  es::DetachedCreateDatabaseSpec spec;
  spec.target_path = target.string();
  spec.database_name = name;
  std::copy(cat::kCatalogLanguage_en.bytes.begin(), cat::kCatalogLanguage_en.bytes.end(), spec.database_language.begin());
  spec.page_size_bytes = kPageSize;
  spec.total_pages = scratchbird::tests::NativeFixtureDefaultTotalPages(kPageSize);
  spec.bootstrap_principal_name = bootstrap;
  spec.bootstrap_credential_fingerprint = Verifier();
  spec.internal_service_principal_name = service;
  return spec;
}

// The host's observable state: what a create inside it must not change.
struct HostState {
  std::size_t databases = 0, runtimes = 0, locks = 0;
  int l5 = 0, loops = 0;
  srv::NativeLoopState loop_state{};
  srv::NativeServingState serving{};
  bool pass_ended = false, primary_writable = false;
  std::uint64_t local_transaction = 0;
  std::string transaction;
  std::size_t host_descriptors = 0;
  bool operator==(const HostState&) const = default;
};
std::string Show(const HostState& s) {
  return "databases=" + std::to_string(s.databases) + " runtimes=" + std::to_string(s.runtimes) + " locks=" + std::to_string(s.locks) +
         " l5=" + std::to_string(s.l5) + " loops=" + std::to_string(s.loops) + " loop_state=" + std::to_string(static_cast<int>(s.loop_state)) +
         " serving=" + std::to_string(static_cast<int>(s.serving)) + " pass_ended=" + std::to_string(s.pass_ended) +
         " primary_writable=" + std::to_string(s.primary_writable) + " txn=" + std::to_string(s.local_transaction) + " host_fds=" +
         std::to_string(s.host_descriptors);
}
HostState Observe(EmbeddedSbsql& host, const fs::path& host_path) {
  HostState s;
  const auto* state = host.client->OwnEngineStateForTest();
  Check(state != nullptr, "the host client opened its own engine state");
  s.databases = state->databases.size();
  s.runtimes = state->database_runtimes.size();
  s.locks = state->database_ownership_locks.size();
  s.l5 = CountThreads("sb-l5");
  s.loops = CountThreads("sb-db-loop");
  auto loop = srv::ServedNativeLoopFor(*state, host_path.string());
  Check(loop != nullptr, "the host serves its native database loop");
  s.loop_state = loop->state();
  s.serving = loop->serving_state();
  s.pass_ended = loop->WriteGatePassEnded();
  s.primary_writable = loop->PrimaryWritable();
  s.local_transaction = host.session().local_transaction_id;
  s.transaction = Hex(host.session().transaction_uuid);
  s.host_descriptors = static_cast<std::size_t>(DescriptorsOn(host_path));
  return s;
}

// ---- the host child ------------------------------------------------------------------------------------------------------------
int HostMode(const fs::path& host_path, const fs::path& member_path, const fs::path& out) {
  served.path = host_path;
  served.directory = host_path.parent_path();
  EmbeddedSbsql host(host_path);
  es::MessageVectorSet messages;
  Check(host.Login(kBootstrapName, &messages) && host.session().authenticated, "the host opens and the bootstrap logs in: " + Codes(messages));
  Check(CountThreads("sb-l5") == 1 && CountThreads("sb-db-loop") == 1, "the host runs L5 and one database loop");
  Check(FlocksOn(host_path) >= 1, "the host holds the ownership flock on its own file");
  Check(FlocksOn(member_path) >= 1, "the host admitted the forged filespace member (it holds the member's flock)");
  const auto before = Observe(host, host_path);
  Check(before.serving == srv::NativeServingState::serving, "the host is serving");
  const auto host_identity = [&] {
    struct stat st {};
    Check(::stat(host_path.c_str(), &st) == 0, "stat the host file");
    return std::to_string(st.st_dev) + ":" + std::to_string(st.st_ino);  // the file's identity (its size may grow under PAMA)
  };
  const auto host_before = host_identity();

  // (1) the detached create.
  const auto target = out / "created.sdb";
  const auto names_before = Names(out);
  const auto made = host.client->CreateDatabaseDetached(host.session(), Spec(target));
  Check(made.ok && made.sent, "(1) the detached create through the connected server succeeds: " + made.code + " " + Codes(made.messages));
  Check(made.path == target.string() && made.database_uuid != std::array<std::uint8_t, 16>{}, "(1) it returns the new database's UUID and path");
  Check(fs::is_regular_file(target) && fs::file_size(target) > 0, "(1) the file exists");
  auto names_after = Names(out);
  Check(names_after.size() == names_before.size() + 1 && std::count(names_after.begin(), names_after.end(), "created.sdb") == 1,
        "(1) exactly one file appeared: the database (no lock, owner or side file)");
  Check(DescriptorsOn(target) == 0, "(1) no descriptor of the host process names the new file (written and closed)");
  Check(FlocksOn(target) == 0, "(1) the host process holds no flock on the new file");
  const auto after = Observe(host, host_path);
  Check(after == before, "(1) the host's state is unchanged: before " + Show(before) + " / after " + Show(after));
  Check(host_identity() == host_before, "(1) the host file is the same file (device and inode)");
  Check(host.SelectOne(), "(1) the host still serves SELECT 1");

  // (3) host-file targets.
  const auto host_refused = [&](const fs::path& t, const char* detail, const std::string& what) {
    const auto names = Names(t.parent_path());
    const auto r = host.client->CreateDatabaseDetached(host.session(), Spec(t));
    Check(!r.ok && r.sent && r.code == "DATABASE.CREATE_TARGET_IS_HOST_FILE" && Codes(r.messages).find(detail) != std::string::npos,
          "(3) " + what + ": refused DATABASE.CREATE_TARGET_IS_HOST_FILE " + detail + ": " + r.code + " " + Codes(r.messages));
    Check(Codes(r.messages).find(t.string()) == std::string::npos && Codes(r.messages).find(kBootstrapName) == std::string::npos,
          "(3) the refusal names no path and no name");
    Check(Names(t.parent_path()) == names, "(3) no file appeared");
  };
  host_refused(host_path, "create_target_is_host_database_file", "the host's own file by its path");
  const auto link = out / "host-link.sdb";
  fs::create_symlink(host_path, link);
  host_refused(link, "create_target_is_host_database_file", "a symlink to the host's file");
  const auto hard = host_path.parent_path() / "host-hard.sdb";
  fs::create_hard_link(host_path, hard);
  host_refused(hard, "create_target_is_host_database_file", "a hard link to the host's file");
  host_refused(member_path, "create_target_is_a_native_data_file_this_server_holds", "the host's filespace member");
  fs::remove(link);
  fs::remove(hard);
  {
    const auto other = out / "unrelated.bin";
    { std::ofstream(other, std::ios::binary) << "x"; }
    const auto r = host.client->CreateDatabaseDetached(host.session(), Spec(other));
    Check(!r.ok && r.code == "DATABASE.CREATE_FAILED" && fs::file_size(other) == 1,
          "(3) an unrelated existing file keeps the O_EXCL refusal (DATABASE.CREATE_FAILED), untouched: " + r.code);
    fs::remove(other);
  }
  Check(Observe(host, host_path) == before, "(3) the host's state is unchanged after the refusals");
  Check(host_identity() == host_before && FlocksOn(host_path) >= 1 && FlocksOn(member_path) >= 1,
        "(3) the host file and its member are still the host's (same identity, flocks held)");
  Check(host.SelectOne(), "(3) the host still serves SELECT 1 (undamaged)");

  // (4) planned names through the route: the parser refuses, the byte-exact engine creates the same request.
  struct Case {
    const char* label;
    std::string bootstrap, service, database, code;
  };
  const std::string db = "detached_database";
  const std::vector<Case> cases = {
      {"bootstrap-dba", "dba", "NodeService", db, "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_GROUP_NAME"},
      {"bootstrap-role_sysarch", "role_sysarch", "NodeService", db, "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_ROLE_NAME"},
      {"service-Public", std::string(kBootstrapName), "Public", db, "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_GROUP_NAME"},
      {"service-agent_metrics_read", std::string(kBootstrapName), "agent_metrics_read", db, "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_ROLE_NAME"},
      {"bootstrap-Alert_Manager", "Alert_Manager", "NodeService", db, "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME"},
      {"bootstrap-ALERT_MANAGER", "ALERT_MANAGER", "NodeService", db, "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME"},
      {"service-Alert_Manager", std::string(kBootstrapName), "Alert_Manager", db, "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME"},
      {"bootstrap-nodeservice", "nodeservice", "NodeService", db, "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_SERVICE_PRINCIPAL_NAME"},
      {"database-SYS", std::string(kBootstrapName), "NodeService", "SYS", "SBSQL.CREATE.DATABASE_NAME_IS_SCHEMA_NAME"},
      {"database-Filespace_0", std::string(kBootstrapName), "NodeService", "Filespace_0", "SBSQL.CREATE.DATABASE_NAME_IS_FILESPACE_NAME"},
      {"service-root", std::string(kBootstrapName), "root", db, "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_RESERVED_NAME"},
      {"service-Root", std::string(kBootstrapName), "Root", db, "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_RESERVED_NAME"},
  };
  const auto* registry = host.client->OwnRegistryForTest();
  Check(registry != nullptr, "the host client's own session registry");
  for (const auto& c : cases) {
    const auto dir = out / c.label;
    fs::create_directory(dir);
    const auto spec = Spec(dir / "case.sdb", c.bootstrap, c.service, c.database);
    const auto r = host.client->CreateDatabaseDetached(host.session(), spec);
    const auto codes = Codes(r.messages);
    Check(!r.ok && !r.sent && r.code == c.code && Names(dir).empty(),
          std::string("(4) ") + c.label + ": the parser refuses " + c.code + " before any create is sent, no file: " + r.code + " " + codes);
    Check(codes.find(c.bootstrap) == std::string::npos && codes.find(c.service) == std::string::npos &&
              (c.database == db || codes.find(c.database) == std::string::npos),
          std::string("(4) ") + c.label + ": the refusal names no name");
    // The same request, sent to the server route WITHOUT the parser step: the engine is byte-exact and creates it.
    srv::DetachedCreateDatabaseRequest raw;
    raw.target_path = spec.target_path;
    raw.database_name = spec.database_name;
    std::copy(spec.database_language.begin(), spec.database_language.end(), raw.database_language.bytes.begin());
    raw.page_size_bytes = spec.page_size_bytes;
    raw.total_pages = spec.total_pages;
    raw.bootstrap_principal_name = spec.bootstrap_principal_name;
    raw.bootstrap_credential_fingerprint = spec.bootstrap_credential_fingerprint;
    raw.internal_service_principal_name = spec.internal_service_principal_name;
    const auto engine = srv::CreateDatabaseDetachedForEmbedded(registry, host.session().session_uuid, raw);
    std::string ecodes;
    for (const auto& d : engine.engine.diagnostics) ecodes += d.code + ":" + d.detail + " ";
    Check(engine.engine.ok && fs::is_regular_file(dir / "case.sdb") && Names(dir).size() == 1,
          std::string("(4) ") + c.label + ": the same names sent raw to the engine are accepted (byte-exact), one file: " + ecodes);
  }
  {
    // ROOT exactly is still the engine's refusal (byte-exact), with or without the parser.
    const auto dir = out / "service-ROOT";
    fs::create_directory(dir);
    const auto r = host.client->CreateDatabaseDetached(host.session(), Spec(dir / "case.sdb", std::string(kBootstrapName), "ROOT"));
    // The engine's own byte-exact refusal comes first here: the names-only plan the parser asks for is refused before any name is
    // returned (DATABASE.CREATE_PRINCIPAL_INVALID internal_service_principal_name_is_reserved_name), so no create is sent.
    Check(!r.ok && r.code == "DATABASE.CREATE_PRINCIPAL_INVALID" && Codes(r.messages).find("internal_service_principal_name_is_reserved_name") !=
                                                                         std::string::npos &&
              !r.sent && Names(dir).empty(),
          "(4) service ROOT: the engine refuses the reserved name itself (byte-exact) at the plan, nothing sent, no file: " + r.code + " " +
              Codes(r.messages));
    srv::DetachedCreateDatabaseRequest raw;
    const auto spec = Spec(dir / "case.sdb", std::string(kBootstrapName), "ROOT");
    raw.target_path = spec.target_path;
    raw.database_name = spec.database_name;
    std::copy(spec.database_language.begin(), spec.database_language.end(), raw.database_language.bytes.begin());
    raw.page_size_bytes = spec.page_size_bytes;
    raw.total_pages = spec.total_pages;
    raw.bootstrap_principal_name = spec.bootstrap_principal_name;
    raw.bootstrap_credential_fingerprint = spec.bootstrap_credential_fingerprint;
    raw.internal_service_principal_name = spec.internal_service_principal_name;
    const auto engine = srv::CreateDatabaseDetachedForEmbedded(registry, host.session().session_uuid, raw);
    Check(!engine.engine.ok && !engine.engine.diagnostics.empty() && engine.engine.diagnostics.front().code == "DATABASE.CREATE_PRINCIPAL_INVALID" &&
              Names(dir).empty(),
          "(4) service ROOT sent raw: the engine refuses it (byte-exact reserved name), DATABASE.CREATE_PRINCIPAL_INVALID, no file");
  }
  Check(Observe(host, host_path) == before, "(4) the host's state is unchanged after every planned-name case");

  // (5) CREATE DATABASE as a session statement: still refused (Q125), no file.
  {
    const auto dir = out / "statement";
    fs::create_directory(dir);
    const auto ran = host.wire->RunPipeline("CREATE DATABASE '" + (dir / "s.sdb").string() + "'", true);
    std::string codes;
    for (const auto& d : ran.messages.diagnostics) codes += d.code + " ";
    Check((!ran.accepted || ran.messages.has_errors()) && Names(dir).empty(),
          "(5) CREATE DATABASE as a session statement is refused (Q125), no file: " + codes);
    std::cout << "STATEMENT_CODES " << codes << std::endl;
    Check(codes.find("SBSQL.CREATE_DATABASE.EMBEDDED_DATABASE_OPEN") != std::string::npos,
          "(5) the text is refused as an embedded client with its database open (2026-12-20 routing): " + codes);
    // UPDATE 2026-12-20 (owner: SB_CREATE_TWO_PATHS / SB_CREATE_DATABASE_TEXT): CREATE DATABASE text is now taken BEFORE lowering
    // and routed; this host is an embedded client WITH its database open, which is neither of the two create paths, so it is refused
    // SBSQL.CREATE_DATABASE.EMBEDDED_DATABASE_OPEN (still no file, the session's transaction untouched). OLD comment, kept:
    // The SQL text above is refused by the parser's lowering (SBLR.OPERATION.NONCANONICAL), before the server's guard. The guard itself
    // (SB_CREATE_DATABASE_NOT_ON_SESSION_ROUTE, Q125/Q132): the create opcode (5128) dispatched with a receipt-bearing context is refused
    // DATABASE.CREATE_NOT_ON_SESSION_ROUTE before validation and before any file work. The receipt UUID here is the test's stand-in (the
    // marker every receipt-derived context carries); the context names a NEW target so only the guard can stop it.
    namespace sblr = scratchbird::engine::sblr;
    sblr::SblrDispatchRequest request;
    request.context.request_id = "q125-session-create";
    request.context.security_context_present = true;
    request.context.database_path = (dir / "receipt.sdb").string();
    request.context.statement_receipt_uuid = *scratchbird::core::uuid::IssueRuntimeIdentityV7();
    request.context.server_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
    request.context.server_resource_seed_pack_root = scratchbird::tests::DefaultNativeFixtureResourcePackRoot();
    request.envelope.opcode_code = 5128;
    request.envelope.opcode = "SBLR_LIFECYCLE_CREATE_DATABASE";
    request.envelope.operation_id = "lifecycle.create_database";
    const auto dispatched = sblr::DispatchSblrOperation(request);
    bool coded = false;
    for (const auto& d : dispatched.api_result.diagnostics) coded = coded || d.code == "DATABASE.CREATE_NOT_ON_SESSION_ROUTE";
    Check(!dispatched.api_result.ok && !dispatched.dispatched_to_api && coded && Names(dir).empty(),
          "(5) the create opcode under a receipt-bearing (session statement) context is refused DATABASE.CREATE_NOT_ON_SESSION_ROUTE, no file");
  }
  Check(Observe(host, host_path) == before, "(5) the host's state is unchanged");
  Check(host.SelectOne(), "the host still serves SELECT 1 at the end");
  {
    es::MessageVectorSet ended;
    (void)host.wire->DisconnectExecutionRoute(&ended);  // as native_embedded_startup: end the session before the client closes
  }
  p::Uuid created_uuid;
  std::copy(made.database_uuid.begin(), made.database_uuid.end(), created_uuid.bytes.begin());
  std::cout << "HOST_OK checks=" << checks << " database=" << Hex(created_uuid) << std::endl;
  return 0;
}

// ---- a fresh embedded client opens a created file --------------------------------------------------------------------------------
int OpenMode(const fs::path& path, const std::string& principal) {
  served.path = path;
  served.directory = path.parent_path();
  EmbeddedSbsql client(path);
  es::MessageVectorSet messages;
  Check(client.Login(principal, &messages) && client.session().authenticated,
        "(2) a fresh embedded client opens the created file and logs in: " + Codes(messages));
  auto loop = srv::ServedNativeLoopFor(*client.client->OwnEngineStateForTest(), path.string());
  Check(loop != nullptr && loop->serving_state() == srv::NativeServingState::serving, "(2) the created database is serving");
  Check(client.SelectOne(), "(2) SELECT 1 runs on it");
  {
    es::MessageVectorSet ended;
    (void)client.wire->DisconnectExecutionRoute(&ended);
  }
  loop.reset();
  std::cout << "OPEN_OK checks=" << checks << std::endl;
  return 0;
}

// ---- the member forge (offline, before the host opens) --------------------------------------------------------------------------
int ForgeMode(const fs::path& path) {
  {
    srv::ServerBootstrapConfig config;
    config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
    config.memory_enable_platform_memory_probe = false;
    const auto policy = srv::ResolveServerMemoryAllocationPolicy(config);
    Check(policy.ok() && mem::ConfigureDefaultMemoryManager(policy.policy, config.memory_policy_provenance).ok(),
          "the process memory manager is configured");
  }
  std::vector<scratchbird::tests::forge::MemberSpec> specs(1);
  specs[0].file_name = "member1.sbm";
  specs[0].page_size = 8192;
  const auto forged = scratchbird::tests::forge::ForgeMembers(path, specs);
  Check(forged.ok, "a filespace member is forged onto the host (production writers): " + forged.error);
  std::cout << "FORGE_OK" << std::endl;
  return 0;
}

// ---- the driver ------------------------------------------------------------------------------------------------------------------
bool WaitForSocket(const fs::path& endpoint, pid_t child, double seconds) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (std::chrono::steady_clock::now() < deadline) {
    int status = 0;
    if (::waitpid(child, &status, WNOHANG) == child) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::snprintf(address.sun_path, sizeof address.sun_path, "%s", endpoint.c_str());
    const bool connected = fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0;
    if (fd >= 0) ::close(fd);
    if (connected) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return false;
}

int Driver(const std::string& self) {
  scratchbird::tests::OwnedTempDirectory artifacts;
  const auto root = artifacts.path();
  const auto host_dir = root / "host";
  const auto out = root / "out";
  fs::create_directory(host_dir);
  fs::create_directory(out);
  const auto host_path = host_dir / "host.sdb";
  int status = 0;
  const auto created = Capture("'" + std::string(SB_NATIVE_LOGIN_MATERIAL_TEST_BIN) + "' create '" + host_path.string() + "' " +
                                   std::to_string(kPageSize),
                               &status);
  Check(status == 0 && created.starts_with("CREATED "), "the host database is created (production create): " + created);
  const auto forged = Capture("'" + self + "' forge '" + host_path.string() + "'", &status);
  Check(status == 0 && forged.find("FORGE_OK") != std::string::npos, "the member forge child: " + forged.substr(0, 3000));
  const auto host = Capture("'" + self + "' host '" + host_path.string() + "' '" + (host_dir / "member1.sbm").string() + "' '" + out.string() + "'",
                            &status);
  std::cout << host.substr(0, 6000) << std::endl;
  Check(status == 0 && host.find("HOST_OK") != std::string::npos, "the host child (1, 3, 4, 5)");
  const auto created_db = out / "created.sdb";
  // (2) a fresh embedded client, then a second server process.
  const auto opened = Capture("'" + self + "' open '" + created_db.string() + "' " + std::string(kBootstrapName), &status);
  Check(status == 0 && opened.find("OPEN_OK") != std::string::npos, "(2) the fresh embedded client child: " + opened.substr(0, 3000));
  const auto root_db = out / "service-root" / "case.sdb";
  const auto opened_root = Capture("'" + self + "' open '" + root_db.string() + "' " + std::string(kBootstrapName), &status);
  Check(status == 0 && opened_root.find("OPEN_OK") != std::string::npos,
        "(4) the raw engine-accepted file with service root opens and serves: " + opened_root.substr(0, 3000));
  const auto pair_db = out / "bootstrap-nodeservice" / "case.sdb";
  const auto opened_pair = Capture("'" + self + "' open '" + pair_db.string() + "' nodeservice", &status);
  Check(status == 0 && opened_pair.find("OPEN_OK") != std::string::npos,
        "(4) the raw engine-accepted file with bootstrap nodeservice beside service NodeService opens and serves: " + opened_pair.substr(0, 3000));
  {
    const auto control = root / "srv";
    fs::create_directory(control);
    const auto endpoint = control / "s.sock";
    const auto log = root / "srv.log";
    const pid_t child = ::fork();
    Check(child >= 0, "fork the second server");
    if (child == 0) {
      const int fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (fd >= 0) {
        ::dup2(fd, 1);
        ::dup2(fd, 2);
      }
      const std::string server = SB_SERVER_TEST_BIN;
      std::vector<std::string> args = {server, "--foreground", "--no-listeners", "--database", created_db.string(), "--control-dir",
                                       control.string(), "--runtime-dir", (root / "srv-run").string(), "--sbps-endpoint", endpoint.string()};
      std::vector<char*> argv;
      for (auto& a : args) argv.push_back(a.data());
      argv.push_back(nullptr);
      ::execv(server.c_str(), argv.data());
      _exit(127);
    }
    const bool up = WaitForSocket(endpoint, child, 120);
    // The endpoint is bound after the open (SBsrv's startup order); the server process also holds the database's ownership flock.
    const int server_flocks = up ? FlocksOn(created_db, child) : 0;
    ::kill(child, SIGTERM);
    int child_status = 0;
    ::waitpid(child, &child_status, 0);
    std::ifstream in(log);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    Check(up, "(2) a second server process (SBsrv) opens the created file and reaches its SBPS endpoint: " + text.substr(0, 3000));
    Check(server_flocks >= 1, "(2) the second server process holds the created file's ownership flock (it opened it)");
  }
  artifacts.Cleanup();
  std::printf("native_create_detached: %d driver checks passed\n", checks);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string(argv[1]) == "forge") return ForgeMode(argv[2]);
  if (argc == 5 && std::string(argv[1]) == "host") return HostMode(argv[2], argv[3], argv[4]);
  if (argc == 4 && std::string(argv[1]) == "open") return OpenMode(argv[2], argv[3]);
  if (argc == 1) return Driver(fs::read_symlink("/proc/self/exe").string());
  return 2;
}
