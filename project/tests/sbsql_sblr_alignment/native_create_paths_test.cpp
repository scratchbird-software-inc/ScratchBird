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
  Check(client->AuthenticateAndAttach(credentials, &sbsql.session(), &messages) && sbsql.session().authenticated,
        "an embedded client opens the created file and logs in: " + Codes(messages));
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
}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string(argv[1]) == "forge") return ForgeMode(argv[2]);
  if (argc == 3 && std::string(argv[1]) == "p1") return P1Mode(argv[2]);
  if (argc == 4 && std::string(argv[1]) == "open") return OpenMode(argv[2], argv[3]);
  if (argc == 1) return Driver(fs::read_symlink("/proc/self/exe").string());
  return 2;
}
