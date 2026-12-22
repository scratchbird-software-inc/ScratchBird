// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_CREATE_TWO_PATHS (owner 2026-12-20). The two create paths, from real processes, page size 16384:
//   P2  a running SBsrv (the real binary) serves one database (with a filespace member its catalog DECLARES but whose file is
//       missing); a real SBPS client connection (the SBsql worker's wire session in server mode, SbpsClient underneath) runs
//       CREATE DATABASE text. The worker plans the names over SBPS (746/747), holds the caller's names to the SBsql rule and only
//       then sends the create (748/749). Checked: the new file exists; SBsrv still holds its host flock, holds no descriptor and no
//       flock on the new file, its sb-db-loop thread count is unchanged, the session's transaction is unchanged and SELECT 1 still
//       runs. Conflicts (USER 'dba' beside the DBA group; SERVICE PRINCIPAL 'root' against the reserved ROOT; USER 'nodeservice'
//       beside SERVICE PRINCIPAL 'NodeService') are refused by the PARSER with nothing sent (create_sent=false, no file), and the
//       first of them sent RAW (SbpsClient::CreateDatabaseDetached, no parser step) is created by the byte-exact engine - so the
//       parser, not the engine, stopped it. Host-file targets over the wire: the host's own file, the DECLARED missing member
//       (SB_CREATE_TARGET_HOST_DECLARED_MEMBER: no file exists there, and none is created), a relative path. Text refusals with
//       their own codes. The new file is then opened by a second SBsrv (login + SELECT 1 over SBPS) and by an embedded client.
//   P1  (a) the SBsql worker's embedded client with NO database open runs CREATE DATABASE text: a conflict refused with nothing
//       sent; then the create, in this process, with no server: afterwards the client has no database open, no hosted engine
//       state, no descriptor and no flock on the file and no sb-l5 / sb-db-loop thread. (b) the SHIPPED client binary (SBsql,
//       target sb_isql) creates through its embedded bootstrap entry (`SBsql bootstrap ... --mode=embedded`). Each file is then
//       opened by an embedded client (new process) and by a newly launched SBsrv (login + SELECT 1 over SBPS).
// TEST-ONLY seams: SbsqlTestWireSessionTestAccess (SB_SBSQL_TEST_WIRE_SESSION_TEST_ACCESS), EmbeddedEngineClient::OwnEngineStateForTest
// (SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM). The missing member is forged by tests/support/native_member_forge.hpp (production writers).
#define SB_NATIVE_SIMULATED_SESSION_FIXTURE_ONLY 1
#include "native_simulated_session_test.cpp"

#include "embedded/embedded_engine_client.hpp"
#include "wire/sbsql_test_wire.hpp"
#include "local_password_verifier.hpp"
#include "../support/native_member_forge.hpp"
#include "../support/native_database_create_fixture.hpp"
#include "../support/native_offline_file_reader.hpp"
#include "server/embedded_process_host.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/prctl.h>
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
  [[gnu::noinline]] static SbpsClient* Server(SbsqlTestWireSession& wire) { return wire.server_client_.get(); }
};
}  // namespace scratchbird::parser::sbsql

namespace {
namespace es = scratchbird::parser::sbsql;
namespace cw = scratchbird::parser::ipc::create_detached;

constexpr std::uint32_t kPageSize = 16384;

std::string Codes(const es::MessageVectorSet& messages) {
  std::string out;
  for (const auto& d : messages.diagnostics) {
    out += d.code;
    for (const auto& f : d.fields) out += "[" + f.name + "=" + (f.kind == scratchbird::parser::ipc::FieldKind::text ? f.value : std::string("<uuid>")) + "]";
    out += " ";
  }
  return out;
}
bool HasCode(const es::MessageVectorSet& messages, std::string_view code) {
  for (const auto& d : messages.diagnostics)
    if (d.code == code) return true;
  return false;
}
bool HasCodePrefix(const es::MessageVectorSet& messages, std::string_view prefix) {
  for (const auto& d : messages.diagnostics)
    if (d.code.starts_with(prefix)) return true;
  return false;
}
std::string FieldOf(const es::MessageVectorSet& messages, std::string_view name) {
  for (const auto& d : messages.diagnostics)
    for (const auto& f : d.fields)
      if (f.name == name) return f.value;
  return {};
}
std::string Lit(std::string_view s) {
  std::string out = "'";
  for (char c : s) {
    if (c == '\'') out += "''";
    else out += c;
  }
  return out + "'";
}
std::string Verifier() {
  std::string verifier;
  Check(scratchbird::core::crypto::DeriveLocalPasswordVerifier(kBootstrapPassword, &verifier), "the bootstrap verifier is derived");
  return verifier;
}
std::uint64_t TotalPages() { return scratchbird::tests::NativeFixtureDefaultTotalPages(kPageSize); }
// CREATE DATABASE text (the SBsql form SB_CREATE_DATABASE_TEXT).
std::string CreateText(const fs::path& target, std::string_view user = kBootstrapName, std::string_view service = "NodeService",
                       std::string_view extra = "") {
  return "CREATE DATABASE " + Lit(target.string()) + " USER " + Lit(user) + " PASSWORD " + Lit(kBootstrapPassword) + " PAGE_SIZE " +
         std::to_string(kPageSize) + " LENGTH " + std::to_string(TotalPages()) + " PAGES SERVICE PRINCIPAL " + Lit(service) +
         (extra.empty() ? std::string() : " " + std::string(extra));
}

// ---- process observation --------------------------------------------------------------------------------------------------------
int ThreadsNamed(pid_t pid, std::string_view name) {
  int n = 0;
  const std::string base = "/proc/" + std::to_string(pid) + "/task";
  DIR* dir = ::opendir(base.c_str());
  if (dir == nullptr) return -1;
  while (const auto* entry = ::readdir(dir)) {
    const std::string tid = entry->d_name;
    if (tid == "." || tid == "..") continue;
    std::ifstream comm(base + "/" + tid + "/comm");
    std::string got;
    std::getline(comm, got);
    if (got == name) ++n;
  }
  ::closedir(dir);
  return n;
}
int DescriptorsOn(const fs::path& path, pid_t pid = ::getpid()) {
  struct stat want {};
  if (::stat(path.c_str(), &want) != 0) return 0;
  int n = 0;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator("/proc/" + std::to_string(pid) + "/fd", ec)) {
    struct stat got {};
    if (::stat(entry.path().c_str(), &got) == 0 && got.st_dev == want.st_dev && got.st_ino == want.st_ino) ++n;
  }
  return n;
}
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

// Every FLOCK on the file, whoever holds it (round 10: "left on its own, unopened" / "the client released it").
int FlocksByAnyone(const fs::path& path) {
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
    if (type == "FLOCK" && identity == id) ++n;
  }
  return n;
}
// A dbcreate conf file (SBDBC1) with the given body, at `mode`.
void WriteConf(const fs::path& file, const std::string& body, ::mode_t mode) {
  {
    std::ofstream out(file, std::ios::trunc);
    out << body;
  }
  ::chmod(file.c_str(), mode);
}
std::size_t EntriesIn(const fs::path& dir) {
  std::size_t n = 0;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec)) (void)e, ++n;
  return n;
}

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

// A running SBsrv process (the real binary) serving one database.
struct Sbsrv {
  pid_t pid = -1;
  fs::path endpoint, log;
  bool up = false;
  Sbsrv(const fs::path& database, const fs::path& dir) {
    fs::create_directories(dir / "control");
    endpoint = dir / "control" / "s.sock";  // SBsrv requires the endpoint inside its control directory
    log = dir / "srv.log";
    pid = ::fork();
    Check(pid >= 0, "fork SBsrv");
    if (pid == 0) {
      // A failed Check leaves with _Exit (no destructors): the server must not outlive the test, so it dies with its parent.
      ::prctl(PR_SET_PDEATHSIG, SIGKILL);
      const int fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (fd >= 0) {
        ::dup2(fd, 1);
        ::dup2(fd, 2);
      }
      const std::string server = SB_SERVER_TEST_BIN;
      std::vector<std::string> args = {server, "--foreground", "--no-listeners", "--database", database.string(), "--control-dir",
                                       (dir / "control").string(), "--runtime-dir", (dir / "run").string(), "--sbps-endpoint",
                                       endpoint.string()};
      std::vector<char*> argv;
      for (auto& a : args) argv.push_back(a.data());
      argv.push_back(nullptr);
      ::execv(server.c_str(), argv.data());
      _exit(127);
    }
    up = WaitForSocket(endpoint, pid, 120);
  }
  std::string Log() const {
    std::ifstream in(log);
    return std::string((std::istreambuf_iterator<char>(in)), {});
  }
  void Stop() {
    if (pid > 0) {
      ::kill(pid, SIGTERM);
      int status = 0;
      ::waitpid(pid, &status, 0);
      pid = -1;
    }
  }
  ~Sbsrv() { Stop(); }
};

// The SBsql worker's wire session in SERVER mode: SbpsClient to a running SBsrv.
struct IpcSbsql {
  es::ParserConfig config;
  es::ParserMetrics metrics;
  es::SblrTemplateCache cache;
  std::unique_ptr<es::SbsqlTestWireSession> wire;
  explicit IpcSbsql(const fs::path& endpoint) {
    config.parser_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000003216");
    config.bundle_contract_id = "sbp_sbsql@native-create-paths";
    config.build_id = "native-create-paths";
    config.server_endpoint = "unix:" + endpoint.string();
    wire = std::make_unique<es::SbsqlTestWireSession>(config, &metrics, &cache);
  }
  ~IpcSbsql() {
    es::MessageVectorSet ended;
    (void)wire->DisconnectExecutionRoute(&ended);
  }
  es::SessionContext& session() { return es::SbsqlTestWireSessionTestAccess::Session(*wire); }
  bool Login(std::string_view principal, es::MessageVectorSet* messages) {
    es::AuthCredentialEnvelope credentials;
    credentials.principal = std::string(principal);
    credentials.credential_evidence = std::string(kBootstrapPassword);
    credentials.credential_evidence_present = true;
    credentials.requested_language = "en";
    credentials.application_name = "native_create_paths_test";
    return wire->AuthenticateCredentials(credentials, messages);
  }
  bool SelectOne(std::string* why = nullptr) {
    const auto ran = wire->RunPipeline("SELECT 1", true);
    std::vector<std::uint32_t> oids;
    std::vector<std::vector<std::optional<std::string>>> rows;
    if (why) *why = Codes(ran.messages);
    return ran.accepted && !ran.messages.has_errors() && es::DecodePublicResultRowsForTest(ran.server_result_payload, &oids, &rows) &&
           rows.size() == 1 && rows[0].size() == 1 && rows[0][0] && *rows[0][0] == "1";
  }
};

// The SBsql worker's wire session in EMBEDDED mode (in-process engine).
struct EmbeddedSbsql {
  es::ParserConfig config;
  es::ParserMetrics metrics;
  es::SblrTemplateCache cache;
  std::unique_ptr<es::SbsqlTestWireSession> wire;
  explicit EmbeddedSbsql(const fs::path& path) {
    config.parser_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000003217");
    config.bundle_contract_id = "sbp_sbsql@native-create-paths";
    config.build_id = "native-create-paths";
    config.embedded_engine_direct = true;
    config.embedded_database_path = path.string();  // empty: no database (P1)
    config.embedded_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
    config.embedded_resource_seed_pack_root = scratchbird::tests::DefaultNativeFixtureResourcePackRoot();
    wire = std::make_unique<es::SbsqlTestWireSession>(config, &metrics, &cache);
  }
  es::EmbeddedEngineClient* client() { return es::SbsqlTestWireSessionTestAccess::Client(*wire); }
  es::SessionContext& session() { return es::SbsqlTestWireSessionTestAccess::Session(*wire); }
};

// ---- P1 (a): the worker's embedded client, no database open ---------------------------------------------------------------------
int P1Mode(const fs::path& dir) {
  const auto target = dir / "p1.sdb";
  EmbeddedSbsql sbsql({});
  // A conflict first: refused by the parser, nothing sent, no file.
  {
    const auto ran = sbsql.wire->RunPipeline(CreateText(dir / "p1-dba.sdb", "dba"), true);
    Check(!ran.accepted && HasCodePrefix(ran.messages, "SBSQL.CREATE.") && FieldOf(ran.messages, "create_sent") == "false" &&
              !fs::exists(dir / "p1-dba.sdb"),
          "P1 USER 'dba' (beside the DBA group) is refused by the SBsql rule before any create: " + Codes(ran.messages));
  }
  // The create, in this process, no server.
  const auto ran = sbsql.wire->RunPipeline(CreateText(target), true);
  Check(ran.accepted && HasCode(ran.messages, "DATABASE.CREATED") && FieldOf(ran.messages, "create_route") == "embedded_standalone" &&
            fs::exists(target),
        "P1 CREATE DATABASE text creates the file in this process: " + Codes(ran.messages));
  auto* client = sbsql.client();
  Check(client != nullptr && !client->DatabaseOpen() && client->OwnEngineStateForTest() == nullptr && !sbsql.session().authenticated,
        "P1 the client has no database open, no hosted engine state and no session after the create");
  Check(DescriptorsOn(target) == 0 && FlocksOn(target) == 0, "P1 this process holds no descriptor and no flock on the created file");
  Check(ThreadsNamed(::getpid(), "sb-l5") == 0 && ThreadsNamed(::getpid(), "sb-db-loop") == 0, "P1 no L5 and no database loop thread ran");
  // Text refusals with their own codes (the route is P1, so they come from the text).
  const auto refused = [&](const std::string& sql, std::string_view code, const std::string& what) {
    const auto r = sbsql.wire->RunPipeline(sql, true);
    Check(!r.accepted && HasCode(r.messages, code), what + ": " + Codes(r.messages));
  };
  refused("CREATE DATABASE p1name", "SBSQL.CREATE_DATABASE.PATH_REQUIRED", "P1 the identifier form carries no path");
  refused(CreateText(dir / "o.sdb", kBootstrapName, "NodeService", "OWNER someone"), "SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED",
          "P1 a specification option not honoured is refused");
  refused("CREATE DATABASE " + Lit((dir / "n.sdb").string()) + " USER " + Lit(kBootstrapName) + " PASSWORD " + Lit(kBootstrapPassword),
          "SBSQL.CREATE_DATABASE.CLAUSE_REQUIRED", "P1 a missing LENGTH / SERVICE PRINCIPAL is refused");
  Check(!fs::exists(dir / "o.sdb") && !fs::exists(dir / "n.sdb"), "P1 no refused text left a file");
  // Round 10 (open item 7 of round 9): the created file, opened embedded in THIS process (the one that created it).
  {
    EmbeddedSbsql again(target);
    auto* opener = again.client();
    es::MessageVectorSet messages;
    srv::NativeLoginThrottle().Clear();
    es::AuthCredentialEnvelope credentials;
    credentials.principal = std::string(kBootstrapName);
    credentials.credential_evidence = std::string(kBootstrapPassword);
    credentials.credential_evidence_present = true;
    credentials.requested_language = "en";
    credentials.application_name = "native_create_paths_test";
    const bool opened = opener != nullptr && opener->AuthenticateAndAttach(credentials, &again.session(), &messages);
    std::cout << "P1_SAME_PROCESS_OPEN opened=" << (opened ? 1 : 0) << " codes=" << Codes(messages) << std::endl;
    // NEW (round 11, SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21): a real behaviour change, not a weakened check. The create and the
    // open now share the process's engine steps (the embedded process host), so the same process opens the file it created and
    // SELECT 1 answers there.
    bool selected = false;
    std::string select_codes;
    if (opened) {
      const auto ran = again.wire->RunPipeline("SELECT 1", true);
      std::vector<std::uint32_t> oids;
      std::vector<std::vector<std::optional<std::string>>> rows;
      selected = ran.accepted && !ran.messages.has_errors() &&
                 es::DecodePublicResultRowsForTest(ran.server_result_payload, &oids, &rows) && rows.size() == 1 && rows[0].size() == 1 &&
                 rows[0][0] && *rows[0][0] == "1";
      select_codes = Codes(ran.messages);
      es::MessageVectorSet ended;
      (void)again.wire->DisconnectExecutionRoute(&ended);
    }
    Check(opened && selected, "P1 the same process opens the file it created, embedded, and SELECT 1 answers: " + Codes(messages) + " " +
                                  select_codes);
  }
  if ((false)) {
    // OLD (round 10) check, kept for the record and no longer run:
    const bool opened = false;
    es::MessageVectorSet messages;
    // MEASURED 2026-12-20 (round 10): refused. The create installed this process's memory manager with the create's policy and
    // used OpenSSL; the embedded open runs the server's startup, which installs the server memory policy (refused here:
    // MEMORY.DEFAULT_MANAGER_ALREADY_INITIALIZED) and must be the process's first OpenSSL user for its crypto owner
    // (CRYPTO.PROFILE.UNAVAILABLE, measured through SBsql). The shipped client therefore creates in a child process for
    // --after-create=embedded (SB_SBSQL_AFTER_CREATE). The refusal is clean (a code, no crash) and the file is unharmed: it is
    // opened below by a new process. If a same-process open is ever made to work, replace this check with a SELECT 1 check.
    Check(!opened && HasCode(messages, "MEMORY.DEFAULT_MANAGER_ALREADY_INITIALIZED"),  // OLD (round 10)
          "P1 the same process cannot open the file it created (measured constraint): " + Codes(messages));
  }
  std::cout << "P1_OK checks=" << checks << std::endl;
  return 0;
}

// ---- an embedded client opens a created file (new process) ----------------------------------------------------------------------
int OpenMode(const fs::path& path, const std::string& principal) {
  served.path = path;
  served.directory = path.parent_path();
  EmbeddedSbsql sbsql(path);
  auto* client = es::SbsqlTestWireSessionTestAccess::Client(*sbsql.wire);
  Check(client != nullptr, "the embedded wire session built its client");
  es::MessageVectorSet messages;
  srv::NativeLoginThrottle().Clear();
  es::AuthCredentialEnvelope credentials;
  credentials.principal = principal;
  credentials.credential_evidence = std::string(kBootstrapPassword);
  credentials.credential_evidence_present = true;
  credentials.requested_language = "en";
  credentials.application_name = "native_create_paths_test";
  // round 11: the attach runs BEFORE the message is built (OLD: one expression, whose Codes(messages) argument could be evaluated
  // before the attach and so printed nothing); the check is the same.
  const bool attached = client->AuthenticateAndAttach(credentials, &sbsql.session(), &messages);
  Check(attached && sbsql.session().authenticated, "an embedded client opens the created file and logs in: " + Codes(messages));
  const auto ran = sbsql.wire->RunPipeline("SELECT 1", true);
  std::vector<std::uint32_t> oids;
  std::vector<std::vector<std::optional<std::string>>> rows;
  Check(ran.accepted && !ran.messages.has_errors() && es::DecodePublicResultRowsForTest(ran.server_result_payload, &oids, &rows) &&
            rows.size() == 1 && rows[0].size() == 1 && rows[0][0] && *rows[0][0] == "1",
        "SELECT 1 runs on it (embedded): " + Codes(ran.messages));
  // An embedded client WITH its database open is neither of the two create paths.
  const auto refused = sbsql.wire->RunPipeline(CreateText(path.parent_path() / "from-open.sdb"), true);
  Check(!refused.accepted && HasCode(refused.messages, "SBSQL.CREATE_DATABASE.EMBEDDED_DATABASE_OPEN") &&
            !fs::exists(path.parent_path() / "from-open.sdb"),
        "CREATE DATABASE from an embedded client with its database open is refused: " + Codes(refused.messages));
  {
    es::MessageVectorSet ended;
    (void)sbsql.wire->DisconnectExecutionRoute(&ended);
  }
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
  specs[0].file_name = "declared-missing.sbm";
  specs[0].page_size = 8192;
  specs[0].create_file = false;  // declared by the catalog (manifest, slot, locator), no file
  // detached (3) in both the slot and the manifest: a consistent member the open does not open (FilespaceDisposition::not_opened), so the
  // host serves while the member's file is missing. (A serving-state member with no file refuses the open:
  // DATABASE.OPEN_FILESPACE_MEMBER_MISSING.)
  specs[0].directory_state = 3;
  specs[0].catalog_state = 3;
  const auto forged = scratchbird::tests::forge::ForgeMembers(path, specs);
  Check(forged.ok, "a declared-but-missing filespace member is forged onto the host (production writers): " + forged.error);
  std::cout << "FORGE_OK" << std::endl;
  return 0;
}

// A newly launched SBsrv opens `path`; a real SBPS client logs in as `principal` and runs SELECT 1.
void SbsrvOpens(const fs::path& path, const fs::path& dir, const std::string& principal, const std::string& what) {
  Sbsrv server(path, dir);
  Check(server.up, what + ": a newly launched SBsrv opens the file and binds its SBPS endpoint: " + server.Log().substr(0, 3000));
  Check(FlocksOn(path, server.pid) >= 1, what + ": that SBsrv holds the file's ownership flock (it opened it)");
  {
    IpcSbsql client(server.endpoint);
    es::MessageVectorSet messages;
    Check(client.Login(principal, &messages) && client.session().authenticated, what + ": login over SBPS: " + Codes(messages));
    std::string why;
    Check(client.SelectOne(&why), what + ": SELECT 1 over SBPS: " + why);
  }
  server.Stop();
}

// ---- round 10: the CREATE DATABASE text clauses and the CONFIG file, on P1 (a child process, no server) -----------------------
// SEARCH_KEY: SB_CREATE_DATABASE_CONFIG_FILE / SB_CREATE_DATABASE_TEXT (owner 2026-12-20, round-9 rulings 4).
int TextMode(const fs::path& dir) {
  EmbeddedSbsql sbsql({});
  const auto run = [&](const std::string& sql) { return sbsql.wire->RunPipeline(sql, true); };
  const auto created = [&](const std::string& sql, const fs::path& target, const std::string& what) {
    const auto r = run(sql);
    Check(r.accepted && HasCode(r.messages, "DATABASE.CREATED") && fs::exists(target), what + ": " + Codes(r.messages));
  };
  const auto refused = [&](const std::string& sql, std::string_view code, std::string_view detail, const fs::path& target,
                           const std::string& what) {
    const auto entries = EntriesIn(target.parent_path());
    const auto r = run(sql);
    Check(!r.accepted && HasCode(r.messages, code) && (detail.empty() || Codes(r.messages).find(detail) != std::string::npos) &&
              !fs::exists(target) && EntriesIn(target.parent_path()) == entries,
          what + ": " + Codes(r.messages));
  };
  const std::string pw = Lit(kBootstrapPassword);
  // PAGE_SIZE and LENGTH: the file's size is exactly page_size x total pages.
  {
    const auto t = dir / "ps8k.sdb";
    const auto pages = scratchbird::tests::NativeFixtureDefaultTotalPages(8192);
    created("CREATE DATABASE " + Lit(t.string()) + " USER " + Lit(kBootstrapName) + " PASSWORD " + pw + " PAGE_SIZE = 8192 LENGTH = " +
                std::to_string(pages) + " SERVICE PRINCIPAL 'NodeService'",
            t, "PAGE_SIZE = 8192 / LENGTH = n");
    Check(fs::file_size(t) == 8192ull * pages, "PAGE_SIZE and LENGTH set the file's size: " + std::to_string(fs::file_size(t)));
  }
  {
    const auto t = dir / "psdefault.sdb";
    created("CREATE DATABASE " + Lit(t.string()) + " USER " + Lit(kBootstrapName) + " PASSWORD " + pw + " LENGTH " +
                std::to_string(TotalPages()) + " PAGES SERVICE PRINCIPAL 'NodeService'",
            t, "PAGE_SIZE omitted");
    Check(fs::file_size(t) == 16384ull * TotalPages(), "PAGE_SIZE defaults to 16384");
  }
  // USER / PASSWORD / SERVICE PRINCIPAL / LANGUAGE: a custom user, a known language (opened and logged into by the driver).
  {
    const auto t = dir / "text-user.sdb";
    created("CREATE DATABASE " + Lit(t.string()) + " USER 'text_owner' PASSWORD " + pw + " PAGE_SIZE 16384 LENGTH " +
                std::to_string(TotalPages()) + " SERVICE PRINCIPAL 'TextService' LANGUAGE 'fr-CA'",
            t, "USER / PASSWORD / SERVICE PRINCIPAL / LANGUAGE 'fr-CA'");
  }
  refused(CreateText(dir / "lang.sdb", kBootstrapName, "NodeService", "LANGUAGE 'xx-NONE'"), "SBSQL.CREATE_DATABASE.LANGUAGE_UNKNOWN", "",
          dir / "lang.sdb", "an unknown LANGUAGE tag");
  refused("CREATE DATABASE " + Lit((dir / "nouser.sdb").string()) + " PASSWORD " + pw + " LENGTH " + std::to_string(TotalPages()) +
              " SERVICE PRINCIPAL 'NodeService'",
          "SBSQL.CREATE_DATABASE.CLAUSE_REQUIRED", "user", dir / "nouser.sdb", "USER missing");
  refused("CREATE DATABASE " + Lit((dir / "nopw.sdb").string()) + " USER " + Lit(kBootstrapName) + " LENGTH " +
              std::to_string(TotalPages()) + " SERVICE PRINCIPAL 'NodeService'",
          "SBSQL.CREATE_DATABASE.CLAUSE_REQUIRED", "password", dir / "nopw.sdb", "PASSWORD missing");
  refused(CreateText(dir / "dup.sdb", kBootstrapName, "NodeService", "PAGE_SIZE 16384"), "SBSQL.CREATE_DATABASE.SYNTAX",
          "duplicate_clause_page_size", dir / "dup.sdb", "a clause given twice");
  // CONFIG: the file alone (path from the file), the file plus an overriding clause, bad files with their codes.
  const auto conf = [&](const std::string& path_line, const std::string& pages, const std::string& user, bool with_password,
                        const std::string& extra = "") {
    return "[config]\nformat = \"SBDBC1\"\n[database]\n" + path_line + "total_pages = " + pages + "\n[principal]\nuser = \"" + user +
           "\"\n" + (with_password ? "password = \"" + std::string(kBootstrapPassword) + "\"  # secret\n" : std::string()) +
           "service_principal = \"NodeService\"\n" + extra;
  };
  {
    const auto f = dir / "alone.conf";
    WriteConf(f, conf("path = \"conf-alone.sdb\"\n", std::to_string(TotalPages()), std::string(kBootstrapName), true), 0600);
    created("CREATE DATABASE CONFIG " + Lit(f.string()), dir / "conf-alone.sdb", "CONFIG alone (path, user, password, size from the file)");
  }
  {
    // The file's total_pages (1) and user ('dba', the DBA group's name) would be refused; the clauses override both.
    const auto f = dir / "override.conf";
    WriteConf(f, conf("path = \"conf-override.sdb\"\n", "1", "dba", true), 0600);
    refused("CREATE DATABASE CONFIG " + Lit(f.string()) + " USER " + Lit(kBootstrapName), "DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT", "",
            dir / "conf-override.sdb", "the file's own total_pages is used when no clause overrides it");
    created("CREATE DATABASE CONFIG " + Lit(f.string()) + " USER " + Lit(kBootstrapName) + " LENGTH " + std::to_string(TotalPages()),
            dir / "conf-override.sdb", "CONFIG plus overriding USER and LENGTH clauses");
  }
  {
    // A path clause beats the file's path.
    const auto f = dir / "pathover.conf";
    WriteConf(f, conf("path = \"not-this.sdb\"\n", std::to_string(TotalPages()), std::string(kBootstrapName), true), 0600);
    created("CREATE DATABASE " + Lit((dir / "path-clause.sdb").string()) + " CONFIG " + Lit(f.string()), dir / "path-clause.sdb",
            "a path literal overrides the file's path");
    Check(!fs::exists(dir / "not-this.sdb"), "the file's path was not used");
  }
  const auto bad = [&](const std::string& name, const std::string& body, ::mode_t mode, std::string_view code, std::string_view detail) {
    const auto f = dir / name;
    WriteConf(f, body, mode);
    refused("CREATE DATABASE " + Lit((dir / (name + ".sdb")).string()) + " CONFIG " + Lit(f.string()), code, detail,
            dir / (name + ".sdb"), "bad CONFIG " + name);
  };
  const std::string pages = std::to_string(TotalPages());
  bad("noformat.conf", "[database]\ntotal_pages = 4\n", 0600, "SBSQL.CREATE_CONFIG.FORMAT_MISSING", "");
  bad("badformat.conf", "[config]\nformat = \"SBCD1\"\n", 0600, "SBSQL.CREATE_CONFIG.FORMAT_UNSUPPORTED", "");
  bad("unknown.conf", conf("", pages, std::string(kBootstrapName), true, "[database]\ncolour = \"blue\"\n"), 0600,
      "SBSQL.CREATE_CONFIG.KEY_UNKNOWN", "database.colour");
  bad("duplicate.conf", conf("", pages, std::string(kBootstrapName), true) + "[principal]\nuser = \"again\"\n", 0600,
      "SBSQL.CREATE_CONFIG.KEY_DUPLICATE", "principal.user");
  bad("malformed.conf", "[config]\nformat = \"SBDBC1\"\nthis line has no equals sign\n", 0600, "SBSQL.CREATE_CONFIG.MALFORMED", "line_3");
  bad("badvalue.conf", conf("", "many", std::string(kBootstrapName), true), 0600, "SBSQL.CREATE_CONFIG.VALUE_INVALID",
      "database.total_pages");
  bad("packs.conf", conf("", pages, std::string(kBootstrapName), true, "[packs]\npolicy_seed_pack_root = \"/nowhere\"\n"), 0600,
      "SBSQL.CREATE_CONFIG.KEY_NOT_APPLICABLE", "packs.policy_seed_pack_root");
  bad("open.conf", conf("", pages, std::string(kBootstrapName), true), 0644, "SBSQL.CREATE_CONFIG.PERMISSIONS_TOO_OPEN",
      "principal.password");
  {
    // No password in the file: a permissive file is accepted (the PASSWORD clause supplies it).
    const auto f = dir / "open-nopw.conf";
    WriteConf(f, conf("path = \"open-nopw.sdb\"\n", pages, std::string(kBootstrapName), false), 0644);
    created("CREATE DATABASE CONFIG " + Lit(f.string()) + " PASSWORD " + pw, dir / "open-nopw.sdb",
            "a group/world-readable CONFIG without a password");
  }
  refused("CREATE DATABASE " + Lit((dir / "missing-conf.sdb").string()) + " CONFIG " + Lit((dir / "no-such.conf").string()),
          "SBSQL.CREATE_CONFIG.UNREADABLE", "", dir / "missing-conf.sdb", "a CONFIG file that does not exist");
  refused("CREATE DATABASE " + Lit((dir / "dir-conf.sdb").string()) + " CONFIG " + Lit(dir.string()), "SBSQL.CREATE_CONFIG.NOT_A_REGULAR_FILE",
          "", dir / "dir-conf.sdb", "a CONFIG that is a directory");
  {
    // A diagnostic never carries the password.
    const auto f = dir / "open2.conf";
    WriteConf(f, conf("", pages, std::string(kBootstrapName), true), 0640);
    const auto r = run("CREATE DATABASE " + Lit((dir / "open2.sdb").string()) + " CONFIG " + Lit(f.string()));
    Check(!r.accepted && Codes(r.messages).find(kBootstrapPassword) == std::string::npos, "no diagnostic carries the password");
  }
  std::cout << "TEXT_OK checks=" << checks << std::endl;
  return 0;
}

// ---- round 10: the shipped SBsql `create` command: names check, the three outcomes, the conf file ---------------------------------
// SEARCH_KEY: SB_SBSQL_AFTER_CREATE / SB_PARSER_PLANNED_CREATE_NAMES / SB_CREATE_DATABASE_CONFIG_FILE (owner 2026-12-20).
struct SbsqlRun {
  int rc = -1;
  std::string out;
};
// The real SBsql binary; stdin from `input`; output to a file (never a pipe a descendant could hold).
SbsqlRun RunSbsql(const fs::path& work, const std::string& args, const std::string& input) {
  static int n = 0;
  const auto in = work / ("in" + std::to_string(++n));
  const auto out = work / ("out" + std::to_string(n));
  {
    std::ofstream f(in);
    f << input;
  }
  ::chmod(in.c_str(), 0600);
  SbsqlRun r;
  const std::string command = "'" + std::string(SB_ISQL_TEST_BIN) + "' " + args + " < '" + in.string() + "' > '" + out.string() + "' 2>&1";
  const int raw = std::system(command.c_str());
  r.rc = raw == -1 ? -1 : (WIFEXITED(raw) ? WEXITSTATUS(raw) : 128 + WTERMSIG(raw));
  std::ifstream got(out);
  r.out.assign(std::istreambuf_iterator<char>(got), {});
  fs::remove(in);
  return r;
}
int SbsrvProcessesOn(const fs::path& path) {
  int n = 0;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator("/proc", ec)) {
    std::ifstream cmd(e.path() / "cmdline");
    std::string text((std::istreambuf_iterator<char>(cmd)), {});
    if (text.find("SBsrv") != std::string::npos && text.find(path.string()) != std::string::npos) ++n;
  }
  return n;
}

int CliDriver(const std::string& self) {
  scratchbird::tests::OwnedTempDirectory artifacts;
  const auto root = artifacts.path();
  const auto work = root / "work";
  const auto dbs = root / "dbs";
  fs::create_directory(work);
  fs::create_directory(dbs);
  int status = 0;
  const std::string pw(kBootstrapPassword);
  const std::string packs = " --policy-seed-pack-root=" + std::string(SB_DEFAULT_POLICY_PACK_ROOT) +
                            " --resource-seed-pack-root=" + scratchbird::tests::DefaultNativeFixtureResourcePackRoot();
  const std::string common = " --mode=embedded" + packs + " --total-pages=" + std::to_string(TotalPages()) +
                             " --service-principal=NodeService --password-stdin";
  const auto quoted = [](const fs::path& p) { return "'" + p.string() + "'"; };

  // (1) the planned-names check in the CLI: refused before anything is written.
  for (const auto& [user, code] : std::vector<std::pair<std::string, std::string>>{
           {"dba", "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_GROUP_NAME"}, {"nodeservice", "SBSQL.CREATE."}}) {
    const auto target = dbs / ("conflict-" + user + ".sdb");
    const auto before = EntriesIn(dbs);
    const auto r = RunSbsql(work, "create " + user + " " + quoted(target) + common + " --after-create=none", pw + "\n");
    Check(r.rc != 0 && r.out.find("Error: " + code) != std::string::npos && !fs::exists(target) && EntriesIn(dbs) == before,
          "SBsql create, principal '" + user + "': refused by the SBsql name rule, nothing written: " + r.out.substr(0, 2000));
  }
  // (2) --after-create=none: the file is left on its own, unopened.
  {
    const auto target = dbs / "none.sdb";
    const auto r = RunSbsql(work, "create " + std::string(kBootstrapName) + " " + quoted(target) + common + " --after-create=none", pw + "\n");
    Check(r.rc == 0 && r.out.find("after_create=none") != std::string::npos && r.out.find("server_pid=") == std::string::npos &&
              fs::exists(target),
          "--after-create=none creates the file and stops: " + r.out.substr(0, 2000));
    Check(FlocksByAnyone(target) == 0 && SbsrvProcessesOn(target) == 0, "--after-create=none: nobody holds or serves the file");
    const auto opened = Capture("'" + self + "' open '" + target.string() + "' " + std::string(kBootstrapName), &status);
    Check(status == 0 && opened.find("OPEN_OK") != std::string::npos, "the unopened file then opens embedded (new process): " + opened.substr(0, 2000));
  }
  // (3) --after-create=embedded: the client opens it itself, single-user, no SBsrv; SELECT 1 answers there.
  {
    const auto target = dbs / "embedded.sdb";
    const auto r = RunSbsql(work, "create " + std::string(kBootstrapName) + " " + quoted(target) + common +
                                      " --after-create=embedded --connect-password-stdin -- -c 'SELECT 1'",
                            pw + "\n" + pw + "\n");
    Check(r.rc == 0 && r.out.find("after_create=embedded") != std::string::npos && r.out.find("| 1 ") != std::string::npos &&
              r.out.find("server_pid=") == std::string::npos,
          "--after-create=embedded: the client's own embedded session answers SELECT 1: " + r.out.substr(0, 3000));
    Check(SbsrvProcessesOn(target) == 0 && FlocksByAnyone(target) == 0,
          "--after-create=embedded: no SBsrv ran on it, and the client released it on exit");
    SbsrvOpens(target, root / "srv-embedded", std::string(kBootstrapName), "the --after-create=embedded file");
  }
  // (3b) --after-create=server, named explicitly (the default, with no option, is driven by the "driver" mode's P1 (b) block): a
  // dedicated SBsrv is started on the closed file, holds it, and SELECT 1 answers over local IPC; stopping it releases the file.
  {
    const auto target = dbs / "server.sdb";
    const auto sdir = root / "srv-after-create";
    fs::create_directories(sdir / "control");
    fs::create_directories(sdir / "data");
    {
      std::ofstream conf(sdir / "server.conf");
      conf << "[config]\nformat = \"SBCD1\"\n[server.runtime]\ncontrol_dir = \"" << (sdir / "control").string() << "\"\ndata_dir = \""
           << (sdir / "data").string() << "\"\n";
    }
    const auto r = RunSbsql(work, "create " + std::string(kBootstrapName) + " " + quoted(target) + common +
                                      " --after-create=server --start-server=" + quoted(SB_SERVER_TEST_BIN) + " --server-config=" +
                                      quoted(sdir / "server.conf") + " --ipc-path=" + quoted(sdir / "control" / "server.sock") +
                                      " --connect-password-stdin -- -c 'SELECT 1'",
                            pw + "\n" + pw + "\n");
    long server_pid = 0;
    if (const auto at = r.out.find("server_pid="); at != std::string::npos) server_pid = std::strtol(r.out.c_str() + at + 11, nullptr, 10);
    const int held = server_pid > 0 ? FlocksOn(target, static_cast<pid_t>(server_pid)) : 0;
    // Stop the dedicated server before any Check (a failed Check leaves without destructors).
    if (server_pid > 0) {
      ::kill(static_cast<pid_t>(server_pid), SIGTERM);
      for (int i = 0; i < 500 && ::kill(static_cast<pid_t>(server_pid), 0) == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      if (::kill(static_cast<pid_t>(server_pid), 0) == 0) ::kill(static_cast<pid_t>(server_pid), SIGKILL);
    }
    Check(r.rc == 0 && server_pid > 0 && r.out.find("server_ready=true") != std::string::npos && r.out.find("| 1 ") != std::string::npos,
          "--after-create=server: a dedicated SBsrv opens the file and SELECT 1 answers over local IPC: " + r.out.substr(0, 3000));
    Check(held >= 1, "--after-create=server: the SBsrv it reported (server_pid) held the file's ownership flock");
    Check(FlocksByAnyone(target) == 0 && SbsrvProcessesOn(target) == 0, "--after-create=server: stopping the SBsrv released the file");
  }
  // (4) the outcome option's own refusals.
  {
    const auto target = dbs / "opt.sdb";
    const auto r1 = RunSbsql(work, "create " + std::string(kBootstrapName) + " " + quoted(target) + common + " --after-create=elsewhere", pw + "\n");
    Check(r1.rc != 0 && r1.out.find("BOOTSTRAP.AFTER_CREATE_INVALID") != std::string::npos && !fs::exists(target),
          "an unknown --after-create value: " + r1.out.substr(0, 1000));
    const auto r2 = RunSbsql(work, "create " + std::string(kBootstrapName) + " " + quoted(target) + common +
                                       " --after-create=none -- -c 'SELECT 1'", pw + "\n");
    Check(r2.rc != 0 && r2.out.find("BOOTSTRAP.AFTER_CREATE_OPTION_CONFLICT") != std::string::npos && !fs::exists(target),
          "--after-create=none with a SQL session: " + r2.out.substr(0, 1000));
    const auto r3 = RunSbsql(work, "create " + std::string(kBootstrapName) + " " + quoted(target) + common +
                                       " --after-create=embedded --start-server=" + std::string(SB_SERVER_TEST_BIN), pw + "\n");
    Check(r3.rc != 0 && r3.out.find("BOOTSTRAP.AFTER_CREATE_OPTION_CONFLICT") != std::string::npos && !fs::exists(target),
          "--after-create=embedded with a server launch option: " + r3.out.substr(0, 1000));
  }
  // (5) the conf file: alone; with an overriding option; bad files; a permissive file holding a password.
  const auto conf_body = [&](const fs::path& db, const std::string& pages, const std::string& user) {
    return "[config]\nformat = \"SBDBC1\"\n[database]\npath = \"" + db.string() + "\"\ntotal_pages = " + pages +
           "\n[principal]\nuser = \"" + user + "\"\npassword = \"" + pw + "\"\nservice_principal = \"NodeService\"\n[packs]\n" +
           "policy_seed_pack_root = \"" + std::string(SB_DEFAULT_POLICY_PACK_ROOT) + "\"\nresource_seed_pack_root = \"" +
           scratchbird::tests::DefaultNativeFixtureResourcePackRoot() + "\"\n";
  };
  {
    const auto target = dbs / "conf-alone.sdb";
    const auto f = work / "alone.conf";
    WriteConf(f, conf_body(target, std::to_string(TotalPages()), std::string(kBootstrapName)), 0600);
    const auto r = RunSbsql(work, "create --mode=embedded --create-config=" + quoted(f) + " --after-create=embedded -- -c 'SELECT 1'", "");
    Check(r.rc == 0 && fs::exists(target) && r.out.find("| 1 ") != std::string::npos,
          "the conf file alone: created, and its password also logs the embedded session in: " + r.out.substr(0, 3000));
    Check(r.out.find(pw) == std::string::npos, "the output never carries the password");
  }
  {
    const auto target = dbs / "conf-override.sdb";
    const auto f = work / "override.conf";
    WriteConf(f, conf_body(target, "1", std::string(kBootstrapName)), 0600);
    const auto refused = RunSbsql(work, "create --mode=embedded --create-config=" + quoted(f) + " --after-create=none", "");
    Check(refused.rc != 0 && refused.out.find("DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT") != std::string::npos && !fs::exists(target),
          "the conf file's own total_pages (1) is used when no option overrides it: " + refused.out.substr(0, 1000));
    const auto r = RunSbsql(work, "create --mode=embedded --create-config=" + quoted(f) + " --total-pages=" + std::to_string(TotalPages()) +
                                      " --after-create=none", "");
    Check(r.rc == 0 && fs::exists(target), "--total-pages overrides the conf file: " + r.out.substr(0, 1000));
  }
  {
    const auto target = dbs / "conf-bad.sdb";
    const auto f = work / "bad.conf";
    WriteConf(f, conf_body(target, std::to_string(TotalPages()), std::string(kBootstrapName)) + "[database]\nshape = \"round\"\n", 0600);
    const auto r = RunSbsql(work, "create --mode=embedded --create-config=" + quoted(f) + " --after-create=none", "");
    Check(r.rc != 0 && r.out.find("SBSQL.CREATE_CONFIG.KEY_UNKNOWN") != std::string::npos && !fs::exists(target),
          "a bad conf file (unknown key) is refused: " + r.out.substr(0, 1000));
    const auto g = work / "noformat.conf";
    WriteConf(g, "[database]\ntotal_pages = 4\n", 0600);
    const auto r2 = RunSbsql(work, "create " + std::string(kBootstrapName) + " " + quoted(target) + common + " --create-config=" + quoted(g) +
                                       " --after-create=none", pw + "\n");
    Check(r2.rc != 0 && r2.out.find("SBSQL.CREATE_CONFIG.FORMAT_MISSING") != std::string::npos && !fs::exists(target),
          "a conf file without its format is refused: " + r2.out.substr(0, 1000));
  }
  {
    const auto target = dbs / "conf-open.sdb";
    const auto f = work / "open.conf";
    WriteConf(f, conf_body(target, std::to_string(TotalPages()), std::string(kBootstrapName)), 0644);
    const auto r = RunSbsql(work, "create --mode=embedded --create-config=" + quoted(f) + " --after-create=none", "");
    Check(r.rc != 0 && r.out.find("SBSQL.CREATE_CONFIG.PERMISSIONS_TOO_OPEN") != std::string::npos && !fs::exists(target) &&
              r.out.find(pw) == std::string::npos,
          "a group/world-readable conf file holding a password is refused: " + r.out.substr(0, 1000));
  }
  artifacts.Cleanup();
  std::printf("native_create_cli: %d driver checks passed\n", checks);
  return 0;
}

// ---- round 11: several native embedded databases open in ONE process (SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21) -------------------
// Real files, created in THIS process (the standalone create, then opened here: create-then-open in one process), page sizes mixed.
// Each open is the full embedded open (process steps shared through the process host; per database: the hosted open, its loop,
// L5 and agents, FCMA/PAMA, the write gate, its memory budget). The write is the one a native session makes today (native SQL DML
// and DDL are not built: SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED): COMMIT, which writes the transaction's durable header and its
// committed state; it is read back from the file OFFLINE after the database is closed, then the database is reopened.
namespace multi {
struct Db {
  std::string label;
  fs::path path;
  std::uint32_t page_size = 0;
  std::unique_ptr<EmbeddedSbsql> sbsql;
  scratchbird::core::platform::Uuid committed_uuid{};
  std::vector<scratchbird::core::platform::Uuid> committed;  // every COMMIT on this file, in order (committed_uuid is the last)
  std::array<std::uint8_t, 16> database_uuid{};
};
std::string CreateTextPs(const fs::path& target, std::uint32_t page_size) {
  return "CREATE DATABASE " + Lit(target.string()) + " USER " + Lit(kBootstrapName) + " PASSWORD " + Lit(kBootstrapPassword) +
         " PAGE_SIZE " + std::to_string(page_size) + " LENGTH " +
         std::to_string(scratchbird::tests::NativeFixtureDefaultTotalPages(page_size)) + " PAGES SERVICE PRINCIPAL 'NodeService'";
}
bool SelectOne(EmbeddedSbsql& s, std::string* why) {
  const auto ran = s.wire->RunPipeline("SELECT 1", true);
  std::vector<std::uint32_t> oids;
  std::vector<std::vector<std::optional<std::string>>> rows;
  const bool ok = ran.accepted && !ran.messages.has_errors() && es::DecodePublicResultRowsForTest(ran.server_result_payload, &oids, &rows) &&
                  rows.size() == 1 && rows[0].size() == 1 && rows[0][0] && *rows[0][0] == "1";
  if (!ok && why) *why = Codes(ran.messages);
  return ok;
}
void Open(Db& db) {
  db.sbsql = std::make_unique<EmbeddedSbsql>(db.path);
  auto* client = db.sbsql->client();
  es::MessageVectorSet messages;
  srv::NativeLoginThrottle().Clear();
  es::AuthCredentialEnvelope credentials;
  credentials.principal = std::string(kBootstrapName);
  credentials.credential_evidence = std::string(kBootstrapPassword);
  credentials.credential_evidence_present = true;
  credentials.requested_language = "en";
  credentials.application_name = "native_embedded_multi_open";
  const bool attached = client != nullptr && client->AuthenticateAndAttach(credentials, &db.sbsql->session(), &messages);
  Check(attached && db.sbsql->session().authenticated,
        db.label + ": opened embedded in this process and logged in: attached=" + std::to_string(attached) + " database_open=" +
            std::to_string(client != nullptr && client->DatabaseOpen()) + " diagnostics=" + std::to_string(messages.diagnostics.size()) + " " +
            Codes(messages));
  std::copy(db.sbsql->session().database_uuid.bytes.begin(), db.sbsql->session().database_uuid.bytes.end(), db.database_uuid.begin());
  std::string why;
  Check(SelectOne(*db.sbsql, &why), db.label + ": SELECT 1 answers: " + why);
}
void Commit(Db& db) {
  const auto before = db.sbsql->session().transaction_uuid;
  const auto before_id = db.sbsql->session().local_transaction_id;
  const auto ran = db.sbsql->wire->RunPipeline("COMMIT", true);
  Check(ran.accepted && !ran.messages.has_errors() && !(db.sbsql->session().transaction_uuid == before) &&
            db.sbsql->session().local_transaction_id != before_id,
        db.label + ": COMMIT ends the session's transaction and the session is in a new one: " + Codes(ran.messages));
  db.committed_uuid = before;
  db.committed.push_back(before);
}
void Close(Db& db) {
  es::MessageVectorSet ended;
  (void)db.sbsql->wire->DisconnectExecutionRoute(&ended);
  db.sbsql.reset();
}
// The committed transaction, read from the closed file: its header carries its UUID and its state word says committed.
// Every COMMIT this test made on the file is checked (round 11 review: the reopened B's own commit, and A's and C's commits made
// while B was closed, are in their files too).
void CommittedInFile(const Db& db) {
  const auto view = scratchbird::tests::offline::ReadInventory(db.path, db.page_size);
  Check(!db.committed.empty(), db.label + ": the test committed on this file");
  for (const auto& uuid : db.committed) {
  bool found = false;
  for (const auto& [order, header] : view.headers) {
    if (!(header.transaction_uuid == uuid)) continue;
    found = true;
    const auto word = view.words.find(order);
    Check(word != view.words.end() && word->second.state == scratchbird::storage::page::TipStateCode::committed &&
              header.final_state == scratchbird::storage::page::TipStateCode::committed && header.commit_time_utc_ns != 0,
          db.label + ": the committed transaction's header and state word in the file say committed");
  }
  Check(found, db.label + ": the file holds the header of the committed transaction");
  }
}
const srv::EmbeddedProcessHostState::Database* Budget(const srv::EmbeddedProcessHostState& s, const Db& db) {
  for (const auto& d : s.databases)
    if (d.database_uuid == db.database_uuid) return &d;
  return nullptr;
}
// The process budget's reserved bytes are exactly the process-only crypto reservation plus every database budget's reserved bytes:
// no reservation outside a database or the process crypto provider (every reservation is charged to the process AND its database).
void Accounted(const std::string& when) {
  const auto s = srv::ObserveEmbeddedProcessHost();
  std::uint64_t sum = s.process_crypto_reserved_bytes;
  std::string detail;
  for (const auto& d : s.databases) {
    sum += d.reserved_bytes;
    detail += " db_reserved=" + std::to_string(d.reserved_bytes) + "/hard=" + std::to_string(d.hard_limit_bytes);
  }
  std::cout << "MEMORY " << when << " process_hard=" << s.process_hard_limit_bytes << " process_reserved=" << s.process_reserved_bytes
            << " crypto=" << s.process_crypto_reserved_bytes << detail << std::endl;
  Check(s.process_reserved_bytes == sum && s.process_reserved_bytes <= s.process_hard_limit_bytes,
        when + ": process reserved = crypto + sum of database budgets, within the process hard limit (process_reserved=" +
            std::to_string(s.process_reserved_bytes) + " sum=" + std::to_string(sum) + ")");
}
}  // namespace multi

int MultiMode(const std::string& self) {
  scratchbird::tests::OwnedTempDirectory artifacts;
  const auto root = artifacts.path();
  int status = 0;
  std::vector<multi::Db> dbs(3);
  const std::uint32_t sizes[3] = {16384, 8192, 4096};
  for (int i = 0; i < 3; ++i) {
    dbs[i].label = std::string("db") + char('A' + i) + "@" + std::to_string(sizes[i]);
    dbs[i].page_size = sizes[i];
    dbs[i].path = root / (std::string("multi-") + char('a' + i) + ".sdb");
  }
  // (1) create the three files in THIS process (the standalone create runs under the process host's steps).
  {
    EmbeddedSbsql maker({});
    for (auto& db : dbs) {
      const auto ran = maker.wire->RunPipeline(multi::CreateTextPs(db.path, db.page_size), true);
      Check(ran.accepted && HasCode(ran.messages, "DATABASE.CREATED") && fs::exists(db.path) &&
                fs::file_size(db.path) == std::uint64_t{db.page_size} * scratchbird::tests::NativeFixtureDefaultTotalPages(db.page_size),
            db.label + ": created in this process: " + Codes(ran.messages));
      Check(FlocksOn(db.path) == 0 && DescriptorsOn(db.path) == 0, db.label + ": the create left it closed");
    }
  }
  {
    const auto s = srv::ObserveEmbeddedProcessHost();
    Check(s.bootstrapped && !s.failed && s.users == 0 && s.delegated_database_loops == 0,
          "after the creates: the process steps ran once, nothing holds them, no database loop");
  }
  // (2) open A (the same process that created it), COMMIT; then B (two open), then C (three open). Every one keeps serving.
  multi::Open(dbs[0]);
  multi::Commit(dbs[0]);
  multi::Accounted("one open");
  multi::Open(dbs[1]);
  multi::Commit(dbs[1]);
  {
    std::string why;
    Check(multi::SelectOne(*dbs[0].sbsql, &why), "two open: A still answers: " + why);
  }
  multi::Accounted("two open");
  multi::Open(dbs[2]);
  multi::Commit(dbs[2]);
  for (auto& db : dbs) {
    std::string why;
    Check(multi::SelectOne(*db.sbsql, &why), "three open: " + db.label + " answers: " + why);
    Check(FlocksOn(db.path) >= 1, "three open: this process holds " + db.label + "'s ownership flock");
  }
  {
    const auto s = srv::ObserveEmbeddedProcessHost();
    Check(s.users == 3 && s.delegated_database_loops == 3 && ThreadsNamed(::getpid(), "sb-db-loop") == 3,
          "three open: three holds, three delegated database loops, three sb-db-loop threads (users=" + std::to_string(s.users) +
              " delegated=" + std::to_string(s.delegated_database_loops) + " loops=" + std::to_string(ThreadsNamed(::getpid(), "sb-db-loop")) + ")");
    for (const auto& db : dbs) {
      const auto* b = multi::Budget(s, db);
      Check(b != nullptr && b->reserved_bytes > 0 && b->hard_limit_bytes > 0 && b->hard_limit_bytes <= s.process_hard_limit_bytes,
            "three open: " + db.label + " has its own budget under the process limit, with its own reservations");
    }
  }
  multi::Accounted("three open");
  std::cout << "THREADS three_open total=" << std::distance(fs::directory_iterator("/proc/self/task"), fs::directory_iterator{})
            << " l5=" << ThreadsNamed(::getpid(), "sb-l5") << std::endl;
  // (3) single-user: a second process (embedded, or SBsrv) is refused on each held file; so is a second open in THIS process.
  for (const auto& db : dbs) {
    const auto out = Capture("'" + self + "' open '" + db.path.string() + "' " + std::string(kBootstrapName), &status);
    std::cout << "SECOND_PROCESS " << db.label << " status=" << status << " " << out.substr(0, 400) << std::endl;
    Check(status != 0 && out.find("OPEN_OK") == std::string::npos && out.find("ARCH.DATABASE_MULTI_OWNER") != std::string::npos,
          db.label + ": a second process's embedded open is refused (ARCH.DATABASE_MULTI_OWNER): " + out.substr(0, 1500));
  }
  {
    Sbsrv server(dbs[0].path, root / "srv-refused");
    const bool up = server.up;
    const auto log = server.Log();
    server.Stop();
    const auto at = log.find("\"code\"");
    std::cout << "SBSRV_ON_HELD up=" << up << " " << (at == std::string::npos ? log.substr(0, 400) : log.substr(at, 300)) << std::endl;
    Check(!up, dbs[0].label + ": SBsrv cannot open a file this process holds: " + log.substr(0, 1500));
  }
  {
    EmbeddedSbsql twice(dbs[0].path);
    es::MessageVectorSet messages;
    es::AuthCredentialEnvelope credentials;
    credentials.principal = std::string(kBootstrapName);
    credentials.credential_evidence = std::string(kBootstrapPassword);
    credentials.credential_evidence_present = true;
    credentials.requested_language = "en";
    credentials.application_name = "native_embedded_multi_open";
    srv::NativeLoginThrottle().Clear();
    const bool opened = twice.client()->AuthenticateAndAttach(credentials, &twice.session(), &messages);
    std::cout << "SAME_PROCESS_SECOND_OPEN opened=" << opened << " " << Codes(messages) << std::endl;
    Check(!opened, dbs[0].label + ": a second open of the same file in THIS process is refused: " + Codes(messages));
  }
  // (4) close B: A and C keep serving; B's budget holds nothing; its commit is in its file; then reopen B.
  const auto before_close = srv::ObserveEmbeddedProcessHost();
  multi::Close(dbs[1]);
  {
    const auto s = srv::ObserveEmbeddedProcessHost();
    const auto* b = multi::Budget(s, dbs[1]);
    const int loops = ThreadsNamed(::getpid(), "sb-db-loop");
    const int flocks = FlocksOn(dbs[1].path);
    Check((b == nullptr || b->reserved_bytes == 0) && s.users == 2 && s.delegated_database_loops == 2 && loops == 2 && flocks == 0,
          "B closed: its budget holds nothing, two holds and two loops remain, B's flock is released (b_reserved=" +
              std::to_string(b ? b->reserved_bytes : 0) + " users=" + std::to_string(s.users) + " delegated=" +
              std::to_string(s.delegated_database_loops) + " loops=" + std::to_string(loops) + " flocks=" + std::to_string(flocks) + ")");
    for (const int i : {0, 2}) {
      std::string why;
      Check(multi::SelectOne(*dbs[i].sbsql, &why), "B closed: " + dbs[i].label + " still answers: " + why);
      multi::Commit(dbs[i]);  // and still takes a durable write while B is closed
      const auto* was = multi::Budget(before_close, dbs[i]);
      const auto* now = multi::Budget(s, dbs[i]);
      Check(was && now && now->reserved_bytes > 0 && now->hard_limit_bytes == was->hard_limit_bytes,
            "B closed: " + dbs[i].label + "'s budget is still there, same limit");
    }
  }
  multi::Accounted("B closed");
  multi::CommittedInFile(dbs[1]);
  multi::Open(dbs[1]);
  {
    std::string why;
    Check(multi::SelectOne(*dbs[1].sbsql, &why), "B reopened: B answers: " + why);
  }
  multi::Commit(dbs[1]);  // the reopened B's own write
  multi::Accounted("B reopened");
  // (5) close everything; each commit is in its file; nothing is held; the host shuts down; then nothing more can open.
  for (const int i : {0, 2, 1}) multi::Close(dbs[i]);
  {
    const auto s = srv::ObserveEmbeddedProcessHost();
    Check(s.users == 0 && s.delegated_database_loops == 0 && ThreadsNamed(::getpid(), "sb-db-loop") == 0 && ThreadsNamed(::getpid(), "sb-l5") == 0,
          "all closed: no hold, no delegated loop, no sb-db-loop / sb-l5 thread");
    for (const auto& db : dbs) Check(FlocksOn(db.path) == 0, db.label + ": released");
  }
  multi::Accounted("all closed");
  for (const auto& db : dbs) multi::CommittedInFile(db);
  std::string code;
  Check(srv::ShutdownEmbeddedProcessHost(&code), "the process host shuts down once nothing holds it: " + code);
  // OLD (removed round 11): a later open in THIS process was expected to be refused with EMBEDDED.PROCESS_HOST_SHUT_DOWN. It
  // cannot be: OPENSSL_cleanup has run, and building any refusal draws a diagnostic occurrence UUID from OpenSSL (it crashed in
  // RAND_bytes). Shutdown is documented as the process's last engine act (embedded_process_host.hpp); nothing here calls the
  // engine after it.
  if ((false)) {
    EmbeddedSbsql late(dbs[0].path);
    es::MessageVectorSet messages;
    es::AuthCredentialEnvelope credentials;
    credentials.principal = std::string(kBootstrapName);
    credentials.credential_evidence = std::string(kBootstrapPassword);
    credentials.credential_evidence_present = true;
    credentials.requested_language = "en";
    srv::NativeLoginThrottle().Clear();
    Check(!late.client()->AuthenticateAndAttach(credentials, &late.session(), &messages) && HasCode(messages, "EMBEDDED.PROCESS_HOST_SHUT_DOWN"),
          "after the shutdown this process cannot open again (OpenSSL cannot be restarted): " + Codes(messages));
  }
  // (6) the files are whole: each opens in a new process.
  for (const auto& db : dbs) {
    const auto out = Capture("'" + self + "' open '" + db.path.string() + "' " + std::string(kBootstrapName), &status);
    Check(status == 0 && out.find("OPEN_OK") != std::string::npos, db.label + ": opens in a new process afterwards: " + out.substr(0, 1500));
  }
  artifacts.Cleanup();
  std::printf("native_embedded_multi_open: %d checks passed\n", checks);
  return 0;
}

int Driver(const std::string& self) {
  scratchbird::tests::OwnedTempDirectory artifacts;
  const auto root = artifacts.path();
  const auto host_dir = root / "host";
  const auto out = root / "out";
  fs::create_directory(host_dir);
  fs::create_directory(out);
  const auto host_path = host_dir / "host.sdb";
  const auto missing_member = host_dir / "declared-missing.sbm";
  int status = 0;
  const auto created = Capture("'" + std::string(SB_NATIVE_LOGIN_MATERIAL_TEST_BIN) + "' create '" + host_path.string() + "' " +
                                   std::to_string(kPageSize),
                               &status);
  Check(status == 0 && created.starts_with("CREATED "), "the host database is created (production create): " + created);
  const auto forged = Capture("'" + self + "' forge '" + host_path.string() + "'", &status);
  Check(status == 0 && forged.find("FORGE_OK") != std::string::npos, "the member forge child: " + forged.substr(0, 3000));
  Check(!fs::exists(missing_member), "the declared member's file does not exist");

  // ---- P2 ----------------------------------------------------------------------------------------------------------------------
  const auto p2 = out / "p2.sdb";
  {
    Sbsrv server(host_path, root / "srv-host");
    Check(server.up, "P2 SBsrv serves the host (with its declared, missing member): " + server.Log().substr(0, 3000));
    const int host_flocks = FlocksOn(host_path, server.pid);
    const int loops_before = ThreadsNamed(server.pid, "sb-db-loop");
    Check(host_flocks >= 1, "P2 SBsrv holds the host's ownership flock");
    IpcSbsql client(server.endpoint);
    es::MessageVectorSet messages;
    Check(client.Login(kBootstrapName, &messages) && client.session().authenticated, "P2 a real SBPS client logs in: " + Codes(messages));
    const auto txn_before = client.session().transaction_uuid;
    const auto local_before = client.session().local_transaction_id;
    // (1) the create.
    {
      const auto ran = client.wire->RunPipeline(CreateText(p2), true);
      Check(ran.accepted && HasCode(ran.messages, "DATABASE.CREATED") && FieldOf(ran.messages, "create_route") == "server_detached" &&
                fs::exists(p2),
            "P2 CREATE DATABASE text over SBPS: SBsrv creates the new file: " + Codes(ran.messages) + " server log: " +
                server.Log().substr(server.Log().size() > 4000 ? server.Log().size() - 4000 : 0));
    }
    Check(FlocksOn(host_path, server.pid) == host_flocks, "P2 SBsrv still holds its host flock");
    Check(DescriptorsOn(p2, server.pid) == 0 && FlocksOn(p2, server.pid) == 0,
          "P2 SBsrv holds no descriptor and no flock on the new file (it never opened it)");
    Check(ThreadsNamed(server.pid, "sb-db-loop") == loops_before, "P2 SBsrv's database loop thread count is unchanged");
    Check(client.session().transaction_uuid == txn_before && client.session().local_transaction_id == local_before,
          "P2 the session's transaction is unchanged (the create is not a statement in it)");
    std::string why;
    Check(client.SelectOne(&why), "P2 SELECT 1 still runs on the host: " + why);
    // (2) conflicts: refused by the PARSER, nothing sent.
    const auto conflict = [&](const fs::path& target, std::string_view user, std::string_view service, const std::string& what) {
      const auto ran = client.wire->RunPipeline(CreateText(target, user, service), true);
      Check(!ran.accepted && HasCodePrefix(ran.messages, "SBSQL.CREATE.") && FieldOf(ran.messages, "create_sent") == "false" &&
                !fs::exists(target),
            "P2 " + what + " is refused by the SBsql rule with nothing sent: " + Codes(ran.messages));
    };
    conflict(out / "c-dba.sdb", "dba", "NodeService", "USER 'dba' beside the DBA group");
    conflict(out / "c-root.sdb", kBootstrapName, "root", "SERVICE PRINCIPAL 'root' against the reserved ROOT");
    conflict(out / "c-pair.sdb", "nodeservice", "NodeService", "USER 'nodeservice' beside SERVICE PRINCIPAL 'NodeService'");
    // The first conflict sent RAW (no parser step) is created by the byte-exact engine: the parser stopped it above.
    {
      auto* raw = es::SbsqlTestWireSessionTestAccess::Server(*client.wire);
      Check(raw != nullptr, "the wire session holds its SBPS client");
      cw::Request request;
      request.target_path = (out / "raw-dba.sdb").string();
      request.database_name = "raw_dba";
      std::copy(cat::kCatalogLanguage_en.bytes.begin(), cat::kCatalogLanguage_en.bytes.end(), request.database_language.begin());
      request.page_size_bytes = kPageSize;
      request.total_pages = TotalPages();
      request.bootstrap_principal_name = "dba";
      request.bootstrap_credential_fingerprint = Verifier();
      request.internal_service_principal_name = "NodeService";
      const auto made = raw->CreateDatabaseDetached(client.session(), request);
      Check(made.ok && fs::exists(out / "raw-dba.sdb"),
            "P2 the same USER 'dba' sent raw over SBPS (no parser step) is created by the byte-exact engine: " + Codes(made.messages));
      // A relative target is refused on the wire (it would resolve against SBsrv's working directory).
      request.target_path = "relative.sdb";
      const auto relative = raw->CreateDatabaseDetached(client.session(), request);
      Check(!relative.ok && HasCode(relative.messages, "DATABASE.CREATE_TARGET_NOT_ABSOLUTE"),
            "P2 a relative target is refused on the wire: " + Codes(relative.messages));
    }
    // (3) host-file targets: the parser's check passes (create_sent=true); the engine refuses with its own code.
    const auto host_file = [&](const fs::path& target, std::string_view detail, const std::string& what) {
      const auto existed = fs::exists(target);
      const auto ran = client.wire->RunPipeline(CreateText(target), true);
      Check(!ran.accepted && HasCode(ran.messages, "DATABASE.CREATE_TARGET_IS_HOST_FILE") && FieldOf(ran.messages, "detail").ends_with(detail) &&
                FieldOf(ran.messages, "create_sent") == "true" && fs::exists(target) == existed,
            "P2 " + what + " is refused DATABASE.CREATE_TARGET_IS_HOST_FILE: " + Codes(ran.messages));
    };
    host_file(host_path, "create_target_is_host_database_file", "the host's own file");
    host_file(missing_member, "create_target_is_a_filespace_member_the_host_catalog_declares",
              "the filespace member the host's catalog declares (its file missing)");
    host_file(host_dir / "." / "declared-missing.sbm", "create_target_is_a_filespace_member_the_host_catalog_declares",
              "the declared member by a non-normal spelling");
    Check(!fs::exists(missing_member), "P2 no file was created at the declared member's path");
    // (4) text refusals.
    const auto refused = [&](const std::string& sql, std::string_view code, const std::string& what) {
      const auto r = client.wire->RunPipeline(sql, true);
      Check(!r.accepted && HasCode(r.messages, code), "P2 " + what + ": " + Codes(r.messages));
    };
    refused("CREATE DATABASE p2name", "SBSQL.CREATE_DATABASE.PATH_REQUIRED", "the identifier form carries no path");
    refused(CreateText(out / "t.sdb", kBootstrapName, "NodeService", "TEMPLATE other"), "SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED",
            "a specification option not honoured is refused");
    refused(CreateText(out / "l.sdb", kBootstrapName, "NodeService", "LANGUAGE 'xx-YY'"), "SBSQL.CREATE_DATABASE.LANGUAGE_UNKNOWN",
            "an unknown language tag is refused");
    Check(!fs::exists(out / "t.sdb") && !fs::exists(out / "l.sdb"), "P2 no refused text left a file");
    Check(client.SelectOne(&why) && FlocksOn(host_path, server.pid) == host_flocks, "P2 the host still serves: " + why);
    server.Stop();
  }
  // The P2 file: a second SBsrv and an embedded client open it.
  SbsrvOpens(p2, root / "srv-p2", std::string(kBootstrapName), "P2 file");
  {
    const auto opened = Capture("'" + self + "' open '" + p2.string() + "' " + std::string(kBootstrapName), &status);
    Check(status == 0 && opened.find("OPEN_OK") != std::string::npos, "P2 file: an embedded client (new process): " + opened.substr(0, 3000));
  }

  // ---- P1 (a): the worker's embedded client with no database open -----------------------------------------------------------------
  const auto p1_dir = root / "p1";
  fs::create_directory(p1_dir);
  {
    const auto made = Capture("'" + self + "' p1 '" + p1_dir.string() + "'", &status);
    std::cout << made.substr(0, 3000) << std::endl;
    Check(status == 0 && made.find("P1_OK") != std::string::npos, "P1 the embedded standalone create child");
  }
  {
    const auto text_dir = root / "text";
    fs::create_directory(text_dir);
    const auto made = Capture("'" + self + "' text '" + text_dir.string() + "'", &status);
    std::cout << made.substr(0, 3000) << std::endl;
    Check(status == 0 && made.find("TEXT_OK") != std::string::npos, "the CREATE DATABASE clauses and CONFIG child (P1)");
    const auto opened = Capture("'" + self + "' open '" + (text_dir / "text-user.sdb").string() + "' text_owner", &status);
    Check(status == 0 && opened.find("OPEN_OK") != std::string::npos,
          "USER 'text_owner' / PASSWORD: the file opens embedded and that principal logs in: " + opened.substr(0, 2000));
    const auto conf_opened = Capture("'" + self + "' open '" + (text_dir / "conf-alone.sdb").string() + "' " + std::string(kBootstrapName), &status);
    Check(status == 0 && conf_opened.find("OPEN_OK") != std::string::npos, "the CONFIG-alone file opens embedded: " + conf_opened.substr(0, 2000));
  }
  const auto p1 = p1_dir / "p1.sdb";
  {
    const auto opened = Capture("'" + self + "' open '" + p1.string() + "' " + std::string(kBootstrapName), &status);
    Check(status == 0 && opened.find("OPEN_OK") != std::string::npos, "P1 file: an embedded client (new process): " + opened.substr(0, 3000));
  }
  SbsrvOpens(p1, root / "srv-p1", std::string(kBootstrapName), "P1 file");

  // ---- P1 (b): the shipped client binary's embedded create ------------------------------------------------------------------------
  // OLD (first draft): `SBsql bootstrap ... --mode=embedded` without --platform-profile. Measured: BOOTSTRAP.AUTH_DB_INPUT_INVALID --
  // `bootstrap` is the administrator service-account handoff and requires a platform profile (ParseFirstPrincipalBootstrapArgs). The
  // current-OS-user embedded create of the shipped binary is `SBsql create`: it creates and closes the file in its own process, then
  // starts a dedicated SBsrv on it and connects (create_and_connect.cpp). That is P1 followed by an SBsrv open, from the real entry.
  // NEW (round 10): the CLI link change landed; RunFirstPrincipalBootstrap now calls CheckPlannedCreateNames, and the refusal is
  // checked by the "cli" mode (sbsql_sblr_alignment_native_create_cli), along with each --after-create outcome. OLD note follows.
  // NOT checked here: the planned-names check. Both `create` and `bootstrap` run RunFirstPrincipalBootstrap, which does not yet call
  // CheckPlannedCreateNames (the link change it needs is in drivers/tool/cli/CMakeLists.txt, held by the owner: round 9 HARD STOP).
  const auto shipped = p1_dir / "shipped.sdb";
  {
    const auto sdir = root / "srv-shipped-create";
    fs::create_directories(sdir / "control");
    fs::create_directories(sdir / "data");
    {
      std::ofstream conf(sdir / "server.conf");
      conf << "[config]\nformat = \"SBCD1\"\n[server.runtime]\ncontrol_dir = \"" << (sdir / "control").string() << "\"\ndata_dir = \""
           << (sdir / "data").string() << "\"\n";
    }
    const auto out = sdir / "sbsql.out";
    // Output goes to a file, not a pipe: the dedicated SBsrv inherits the descriptor and keeps running after SBsql exits.
    const std::string command = "printf '%s\\n%s\\n' '" + std::string(kBootstrapPassword) + "' '" + std::string(kBootstrapPassword) + "' | '" +
                                std::string(SB_ISQL_TEST_BIN) + "' create " + std::string(kBootstrapName) + " '" + shipped.string() +
                                "' --mode=embedded --policy-seed-pack-root=" + std::string(SB_DEFAULT_POLICY_PACK_ROOT) +
                                " --resource-seed-pack-root=" + scratchbird::tests::DefaultNativeFixtureResourcePackRoot() +
                                " --total-pages=" + std::to_string(TotalPages()) + " --service-principal=NodeService --start-server='" +
                                std::string(SB_SERVER_TEST_BIN) + "' --server-config='" + (sdir / "server.conf").string() + "' --ipc-path='" +
                                (sdir / "control" / "server.sock").string() + "' --password-stdin --connect-password-stdin -- -c 'SELECT 1' > '" +
                                out.string() + "' 2>&1";
    const int raw = std::system(command.c_str());
    std::string made;
    {
      std::ifstream in(out);
      made.assign(std::istreambuf_iterator<char>(in), {});
    }
    // Stop the dedicated server before any Check (a failed Check leaves without destructors).
    long server_pid = 0;
    if (const auto at = made.find("server_pid="); at != std::string::npos) server_pid = std::strtol(made.c_str() + at + 11, nullptr, 10);
    if (server_pid > 0) {
      ::kill(static_cast<pid_t>(server_pid), SIGTERM);
      for (int i = 0; i < 500 && ::kill(static_cast<pid_t>(server_pid), 0) == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      if (::kill(static_cast<pid_t>(server_pid), 0) == 0) ::kill(static_cast<pid_t>(server_pid), SIGKILL);
    }
    Check(raw == 0 && made.find("database_state=created") != std::string::npos &&
              made.find("creation_handoff=verified_and_closed") != std::string::npos && fs::exists(shipped),
          "P1 the shipped SBsql binary creates the file through its embedded create and closes it: " + made.substr(0, 3000));
    Check(server_pid > 0 && made.find("server_ready=true") != std::string::npos && made.find("| 1 ") != std::string::npos,
          "SBsql file: the dedicated SBsrv SBsql started opens it and SELECT 1 answers over local IPC: " + made.substr(0, 3000));
  }
  {
    const auto opened = Capture("'" + self + "' open '" + shipped.string() + "' " + std::string(kBootstrapName), &status);
    Check(status == 0 && opened.find("OPEN_OK") != std::string::npos, "SBsql file: an embedded client (new process): " + opened.substr(0, 3000));
  }
  SbsrvOpens(shipped, root / "srv-shipped", std::string(kBootstrapName), "SBsql file");

  artifacts.Cleanup();
  std::printf("native_create_paths: %d driver checks passed\n", checks);
  return 0;
}
// ---- round 12: the shipped SBsql's \attach / \list / \use / \detach (SB_SBSQL_MULTI_ATTACH, owner approved 2026-12-22) --------------
// One real SBsql process (interactive, stdin from a pipe this test holds, output to a file) holds two native embedded files A and B.
// Each step is a chunk of input ending in `\echo <marker>`; the test waits for the marker, checks that chunk's output, and between
// chunks checks the files from OUTSIDE the process: who holds a flock, and whether a NEW SBsql process can open the file (A refused
// with ARCH.DATABASE_MULTI_OWNER while held; B served after \detach). The startup alias ("main", whose bridge thread made the
// process host's first Acquire) is detached too, then its file reattached in the same process.
namespace isql_attach {
struct Session {
  pid_t pid = -1;
  int stdin_fd = -1;
  fs::path out;
  std::size_t consumed = 0;  // output already handed to a chunk
  int marker = 0;
};
std::string ReadAll(const fs::path& file) {
  std::ifstream in(file);
  return std::string((std::istreambuf_iterator<char>(in)), {});
}
Session Start(const fs::path& work, const fs::path& database) {
  Session s;
  s.out = work / "attach-session.out";
  int fds[2];
  Check(::pipe(fds) == 0, "a pipe for SBsql's stdin");
  const std::string pw = "--password=" + std::string(kBootstrapPassword);
  const pid_t child = ::fork();
  Check(child >= 0, "fork SBsql");
  if (child == 0) {
    const int fd = ::open(s.out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) ::_exit(120);
    ::dup2(fds[0], STDIN_FILENO);
    ::dup2(fd, STDOUT_FILENO);
    ::dup2(fd, STDERR_FILENO);
    for (int i = 3; i < 1024; ++i) ::close(i);
    ::setenv("HOME", work.c_str(), 1);  // SBsql's history file stays in the fixture
    ::execl(SB_ISQL_TEST_BIN, SB_ISQL_TEST_BIN, database.c_str(), "-U", std::string(kBootstrapName).c_str(), pw.c_str(), "--mode=embedded", "-q",
            static_cast<char*>(nullptr));
    ::_exit(121);
  }
  ::close(fds[0]);
  s.pid = child;
  s.stdin_fd = fds[1];
  return s;
}
// Sends `input` then `\echo ISQL_ATTACH_MARK_<n>`; returns the output from the previous marker up to this one.
std::string Step(Session& s, const std::string& input) {
  const std::string mark = "ISQL_ATTACH_MARK_" + std::to_string(++s.marker);
  const std::string text = input + "\\echo " + mark + "\n";
  Check(::write(s.stdin_fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()), "write a chunk to SBsql: " + mark);
  for (int i = 0; i < 6000; ++i) {  // at most 120 s for one chunk
    const auto all = ReadAll(s.out);
    const auto at = all.find(mark + "\n", s.consumed);
    if (at != std::string::npos) {
      std::string chunk = all.substr(s.consumed, at - s.consumed);
      s.consumed = at + mark.size() + 1;
      return chunk;
    }
    int status = 0;
    if (::waitpid(s.pid, &status, WNOHANG) == s.pid) {
      s.pid = -1;
      Check(false, "SBsql exited before " + mark + ": " + all.substr(s.consumed, 3000));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  Check(false, "SBsql did not reach " + mark + ": " + ReadAll(s.out).substr(s.consumed, 3000));
  return {};
}
std::size_t Count(const std::string& text, std::string_view what) {
  std::size_t n = 0;
  for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
  return n;
}
struct Outside {
  int rc = -1;
  std::string out;
};
// A NEW SBsql process opens `database` embedded and runs SELECT 1.
Outside OpenFromOutside(const fs::path& work, const fs::path& database) {
  static int n = 0;
  const auto out = work / ("outside-" + std::to_string(++n) + ".out");
  const std::string pw = "--password=" + std::string(kBootstrapPassword);
  const pid_t child = ::fork();
  Check(child >= 0, "fork the outside SBsql");
  if (child == 0) {
    const int fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) ::_exit(120);
    const int null_in = ::open("/dev/null", O_RDONLY);
    ::dup2(null_in, STDIN_FILENO);
    ::dup2(fd, STDOUT_FILENO);
    ::dup2(fd, STDERR_FILENO);
    for (int i = 3; i < 1024; ++i) ::close(i);
    ::setenv("HOME", work.c_str(), 1);
    ::execl(SB_ISQL_TEST_BIN, SB_ISQL_TEST_BIN, database.c_str(), "-U", std::string(kBootstrapName).c_str(), pw.c_str(), "--mode=embedded", "-q", "-c",
            "SELECT 1", static_cast<char*>(nullptr));
    ::_exit(121);
  }
  int status = 0;
  while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }
  Outside r;
  r.rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  r.out = ReadAll(out);
  return r;
}
bool Served(const Outside& r) { return r.rc == 0 && r.out.find("| 1 ") != std::string::npos; }
bool RefusedAsHeld(const Outside& r) {
  return r.rc != 0 && r.out.find("ARCH.DATABASE_MULTI_OWNER") != std::string::npos && r.out.find("| 1 ") == std::string::npos;
}
}  // namespace isql_attach

int IsqlAttachMode() {
  namespace ia = isql_attach;
  scratchbird::tests::OwnedTempDirectory artifacts;
  const auto root = artifacts.path();
  const auto work = root / "work";
  fs::create_directory(work);
  const std::string pw(kBootstrapPassword);
  const std::string common = " --mode=embedded --policy-seed-pack-root=" + std::string(SB_DEFAULT_POLICY_PACK_ROOT) +
                             " --resource-seed-pack-root=" + scratchbird::tests::DefaultNativeFixtureResourcePackRoot() +
                             " --total-pages=" + std::to_string(TotalPages()) + " --service-principal=NodeService --password-stdin --after-create=none";
  const auto a = root / "attach-a.sdb";
  const auto b = root / "attach-b.sdb";
  for (const auto& target : {a, b}) {
    const auto r = RunSbsql(work, "create " + std::string(kBootstrapName) + " '" + target.string() + "'" + common, pw + "\n");
    Check(r.rc == 0 && fs::exists(target) && FlocksByAnyone(target) == 0, "SBsql creates " + target.filename().string() + " and leaves it closed: " + r.out.substr(0, 2000));
  }

  auto s = ia::Start(work, a);
  // (1) attach B beside the startup connection ("main", on A); \list marks main current.
  {
    const auto out = ia::Step(s, "\\attach b " + b.string() + "\n\\list\n");
    Check(out.find("Attached b (embedded)") != std::string::npos, "\\attach b opens B embedded in the same process: " + out);
    Check(out.find("* main ") != std::string::npos && out.find("\n  b ") != std::string::npos && ia::Count(out, "embedded  connected") == 2,
          "\\list shows main (current, marked *) and b, both connected: " + out);
    Check(FlocksOn(a, s.pid) == 1 && FlocksOn(b, s.pid) == 1, "the one SBsql process holds both files");
  }
  // (2) \use each; SELECT 1 and COMMIT on each; \use never commits or rolls back.
  {
    const auto out = ia::Step(s, "\\use b\n\\list\nSELECT 1;\nCOMMIT;\n\\use main\n\\list\nSELECT 1;\nCOMMIT;\n");
    Check(out.find("Using b") != std::string::npos && out.find("* b ") != std::string::npos && out.find("Using main") != std::string::npos &&
              out.find("* main ") != std::string::npos,
          "\\use switches the current attachment and \\list follows it: " + out);
    Check(ia::Count(out, "| 1 ") == 2 && ia::Count(out, "Transaction committed") == 2 && out.find("Error") == std::string::npos,
          "SELECT 1 answers and COMMIT commits on each attachment: " + out);
  }
  // (3) the refusals, each with its own code; nothing changes.
  {
    const auto out = ia::Step(s, "\\attach b " + b.string() + "\n\\attach a2 " + a.string() + "\n\\use nope\n\\detach nope\n\\attach 9x " + b.string() +
                                     "\n\\attach onlyalias\n\\list\n");
    Check(out.find("SBSQL.ATTACH.ALIAS_EXISTS") != std::string::npos, "a duplicate alias is refused (ALIAS_EXISTS): " + out);
    Check(out.find("SBSQL.ATTACH.FILE_ALREADY_ATTACHED") != std::string::npos && out.find("as 'main'") != std::string::npos,
          "attaching a file this process already holds is refused (FILE_ALREADY_ATTACHED, names the holder): " + out);
    Check(ia::Count(out, "SBSQL.ATTACH.ALIAS_UNKNOWN") == 2, "\\use and \\detach of an unknown alias are refused (ALIAS_UNKNOWN): " + out);
    Check(out.find("SBSQL.ATTACH.ALIAS_INVALID") != std::string::npos && out.find("SBSQL.ATTACH.USAGE") != std::string::npos,
          "an invalid alias (ALIAS_INVALID) and a missing target (USAGE) are refused: " + out);
    Check(out.find("* main ") != std::string::npos && out.find("\n  b ") != std::string::npos && ia::Count(out, "embedded  connected") == 2 &&
              out.find("\n  a2 ") == std::string::npos && out.find("\n  onlyalias ") == std::string::npos,
          "after the refusals the attachments are unchanged: " + out);
  }
  // (4) detach B while A stays attached: B is really released (seen from outside), A is still held.
  {
    const auto out = ia::Step(s, "\\detach b\n");
    Check(out.find("Detached b") != std::string::npos, "\\detach b: " + out);
    Check(FlocksOn(b, s.pid) == 0 && FlocksOn(a, s.pid) == 1, "after \\detach b the process holds A only");
    const auto on_b = ia::OpenFromOutside(work, b);
    Check(ia::Served(on_b), "a NEW process opens B after \\detach b: " + on_b.out.substr(0, 2000));
    const auto on_a = ia::OpenFromOutside(work, a);
    Check(ia::RefusedAsHeld(on_a), "a NEW process is still refused on A (ARCH.DATABASE_MULTI_OWNER): " + on_a.out.substr(0, 2000));
  }
  // (5) A (current) still answers after B left.
  {
    const auto out = ia::Step(s, "SELECT 1;\nCOMMIT;\n");
    Check(ia::Count(out, "| 1 ") == 1 && ia::Count(out, "Transaction committed") == 1, "A still answers and commits after \\detach b: " + out);
  }
  // (6) reattach B in the same process (its slot and budget were freed); detach the startup alias main (A): nothing is current.
  {
    const auto out = ia::Step(s, "\\attach b " + b.string() + "\n\\detach main\nSELECT 1;\n\\list\n");
    Check(out.find("Attached b (embedded)") != std::string::npos && out.find("Detached main") != std::string::npos,
          "B reattaches in the same process; the startup alias detaches: " + out);
    Check(out.find("SBSQL.ATTACH.NO_CURRENT_CONNECTION") != std::string::npos && out.find("| 1 ") == std::string::npos &&
              out.find("No attachment is current") != std::string::npos && out.find("\n* ") == std::string::npos,
          "with no current attachment SQL is refused (NO_CURRENT_CONNECTION) and \\list marks none: " + out);
    Check(FlocksOn(a, s.pid) == 0 && FlocksOn(b, s.pid) == 1, "after \\detach main the process holds B only");
    const auto on_a = ia::OpenFromOutside(work, a);
    Check(ia::Served(on_a), "a NEW process opens A after \\detach main: " + on_a.out.substr(0, 2000));
    const auto on_b = ia::OpenFromOutside(work, b);
    Check(ia::RefusedAsHeld(on_b), "a NEW process is refused on the reattached B (ARCH.DATABASE_MULTI_OWNER): " + on_b.out.substr(0, 2000));
  }
  // (7) A reattaches under a new alias; both answer and commit again.
  {
    const auto out = ia::Step(s, "\\attach a " + a.string() + "\n\\use a\nSELECT 1;\nCOMMIT;\n\\use b\nSELECT 1;\nCOMMIT;\n\\list\n");
    Check(out.find("Attached a (embedded)") != std::string::npos && ia::Count(out, "| 1 ") == 2 && ia::Count(out, "Transaction committed") == 2 &&
              out.find("* b ") != std::string::npos && out.find("\n  a ") != std::string::npos,
          "A reattaches as 'a'; SELECT 1 and COMMIT on a and b: " + out);
  }
  // (8) exit disconnects every attachment: the process ends and both files are free.
  {
    const std::string quit = "\\q\n";
    Check(::write(s.stdin_fd, quit.data(), quit.size()) == static_cast<ssize_t>(quit.size()), "send \\q");
    ::close(s.stdin_fd);
    int status = 0;
    while (::waitpid(s.pid, &status, 0) < 0 && errno == EINTR) {
    }
    Check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "SBsql exits 0 after \\q: " + ia::ReadAll(s.out).substr(s.consumed, 2000));
    Check(FlocksByAnyone(a) == 0 && FlocksByAnyone(b) == 0, "after exit nobody holds A or B");
    Check(ia::Served(ia::OpenFromOutside(work, a)) && ia::Served(ia::OpenFromOutside(work, b)), "after exit each file opens in a new process");
    const auto all = ia::ReadAll(s.out);
    Check(all.find(pw) == std::string::npos, "no output carries the password");
  }
  artifacts.Cleanup();
  std::printf("ISQL_ATTACH_OK checks=%d\n", checks);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string(argv[1]) == "forge") return ForgeMode(argv[2]);
  if (argc == 3 && std::string(argv[1]) == "p1") return P1Mode(argv[2]);
  if (argc == 3 && std::string(argv[1]) == "text") return TextMode(argv[2]);
  if (argc == 2 && std::string(argv[1]) == "cli") return CliDriver(fs::read_symlink("/proc/self/exe").string());
  if (argc == 2 && std::string(argv[1]) == "multi") return MultiMode(fs::read_symlink("/proc/self/exe").string());
  if (argc == 2 && std::string(argv[1]) == "isql_attach") return IsqlAttachMode();
  if (argc == 4 && std::string(argv[1]) == "open") return OpenMode(argv[2], argv[3]);
  if (argc == 1) return Driver(fs::read_symlink("/proc/self/exe").string());
  return 2;
}
