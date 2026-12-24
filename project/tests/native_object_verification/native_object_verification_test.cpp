// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_OBJECT_VERIFICATION (phase E0, owner direction 2026-12-24).
// Verifies that SQL objects (datatypes, tables, views, sequences, indexes) are created, written and read back correctly through the
// ENGINE API / SBLR / UUID path on production-created native single-file databases. No SQL text anywhere: object references are UUIDs,
// names ride only as CREATE data. SBsql comes later (owner: "make sure the API/SBLR/UUID processes work, we will address SBsql support
// once we are sure the core functionality is working").
//
// Every case runs REAL processes, per page size:
//   1. create   a child process runs the production native create (EngineCreateLifecycle through CreateNativeFixtureDatabase). Create is
//               a detached file write: the creating process never opens the file (owner 2026-12-19).
//   2. census   the independent raw page reader (sb_native_raw_page_census, its own process, no engine reader linked) checks the file and
//               counts pages per (type, owner); `only-file` asserts the directory holds the database file and nothing else.
//   3. write    a NEW process opens the file the way embedded SBsql does (the SBsrv startup steps: the embedded process host, then
//               StartHostedEngine with that host's crypto owner, then ServerAgentRuntime::StartCoordinator: L5, FCMA, PAMA). It logs in
//               through the REAL HandleAuthHandoff (native session + transaction), acquires every statement context through the REAL server
//               handler HandleAcquireStatementContext and takes the receipt the server stored. It never hand-builds an engine request
//               context (a hand-built context without native_served_facts falls through to the legacy store and writes .sb.* side files
//               while reporting success); before every dispatch it copies the receipt's engine context and refuses to go on unless
//               native_served_facts is present. It sends hand-framed SBLR packets (DispatchStatementContextReceipt) and commits through the
//               native loop's boundary (RunNativeTransactionBoundary: the SBLR commit opcode 0x0101 is refused at the dispatch gate).
//   4. census + only-file again; 5. read: another NEW process reopens and reads back by UUID; 6. census + only-file again.
//
// Cases (label native_object_verification, plus one of: positive_control / expected_red). The RED cases assert the TARGET behaviour
// (UUIDs returned, read-back equal, pages of the dedicated type owned by the object's UUID); today they FAIL, printing the first
// refusal (code + opcode_code) as the reason. They are never skipped, never WILL_FAIL. The positive control passes today.
//   control        create, census, open + login + native receipt + commit, reopen (offline TIP: the order is committed), census, single file
//   e1_table       ordinary persistent table + 2 columns (implicit per-column domains, owner 2026-12-24 #1) + names as data; read back by UUID
//   e2_rows        insert/read int64, boolean, decimal, text, NULL by table UUID
//   large_text     a text value larger than 3 pages: stored out of row (TOAST-like); asserts overflow pages (0x0102) owned by the object
//   user_btree     PK built at create (owner 2026-12-15): asserts B-tree pages 0x0200/0x0202 owned by the USER index UUID (the catalog
//                  B-trees already use those codes, so presence alone proves nothing)
//   sequence       Firebird generator semantics (owner 2026-12-24 #4): NEXTVAL non-transactional (rollback does not undo it), reopen keeps
//                  the value, the generator page type is used (no such type is registered yet: an explicit failure until it is)
// Modes:
//   run <case> <page_size>                      the driver (ctest calls this)
//   create <path> <page_size>                   child: production create
//   serve <path> <case> <phase> [k=v;k=v]       child: open + one phase (write | read)
//   tip <path> <page_size> <order>              child: the offline TIP state of one order (committed?)

#include "catalog_language.hpp"
#include "datatype_catalog_manifest.hpp"
#include "datatype_descriptor.hpp"
#include "engine/sblr/sblr_opcode_registry.hpp"
#include "engine/sblr/sblr_opcode_stream.hpp"
#include "engine/internal_api/catalog/name_list_api.hpp"
#include "engine/internal_api/native_served_database_facts.hpp"
#include "local_password_verifier.hpp"
#include "scratchbird/engine/engine.h"
#include "server/config.hpp"
#include "server/embedded_process_host.hpp"
#include "server/engine_host.hpp"
#include "server/ipc_server.hpp"
#include "server/login_throttle.hpp"
#include "server/sblr_dispatch_server.hpp"
#include "server/server_agent_runtime.hpp"
#include "server_engine_bridge/diagnostic_fields.hpp"
#include "server_engine_bridge/statement_context.hpp"
#include "session_registry.hpp"
#include "transaction_state_page.hpp"
#include "uuid.hpp"
#include "../support/native_database_create_fixture.hpp"
#include "../support/native_offline_file_reader.hpp"
#include "../support/owned_temp_directory.hpp"

#include <sys/wait.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace p = scratchbird::core::platform;
namespace dt = scratchbird::core::datatypes;
namespace srv = scratchbird::server;
namespace sbps = scratchbird::server::sbps;
namespace api = scratchbird::engine::internal_api;
namespace bridge = scratchbird::server_engine_bridge;
namespace sb = scratchbird::engine::sblr;
namespace off = scratchbird::tests::offline;
namespace pgs = scratchbird::storage::page;
namespace fs = std::filesystem;

constexpr std::string_view kPassword = "E0-Native-Object-Verification-Pw-4c19a7";
constexpr std::string_view kOwnerName = "fixture_owner";  // NativeFixtureCreateRequest's default bootstrap principal name

// ---- small helpers ----------------------------------------------------------------------------------------------------------------
std::string Hex(const std::uint8_t* b, std::size_t n) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (std::size_t i = 0; i < n; ++i) { out.push_back(digits[b[i] >> 4]); out.push_back(digits[b[i] & 15]); }
  return out;
}
std::string Hex(const p::Uuid& id) { return Hex(id.bytes.data(), 16); }
std::string Hex(const std::array<std::uint8_t, 16>& id) { return Hex(id.data(), 16); }
std::optional<p::Uuid> FromHex(const std::string& hex) {
  if (hex.size() != 32) return std::nullopt;
  p::Uuid id;
  for (std::size_t i = 0; i < 16; ++i) id.bytes[i] = static_cast<p::byte>(std::stoul(hex.substr(2 * i, 2), nullptr, 16));
  return id;
}
std::map<std::string, std::string> ParseKv(const std::string& text) {
  std::map<std::string, std::string> out;
  std::stringstream in(text);
  std::string item;
  while (std::getline(in, item, ';'))
    if (const auto eq = item.find('='); eq != std::string::npos) out[item.substr(0, eq)] = item.substr(eq + 1);
  return out;
}
// Reported lines (the driver reads them from the child's output).
void Line(const std::string& text) { std::printf("%s\n", text.c_str()); std::fflush(stdout); }
// A phase failure: the step that failed and its reason, then the process ends with exit 1 (no static teardown: the served loop may be
// running; the driver owns the directory).
[[noreturn]] void Fail(const std::string& step, const std::string& reason) {
  Line("CASE_FAIL step=" + step + " " + reason);
  std::fflush(stderr);
  std::_Exit(1);
}
void Require(bool ok, const std::string& step, const std::string& reason) { if (!ok) Fail(step, reason); }

// ---- datatypes: ONE lookup point (owner 2026-12-24 #3) -------------------------------------------------------------------------------
// The harness addresses datatypes by UUID only. TODAY the UUID comes from the core datatype catalog manifest: 34 types carry registered
// identities, 51 carry identities DERIVED from their stable names (StableDatatypeDescriptorUuid), which the owner has ruled are to be
// REPLACED by permanent fixed UUIDs for all 85 types (E1). When that lands, this function is the only line that changes; no test below
// hard-codes a datatype UUID.
p::Uuid TypeUuidFor(dt::CanonicalTypeId type) {
  static const auto manifest = dt::LoadCurrentCoreDatatypeCatalogManifest();
  Require(manifest.ok(), "type_lookup", "reason=core_datatype_manifest_unavailable");
  const auto row = dt::LookupDatatypeCatalogRow(manifest.manifest, type);
  Require(row.ok() && !row.manifest.descriptor_rows.empty(), "type_lookup", std::string("reason=no_catalog_row type=") + dt::CanonicalTypeName(type));
  return row.manifest.descriptor_rows.front().descriptor_uuid.value;
}

// The value matrix (owner 2026-12-24 #5: all 85 datatypes x 6 page sizes x value cases). E0 carries only the representative E2 set;
// E3 fills ValueMatrix() family by family. A value is its canonical bytes (nullopt = NULL).
struct ValueCase {
  dt::CanonicalTypeId type;
  std::string label;                               // null | min | max | typical | spanning
  std::optional<std::vector<std::uint8_t>> bytes;  // canonical value bytes; nullopt is NULL
};
std::vector<std::uint8_t> Le64(std::int64_t v) {
  std::vector<std::uint8_t> out(8);
  for (int i = 0; i < 8; ++i) out[i] = static_cast<std::uint8_t>(static_cast<std::uint64_t>(v) >> (8 * i));
  return out;
}
std::vector<ValueCase> RepresentativeValues() {
  return {{dt::CanonicalTypeId::int64, "max", Le64(INT64_MAX)},
          {dt::CanonicalTypeId::boolean, "typical", std::vector<std::uint8_t>{1}},
          {dt::CanonicalTypeId::decimal, "typical", std::vector<std::uint8_t>{'1', '2', '.', '5'}},  // ASSUMED carrier; E2 defines the binary form
          {dt::CanonicalTypeId::character, "typical", std::vector<std::uint8_t>{'a', 'b', 'c'}},
          {dt::CanonicalTypeId::int64, "null", std::nullopt}};
}

// ---- the open (the SBsrv startup steps, as embedded SBsql runs them: SB_EMBEDDED_RUNS_SERVER_STARTUP) -----------------------------------
struct Host {
  srv::ServerBootstrapConfig config;
  srv::HostedEngineResult started;
  srv::ServerAgentRuntime agents;
  srv::ServerSessionRegistry registry;
  std::shared_ptr<const api::NativeServedDatabaseFacts> facts;
  bool host_held = false, agents_started = false;
  std::string path;
};
void Open(Host& h, const std::string& path) {
  h.path = path;
  const auto acquired = srv::AcquireEmbeddedProcessHost(srv::ServerBootstrapConfig{});
  Require(acquired.ok && acquired.crypto != nullptr, "open", "reason=process_host code=" + (acquired.diagnostics.empty() ? std::string("?") : acquired.diagnostics.front().code));
  h.host_held = true;
  h.config.database_default_path = path;
  h.config.database_auto_create = false;
  h.config.database_ownership_owner_kind = "embedded";
  h.config.embedded_direct_mode = true;
  h.config.database_open_mode = "normal";
  h.config.sbps_enabled = false;
  h.config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  h.config.database_resource_seed_pack_root = scratchbird::tests::DefaultNativeFixtureResourcePackRoot();
  h.started = srv::StartHostedEngine(h.config, nullptr, acquired.crypto);
  Require(h.started.ok(), "open", "reason=hosted_open code=" + (h.started.diagnostics.empty() ? std::string("?") : h.started.diagnostics.front().code));
  std::vector<srv::ServerDiagnostic> diagnostics;
  Require(h.agents.StartCoordinator(h.config, h.started.state, &diagnostics, nullptr), "open",
          "reason=agent_coordinator code=" + (diagnostics.empty() ? std::string("?") : diagnostics.front().code));
  h.agents_started = true;
  h.facts = srv::ServedNativeFactsFor(h.started.state, path);
  Require(h.facts != nullptr, "open", "reason=no_native_served_facts");
  Line("STEP open ok database=" + Hex(h.facts->database_uuid));
}
void Close(Host& h) {
  if (h.agents_started) (void)h.agents.Stop();
  h.agents_started = false;
  h.facts.reset();
  { srv::HostedEngineState closing = std::move(h.started.state); }
  h.started = {};
  if (h.host_held) srv::ReleaseEmbeddedProcessHost();
  h.host_held = false;
}

// ---- the session (the real handoff) -------------------------------------------------------------------------------------------------
void PutU16(std::vector<std::uint8_t>* out, std::uint16_t v) { out->push_back(static_cast<std::uint8_t>(v)); out->push_back(static_cast<std::uint8_t>(v >> 8)); }
void PutU64(std::vector<std::uint8_t>* out, std::uint64_t v) { for (int i = 0; i < 8; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
void PutBytes(std::vector<std::uint8_t>* out, const std::uint8_t* b, std::size_t n) { out->insert(out->end(), b, b + n); }
void PutString(std::vector<std::uint8_t>* out, std::string_view s) { PutU16(out, static_cast<std::uint16_t>(s.size())); out->insert(out->end(), s.begin(), s.end()); }

struct Session {
  std::array<std::uint8_t, 16> connection{}, session_uuid{};
  std::uint64_t order = 0;
  p::Uuid transaction;
};
srv::ServerSessionRecord& RecordOf(Host& h, const Session& s) {
  const auto found = h.registry.sessions_by_uuid.find(p::Uuid{s.session_uuid});
  Require(found != h.registry.sessions_by_uuid.end(), "session", "reason=session_not_in_registry");
  return found->second;
}
Session Login(Host& h) {
  Session s;
  s.connection = sbps::MakeUuidV7Bytes();
  sbps::Frame frame;
  frame.header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kAuthHandoff);
  frame.header.request_uuid = sbps::MakeUuidV7Bytes();
  frame.header.connection_uuid = s.connection;
  frame.header.payload_schema_id = 3001;
  PutBytes(&frame.payload, s.connection.data(), 16);
  for (int i = 0; i < 4; ++i) frame.payload.push_back(i == 0 ? 1 : 0);
  PutString(&frame.payload, "local_password");
  PutString(&frame.payload, kOwnerName);
  PutString(&frame.payload, "default");
  PutString(&frame.payload, "en");
  PutString(&frame.payload, kPassword);
  PutString(&frame.payload, "native_object_verification");
  PutString(&frame.payload, "");
  srv::NativeLoginThrottle().Clear();
  const auto result = srv::HandleAuthHandoff(&h.registry, h.started.state, frame);
  Require(result.accepted && result.native_approval.present, "login",
          "reason=handoff_refused code=" + (result.diagnostics.empty() ? std::string("?") : result.diagnostics.front().code));
  s.session_uuid = result.native_approval.session_uuid;
  s.order = result.native_approval.transaction_order;
  s.transaction = result.native_approval.transaction_uuid;
  const auto& record = RecordOf(h, s);
  Require(record.native_session_approved && record.native_served_facts != nullptr && record.served_route_owner != nullptr, "login",
          "reason=session_not_native");
  Line("STEP login ok session=" + Hex(s.session_uuid) + " order=" + std::to_string(s.order));
  return s;
}
void Disconnect(Host& h, const Session& s) {
  sbps::Frame frame;
  frame.header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kDisconnectNotice);
  frame.header.request_uuid = sbps::MakeUuidV7Bytes();
  frame.header.connection_uuid = s.connection;
  frame.header.session_uuid = s.session_uuid;
  frame.payload.assign(s.session_uuid.begin(), s.session_uuid.end());
  PutString(&frame.payload, "parser_disconnect_notice");
  (void)srv::HandleDisconnectNotice(&h.registry, frame);
}

// ---- statement contexts: ONLY from the server's own acquire handler ------------------------------------------------------------------
struct Receipt {
  bridge::StatementContextReceiptHandle handle{};
  bridge::StatementContextReceiptView view{};
};
Receipt AcquireReceipt(Host& h, const Session& s, const std::string& step) {
  sbps::Frame frame;
  frame.header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kAcquireStatementContextRequest);
  frame.header.request_uuid = sbps::MakeUuidV7Bytes();
  frame.header.connection_uuid = s.connection;
  frame.header.session_uuid = s.session_uuid;
  frame.header.payload_schema_id = sbps::kSchemaAcquireStatementContextRequestV1;
  PutU16(&frame.payload, 1);
  PutBytes(&frame.payload, s.session_uuid.data(), 16);
  PutU64(&frame.payload, s.order);
  PutBytes(&frame.payload, s.transaction.bytes.data(), 16);
  const auto result = srv::HandleAcquireStatementContext(&h.registry, h.started.state, frame);
  Require(result.accepted, step, "reason=acquire_refused code=" + (result.diagnostics.empty() ? std::string("?") : result.diagnostics.front().code));
  Receipt out;
  {
    std::lock_guard<std::mutex> guard(*h.registry.statement_context_mutex);
    const srv::ServerStatementContextRecord* newest = nullptr;
    for (const auto& [uuid, record] : h.registry.statement_contexts_by_statement_uuid)
      if (record.session_uuid == s.session_uuid && !record.released && record.owning_local_transaction_id == s.order &&
          (newest == nullptr || std::memcmp(uuid.bytes.data(), newest->statement_uuid.bytes.data(), 16) > 0))
        newest = &record;
    Require(newest != nullptr && newest->receipt, step, "reason=server_stored_no_receipt");
    out.handle = newest->receipt;
    out.view = newest->view;
  }
  // The side-file trap guard: the engine context this receipt carries must be a NATIVE one.
  api::EngineRequestContext copy;
  sb_engine_result_t ignored = nullptr;
  Require(bridge::CopyStatementContextEngineContextV1(out.handle, &copy, &ignored) == SB_ENGINE_STATUS_OK, step, "reason=receipt_context_copy_failed");
  if (ignored) (void)sb_engine_result_release(ignored);
  Require(copy.native_served_facts != nullptr, step, "reason=receipt_context_not_native (would fall through to legacy side files)");
  return out;
}

// ---- SBLR: hand-framed packages (package begin, members, package end) ------------------------------------------------------------
// OPERAND SHAPES ARE PLACEHOLDERS (E0): no native operand format exists yet for these DDL/DML members (the dispatch gate refuses them
// before any decode). E1/E2 define the binary operand format (create-table call shape, owner 2026-12-15); these builders are then
// rewritten to it. What is fixed already: every object reference is a uuid_ref; names appear only as CREATE data.
struct Member {
  std::string operation_id;  // registry operation, e.g. engine.op.ddl_create_table
  std::vector<sb::SblrOperand> operands;
};
sb::SblrOperand UuidOperand(std::uint32_t ordinal, const std::string& slot, const p::Uuid& id) {
  sb::SblrOperand o;
  o.ordinal = ordinal;
  o.type = "uuid";
  o.name = slot;
  o.value_kind = sb::SblrValueKind::uuid_ref;
  o.value_body.assign(id.bytes.begin(), id.bytes.end());
  return o;
}
// Canonical typed SBOP data (the engine's ValidateValueBody): literal_typed = type UUID (16) + u64 byte count + the bytes; a scalar is at
// most kSblrOperationMaximumScalarBytes (64 KiB). A longer value travels as a LIST of literal_typed chunks of the same type
// (u32 count, then per item u16 kind + u16 flags 0 + u64 size + body): an E0 PLACEHOLDER carrier for large values (E6 decides the real
// one: a chunk list, a large-value stream or a locator). Found 2026-12-24: one SBLR scalar cannot carry a value larger than 64 KiB, so a
// TOAST-sized value at 32 KiB pages and above needs such a carrier.
void Put64(std::vector<std::uint8_t>* out, std::uint64_t v) { for (int i = 0; i < 8; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
std::vector<std::uint8_t> TypedBody(dt::CanonicalTypeId type, const std::vector<std::uint8_t>& bytes) {
  const auto id = TypeUuidFor(type);
  std::vector<std::uint8_t> body(id.bytes.begin(), id.bytes.end());
  Put64(&body, bytes.size());
  body.insert(body.end(), bytes.begin(), bytes.end());
  return body;
}
sb::SblrOperand DataOperand(std::uint32_t ordinal, const std::string& slot, dt::CanonicalTypeId type, const std::optional<std::vector<std::uint8_t>>& bytes) {
  sb::SblrOperand o;
  o.ordinal = ordinal;
  o.type = "data";
  o.name = slot;
  if (!bytes) { o.value_kind = sb::SblrValueKind::null_value; return o; }
  if (bytes->size() <= sb::kSblrOperationMaximumScalarBytes) {
    o.value_kind = sb::SblrValueKind::literal_typed;
    o.value_body = TypedBody(type, *bytes);
    return o;
  }
  o.value_kind = sb::SblrValueKind::list;
  const std::size_t chunk = sb::kSblrOperationMaximumScalarBytes;
  const std::uint32_t count = static_cast<std::uint32_t>((bytes->size() + chunk - 1) / chunk);
  for (int i = 0; i < 4; ++i) o.value_body.push_back(static_cast<std::uint8_t>(count >> (8 * i)));
  for (std::uint32_t k = 0; k < count; ++k) {
    const auto from = bytes->begin() + static_cast<std::ptrdiff_t>(k * chunk);
    const auto to = bytes->begin() + static_cast<std::ptrdiff_t>(std::min(bytes->size(), (k + 1) * chunk));
    const auto item = TypedBody(type, std::vector<std::uint8_t>(from, to));
    o.value_body.push_back(static_cast<std::uint8_t>(sb::SblrValueKind::literal_typed));
    o.value_body.push_back(0);
    o.value_body.push_back(0);
    o.value_body.push_back(0);
    Put64(&o.value_body, item.size());
    o.value_body.insert(o.value_body.end(), item.begin(), item.end());
  }
  return o;
}
// A name as CREATE data: a character literal; its language travels as a uuid_ref in the operand before it (NamePair).
void NamePair(std::vector<sb::SblrOperand>* out, std::uint32_t* ordinal, const std::string& slot, const std::string& name) {
  out->push_back(UuidOperand((*ordinal)++, slot + "_language", scratchbird::core::catalog::kCatalogLanguage_en));
  out->push_back(DataOperand((*ordinal)++, slot, dt::CanonicalTypeId::character, std::vector<std::uint8_t>(name.begin(), name.end())));
}
// A probe (information only, see ProbeGate) whose placeholder operands the engine's envelope validation rejects is reported, not fatal.
bool g_probing = false;
struct ProbeBuildRefused { std::string reason; };
std::vector<std::uint8_t> Package(const std::vector<Member>& members, const Receipt& r) {
  const auto parser = p::Uuid{sbps::MakeUuidV7Bytes()};
  sb::SblrOpcodeStream stream;
  stream.package_descriptor_uuid = r.view.bound_ast_uuid;
  stream.registry_snapshot_uuid = r.view.catalog_epoch_uuid;
  const auto frame = [&](bool begin) {
    auto op = sb::MakeSblrEnvelope(begin ? "engine.op.package_begin" : "engine.op.package_end", begin ? "SBLR_PACKAGE_BEGIN" : "SBLR_PACKAGE_END", "e0.package");
    op.opcode_code = begin ? 1 : 2;
    op.result_shape = "void";
    op.diagnostic_shape = "diagnostic_vector";
    op.parser_package_uuid = parser;
    op.registry_snapshot_uuid = r.view.catalog_epoch_uuid;
    op.parser_resolved_names_to_uuids = true;
    sb::SblrOperand operand;
    operand.ordinal = 1;
    operand.type = begin ? "package.header" : "package.footer";
    operand.name = "package_descriptor";
    operand.value_kind = sb::SblrValueKind::descriptor_ref;
    operand.value_body.assign(r.view.bound_ast_uuid.bytes.begin(), r.view.bound_ast_uuid.bytes.end());
    op.operands.push_back(std::move(operand));
    return op;
  };
  stream.operations.push_back(frame(true));
  for (const auto& m : members) {
    const auto* entry = sb::LookupSblrOperation(m.operation_id);
    Require(entry != nullptr, "sblr_build", "reason=registry_has_no " + m.operation_id);
    auto op = sb::MakeSblrEnvelope(entry->operation_id, entry->opcode, "e0.member");
    op.opcode_code = entry->code;
    op.result_shape = entry->result_contract;
    op.diagnostic_shape = "diagnostic_vector";
    op.parser_package_uuid = parser;
    op.registry_snapshot_uuid = r.view.catalog_epoch_uuid;
    op.parser_resolved_names_to_uuids = true;
    op.operands = m.operands;
    // The engine's own envelope validation (what EncodeSblrOpcodeStream runs): a placeholder operand it rejects is a HARNESS fault, reported
    // as such, never as an engine refusal.
    const auto valid = sb::ValidateSblrEnvelope(op);
    std::string why;
    for (const auto& d : valid.diagnostics) why += " " + d.code + "(" + d.message + ")";
    if (!valid.ok && g_probing) throw ProbeBuildRefused{"harness_envelope_invalid" + why};
    Require(valid.ok, "sblr_build", "reason=harness_envelope_invalid op=" + m.operation_id + why);
    stream.operations.push_back(std::move(op));
  }
  stream.operations.push_back(frame(false));
  auto bytes = sb::EncodeSblrOpcodeStream(stream);
  Require(!bytes.empty(), "sblr_build", "reason=harness_stream_encode_refused");
  return bytes;
}
struct Outcome {
  bool ok = false;
  sb_engine_status_t status = SB_ENGINE_STATUS_INTERNAL_ERROR;
  std::string code, opcode_code, keys;
  std::vector<std::uint8_t> vector;  // the result message vector bytes (ok)
  std::string Reason() const { return "code=" + (code.empty() ? std::string("none") : code) + " opcode_code=" + (opcode_code.empty() ? "-" : opcode_code) + " status=" + sb_engine_status_name(status); }
};
Outcome Dispatch(Host& h, const Session& s, const std::vector<Member>& members, const std::string& step) {
  auto receipt = AcquireReceipt(h, s, step);
  bridge::StatementContextDispatchRequest dispatch;
  dispatch.receipt = receipt.handle;
  dispatch.canonical_operation_bytes = Package(members, receipt);
  sb_engine_result_t result = nullptr;
  Outcome out;
  out.status = bridge::DispatchStatementContextReceipt(&dispatch, &result);
  out.ok = out.status == SB_ENGINE_STATUS_OK;
  if (result) {
    bridge::EngineDiagnosticSnapshot snapshot;
    if (bridge::CopyEngineDiagnosticSnapshot(result, 0, &snapshot)) {
      out.code = snapshot.code;
      for (const auto& f : snapshot.fields) {
        if (f.key == "opcode_code") out.opcode_code = f.value;
        out.keys += f.key + " ";
      }
    }
    // The result vector decode is E1/E2 work (the native DDL/DML result vectors are not defined yet).
    (void)sb_engine_result_release(result);
  }
  return out;
}

// The native boundary (the server's own COMMIT / ROLLBACK step for a native session).
std::uint64_t Boundary(Host& h, Session& s, bool commit, const std::string& step) {
  auto& record = RecordOf(h, s);
  srv::ServerTransactionState finalized;
  {
    std::lock_guard<std::mutex> guard(*record.transaction_mutex);
    const auto found = record.transactions_by_local_id.find(s.order);
    Require(found != record.transactions_by_local_id.end(), step, "reason=session_has_no_transaction order=" + std::to_string(s.order));
    finalized = found->second;
  }
  const auto out = srv::RunNativeTransactionBoundary(record, finalized, commit, false);
  Require(out.ok, step, "reason=boundary_refused code=" + out.diagnostic_code + " detail=" + out.detail);
  const auto ended = s.order;
  Line("STEP " + step + " ok ended_order=" + std::to_string(ended) + " new_order=" + std::to_string(out.replacement.local_transaction_id));
  // The session is ended right after a boundary (one unit of work per session): the server-side replacement install is the execute path's
  // job, which this E0 harness does not drive (open item: route E1 statements through HandleExecuteSblr so commit is an SBLR packet too).
  s.order = out.replacement.local_transaction_id;
  s.transaction = out.replacement.transaction_uuid;
  return ended;
}

// ---- name resolution (the harness plays the parser: names -> UUIDs BEFORE the engine sees a statement) ------------------------------
std::optional<p::Uuid> ChildNamed(Host& h, const Session& s, const p::Uuid& scope, const std::string& name) {
  std::string continuation;
  for (int page = 0; page < 64; ++page) {
    const auto listed = srv::ListNamesForEmbedded(&h.registry, p::Uuid{s.session_uuid}, scope, scratchbird::core::catalog::kCatalogLanguage_en, continuation, 256);
    if (!listed.ok) return std::nullopt;
    for (const auto& e : listed.entries)
      if (e.name == name) return p::Uuid{e.object_uuid.bytes};
    if (!listed.more) break;
    continuation = listed.next_continuation;
  }
  return std::nullopt;
}
p::Uuid UsersPublicSchema(Host& h, const Session& s) {
  const auto users = ChildNamed(h, s, h.facts->database_uuid, "users");
  Require(users.has_value(), "resolve_schema", "reason=users_schema_not_listed_under_database_root");
  const auto pub = ChildNamed(h, s, *users, "public");
  Require(pub.has_value(), "resolve_schema", "reason=users.public_not_listed");
  return *pub;
}

// ---- object builders (E1 shapes are PLACEHOLDERS, see Member) --------------------------------------------------------------------
// Ordinary persistent table only (owner 2026-12-24 #2). Every column gets its OWN implicit domain (owner 2026-12-24 #1, Firebird RDB$n):
// the column carries NO domain UUID and the engine must create one per column. The table kind is a u16 (catalog-constants-not-text);
// the value is the ordinary persistent table subtype (28b file, 32): ASSUMED until E1 fixes the operand.
struct ColumnSpec { std::string name; dt::CanonicalTypeId type; bool nullable = true; std::uint32_t length = 0; bool primary_key = false; };
Member CreateTable(const p::Uuid& schema, const std::string& name, const std::vector<ColumnSpec>& columns) {
  Member m{"engine.op.ddl_create_table", {}};
  std::uint32_t ordinal = 1;
  m.operands.push_back(UuidOperand(ordinal++, "parent_schema", schema));
  m.operands.push_back(DataOperand(ordinal++, "table_kind", dt::CanonicalTypeId::uint16, std::vector<std::uint8_t>{32, 0}));
  NamePair(&m.operands, &ordinal, "table_name", name);
  for (const auto& c : columns) {
    m.operands.push_back(UuidOperand(ordinal++, "column_type", TypeUuidFor(c.type)));
    std::vector<std::uint8_t> params{static_cast<std::uint8_t>(c.nullable), static_cast<std::uint8_t>(c.primary_key), 1 /*implicit domain*/};
    for (int i = 0; i < 4; ++i) params.push_back(static_cast<std::uint8_t>(c.length >> (8 * i)));
    m.operands.push_back(DataOperand(ordinal++, "column_params", dt::CanonicalTypeId::binary, params));
    NamePair(&m.operands, &ordinal, "column_name", c.name);
  }
  return m;
}
// Row values: one operand per column, in ordinal order, typed by the column's datatype.
Member Insert(const p::Uuid& table, const std::vector<dt::CanonicalTypeId>& types, const std::vector<std::optional<std::vector<std::uint8_t>>>& row) {
  Member m{"engine.op.insert", {UuidOperand(1, "table", table)}};
  std::uint32_t ordinal = 2;
  for (std::size_t i = 0; i < row.size(); ++i) m.operands.push_back(DataOperand(ordinal++, "value", types[i], row[i]));
  return m;
}

// A case's dispatch that must succeed; on refusal it fails the step with the engine's own code, and (optional) probes the case's own
// opcode at the gate so the report shows that opcode's refusal too (information, never an assertion).
std::vector<std::string> g_probes;
void ProbeGate(Host& h, const Session& s, const Member& m) {
  g_probing = true;
  try {
    const auto out = Dispatch(h, s, {m}, "probe");
    g_probes.push_back(m.operation_id + ":" + out.Reason());
  } catch (const ProbeBuildRefused& refused) {
    g_probes.push_back(m.operation_id + ":not_sent(" + refused.reason + ")");
  }
  g_probing = false;
}
std::string ProbeText() {
  std::string out;
  for (const auto& p_ : g_probes) out += " probe=" + p_;
  return out;
}
Outcome MustRun(Host& h, const Session& s, const std::vector<Member>& members, const std::string& step) {
  auto out = Dispatch(h, s, members, step);
  if (!out.ok) Fail(step, out.Reason() + ProbeText());
  Line("STEP " + step + " ok");
  return out;
}

// ---- the phases -----------------------------------------------------------------------------------------------------------------
using Kv = std::map<std::string, std::string>;
int ControlWrite(Host& h, const Kv&) {
  auto s = Login(h);
  (void)AcquireReceipt(h, s, "receipt");
  Line("STEP receipt ok native_context=1");
  const auto committed = Boundary(h, s, true, "commit");
  Disconnect(h, s);
  Line("OBJ committed_order=" + std::to_string(committed));
  return 0;
}
int ControlRead(Host& h, const Kv&) {
  auto s = Login(h);
  (void)AcquireReceipt(h, s, "receipt");
  Line("STEP reopen_receipt ok native_context=1");
  Disconnect(h, s);
  return 0;
}
// ---- result decode: THE E1/E2/E5 SWAP POINTS ---------------------------------------------------------------------------------------
// The native DDL/DML result message vectors are not defined yet. Each decoder below is the one place that changes when they are; every
// assertion AFTER a decode (names by UUID, read-back equality, owned pages, generator semantics) is already coded and runs unchanged.
struct CreatedTable {
  p::Uuid table;
  std::vector<p::Uuid> columns, domains;  // one implicit domain per column with no declared domain (owner 2026-12-24 #1)
  std::optional<p::Uuid> primary_index;   // the PK B-tree built BY the create (owner 2026-12-15 item 3)
};
CreatedTable DecodeCreateTableResult(const Outcome&) {
  Fail("create_table_result", "reason=native_create_table_result_vector_not_defined" + ProbeText());
}
using Row = std::vector<std::optional<std::vector<std::uint8_t>>>;
std::vector<Row> DecodeRowsResult(const Outcome&) { Fail("read_rows_result", "reason=native_read_result_vector_not_defined"); }
p::Uuid DecodeCreateSequenceResult(const Outcome&) {
  Fail("create_sequence_result", "reason=native_create_sequence_result_vector_not_defined" + ProbeText());
}
std::int64_t DecodeNextvalResult(const Outcome&) { Fail("nextval_result", "reason=native_nextval_result_vector_not_defined"); }

std::string HexOf(const p::Uuid& u) { return Hex(u); }
p::Uuid KvUuid(const Kv& kv, const std::string& key, const std::string& step) {
  const auto at = kv.find(key);
  Require(at != kv.end(), step, "reason=missing_obj_field key=" + key);
  const auto id = FromHex(at->second);
  Require(id.has_value(), step, "reason=bad_obj_uuid key=" + key);
  return *id;
}

// Prerequisite shared by the table cases: an ordinary persistent table (the target E1 call), committed in its own session.
CreatedTable CreateTableCommitted(Host& h, const std::vector<ColumnSpec>& columns, const std::vector<Member>& probes) {
  auto s = Login(h);
  const auto schema = UsersPublicSchema(h, s);
  Line("STEP resolve_schema ok users.public=" + Hex(schema));
  for (const auto& m : probes) ProbeGate(h, s, m);
  const auto out = MustRun(h, s, {CreateTable(schema, "e0_table", columns)}, "create_table");
  const auto created = DecodeCreateTableResult(out);
  Require(created.columns.size() == columns.size(), "create_table_result", "reason=column_uuid_count");
  Require(created.domains.size() == columns.size(), "create_table_result", "reason=implicit_domain_count");
  (void)Boundary(h, s, true, "commit_create");
  Disconnect(h, s);
  std::string obj = "OBJ schema=" + Hex(schema) + " table=" + HexOf(created.table);
  if (created.primary_index) obj += " index=" + HexOf(*created.primary_index);
  Line(obj);
  return created;
}
void InsertCommitted(Host& h, const p::Uuid& table, const std::vector<dt::CanonicalTypeId>& types, const Row& row) {
  auto s = Login(h);
  (void)MustRun(h, s, {Insert(table, types, row)}, "insert");
  (void)Boundary(h, s, true, "commit_insert");
  Disconnect(h, s);
}
std::vector<Row> ReadAll(Host& h, const Session& s, const p::Uuid& table) {
  return DecodeRowsResult(MustRun(h, s, {Member{"engine.op.read_stream", {UuidOperand(1, "table", table)}}}, "read_rows"));
}

int E1Write(Host& h, const Kv&) {
  (void)CreateTableCommitted(h, {{"id", dt::CanonicalTypeId::int64, false}, {"name", dt::CanonicalTypeId::character, true, 40}}, {});
  return 0;
}
int E1Read(Host& h, const Kv& kv) {
  auto s = Login(h);
  const auto schema = KvUuid(kv, "schema", "e1_read"), table = KvUuid(kv, "table", "e1_read");
  const auto named = ChildNamed(h, s, schema, "e0_table");
  Require(named && *named == table, "e1_read", "reason=table_name_does_not_resolve_to_the_created_uuid");
  for (const char* column : {"id", "name"}) Require(ChildNamed(h, s, table, column).has_value(), "e1_read", std::string("reason=column_name_missing name=") + column);
  Line("STEP names_by_uuid ok");
  Disconnect(h, s);
  return 0;
}
std::vector<ValueCase> E2Values() { return RepresentativeValues(); }
int E2Write(Host& h, const Kv&) {
  std::vector<ColumnSpec> columns;
  Row row;
  std::vector<dt::CanonicalTypeId> types;
  int n = 0;
  for (const auto& v : E2Values()) {
    columns.push_back({"c" + std::to_string(n++), v.type, true, v.type == dt::CanonicalTypeId::character ? 40u : 0u});
    row.push_back(v.bytes);
    types.push_back(v.type);
  }
  const auto created = CreateTableCommitted(h, columns, {Insert(p::Uuid{sbps::MakeUuidV7Bytes()}, types, row)});
  InsertCommitted(h, created.table, types, row);
  return 0;
}
int E2Read(Host& h, const Kv& kv) {
  auto s = Login(h);
  const auto rows = ReadAll(h, s, KvUuid(kv, "table", "e2_read"));
  Require(rows.size() == 1, "e2_read", "reason=row_count got=" + std::to_string(rows.size()));
  const auto values = E2Values();
  Require(rows[0].size() == values.size(), "e2_read", "reason=column_count");
  for (std::size_t i = 0; i < values.size(); ++i) Require(rows[0][i] == values[i].bytes, "e2_read", "reason=value_differs column=" + std::to_string(i));
  Line("STEP read_back ok");
  Disconnect(h, s);
  return 0;
}
std::vector<std::uint8_t> LargeText(std::uint32_t page_size) {
  const std::size_t bytes = 3 * static_cast<std::size_t>(page_size) + 17;  // larger than three pages: must be stored out of row
  std::vector<std::uint8_t> text(bytes);
  for (std::size_t i = 0; i < bytes; ++i) text[i] = static_cast<std::uint8_t>('a' + i % 26);
  return text;
}
int LargeTextWrite(Host& h, const Kv&) {
  const std::vector<dt::CanonicalTypeId> types{dt::CanonicalTypeId::int64, dt::CanonicalTypeId::character};
  const Row row{Le64(1), LargeText(h.facts->page_size_bytes)};
  const auto created = CreateTableCommitted(h, {{"id", dt::CanonicalTypeId::int64, false, 0, true}, {"body", dt::CanonicalTypeId::character, true, 0}},
                                            {Insert(p::Uuid{sbps::MakeUuidV7Bytes()}, types, row)});
  InsertCommitted(h, created.table, types, row);
  return 0;
}
int LargeTextRead(Host& h, const Kv& kv) {
  auto s = Login(h);
  const auto rows = ReadAll(h, s, KvUuid(kv, "table", "large_text_read"));
  Require(rows.size() == 1 && rows[0].size() == 2 && rows[0][1] == LargeText(h.facts->page_size_bytes), "large_text_read", "reason=large_value_differs");
  Line("STEP read_back ok");
  Disconnect(h, s);
  return 0;
}
int UserBtreeWrite(Host& h, const Kv&) {
  // The PK's B-tree is built BY the create (owner 2026-12-15 item 3), so the target is CREATE TABLE returning the index UUID; the probes show
  // the gate's answer for a by-key read and for the separate CREATE INDEX opcode (whose canonical CIDO operand the harness does not build yet).
  Member by_key{"engine.op.read_by_key", {UuidOperand(1, "index", p::Uuid{sbps::MakeUuidV7Bytes()})}};
  Member index{"engine.op.ddl_create_index", {UuidOperand(1, "table", p::Uuid{sbps::MakeUuidV7Bytes()})}};
  const std::vector<dt::CanonicalTypeId> types{dt::CanonicalTypeId::int64, dt::CanonicalTypeId::int64};
  const auto created = CreateTableCommitted(h, {{"id", dt::CanonicalTypeId::int64, false, 0, true}, {"v", dt::CanonicalTypeId::int64, true}}, {by_key, index});
  Require(created.primary_index.has_value(), "create_table_result", "reason=primary_key_index_uuid_missing");
  for (std::int64_t k = 1; k <= 3; ++k) InsertCommitted(h, created.table, types, Row{Le64(k), Le64(k * 10)});
  return 0;
}
int UserBtreeRead(Host& h, const Kv& kv) {
  auto s = Login(h);
  const auto out = MustRun(h, s, {Member{"engine.op.read_by_key", {UuidOperand(1, "index", KvUuid(kv, "index", "user_btree_read")),
                                                                   DataOperand(2, "key", dt::CanonicalTypeId::int64, Le64(2))}}}, "read_by_key");
  const auto rows = DecodeRowsResult(out);
  Require(rows.size() == 1 && rows[0].size() == 2 && rows[0][1] == Le64(20), "user_btree_read", "reason=by_key_row_differs");
  Line("STEP read_by_key ok");
  Disconnect(h, s);
  return 0;
}
// Firebird generator semantics (owner 2026-12-24 #4): NEXTVAL is NOT undone by rollback, and the value survives a reopen.
std::int64_t Nextval(Host& h, const Session& s, const p::Uuid& sequence, const std::string& step) {
  return DecodeNextvalResult(MustRun(h, s, {Member{"engine.op.sequence_nextval", {UuidOperand(1, "sequence", sequence)}}}, step));
}
int SequenceWrite(Host& h, const Kv&) {
  auto s = Login(h);
  const auto schema = UsersPublicSchema(h, s);
  Member probe{"engine.op.sequence_nextval", {UuidOperand(1, "sequence", p::Uuid{sbps::MakeUuidV7Bytes()})}};
  ProbeGate(h, s, probe);
  Member create{"engine.op.ddl_create_sequence", {UuidOperand(1, "parent_schema", schema)}};
  std::uint32_t ordinal = 2;
  NamePair(&create.operands, &ordinal, "sequence_name", "e0_sequence");
  create.operands.push_back(DataOperand(ordinal++, "start", dt::CanonicalTypeId::int64, Le64(1)));
  create.operands.push_back(DataOperand(ordinal++, "increment", dt::CanonicalTypeId::int64, Le64(1)));
  const auto sequence = DecodeCreateSequenceResult(MustRun(h, s, {create}, "create_sequence"));
  (void)Boundary(h, s, true, "commit_create");
  Disconnect(h, s);
  auto a = Login(h);
  Require(Nextval(h, a, sequence, "nextval_1") == 1, "nextval_1", "reason=first_value_not_1");
  (void)Boundary(h, a, false, "rollback");
  Disconnect(h, a);
  auto b = Login(h);
  Require(Nextval(h, b, sequence, "nextval_2") == 2, "nextval_2", "reason=rollback_undid_nextval (generators are non-transactional)");
  (void)Boundary(h, b, true, "commit");
  Disconnect(h, b);
  Line("OBJ sequence=" + HexOf(sequence));
  return 0;
}
int SequenceRead(Host& h, const Kv& kv) {
  auto s = Login(h);
  Require(Nextval(h, s, KvUuid(kv, "sequence", "sequence_read"), "nextval_3") == 3, "nextval_3", "reason=reopen_lost_generator_value");
  Line("STEP generator_survives_reopen ok");
  Disconnect(h, s);
  return 0;
}

struct Case {
  std::string name;
  bool positive_control = false;
  std::function<int(Host&, const Kv&)> write, read;
};
const std::vector<Case>& Cases() {
  static const std::vector<Case> cases = {
      {"control", true, ControlWrite, ControlRead},
      {"e1_table", false, E1Write, E1Read},
      {"e2_rows", false, E2Write, E2Read},
      {"large_text", false, LargeTextWrite, LargeTextRead},
      {"user_btree", false, UserBtreeWrite, UserBtreeRead},
      {"sequence", false, SequenceWrite, SequenceRead},
  };
  return cases;
}
const Case* FindCase(const std::string& name) {
  for (const auto& c : Cases()) if (c.name == name) return &c;
  return nullptr;
}

int ServeMode(const std::string& path, const std::string& case_name, const std::string& phase, const std::string& kv_text) {
  const auto* c = FindCase(case_name);
  if (!c) { Line("CASE_FAIL step=serve reason=unknown_case"); return 2; }
  const auto kv = ParseKv(kv_text);
  Host h;
  Open(h, path);
  const auto& fn = phase == "write" ? c->write : c->read;
  if (!fn) Fail(phase, "reason=phase_not_built");
  const int rc = fn(h, kv);
  Close(h);
  if (rc == 0) Line("PHASE_OK " + phase);
  return rc;
}

// Child: the offline ground truth of the TIP (test support reader, its own process: it uses OpenSSL, which must not run before the
// embedded process host's crypto owner in a serving process).
int TipMode(const std::string& path, std::uint32_t page_size, std::uint64_t order) {
  const auto view = off::ReadInventory(path, page_size);
  const auto found = view.words.find(order);
  if (found == view.words.end() || found->second.state != pgs::TipStateCode::committed) {
    Line("TIP_FAIL order=" + std::to_string(order) + " not committed");
    return 1;
  }
  Line("TIP_OK order=" + std::to_string(order) + " committed next=" + std::to_string(view.counters.next_transaction));
  return 0;
}

int CreateMode(const std::string& path, std::uint32_t page_size) {
  std::string verifier;
  if (!scratchbird::core::crypto::DeriveLocalPasswordVerifier(kPassword, &verifier)) { Line("CREATE_FAIL verifier"); return 1; }
  scratchbird::tests::NativeFixtureCreateRequest request;
  request.path = path;
  request.page_size = page_size;
  request.database_name = "native_object_verification";
  request.policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  request.bootstrap_credential_fingerprint = verifier;
  const auto made = scratchbird::tests::CreateNativeFixtureDatabase(request);
  if (!made.ok) { Line("CREATE_FAIL " + made.diagnostic_code + " " + made.diagnostic_detail); return 1; }
  Line("CREATED database=" + Hex(made.database_uuid));
  return 0;
}

// ---- the driver ---------------------------------------------------------------------------------------------------------------------
std::string Capture(const std::string& command, int* status) {
  std::string output;
  FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) { *status = -1; return output; }
  char chunk[4096];
  std::size_t got;
  while ((got = std::fread(chunk, 1, sizeof chunk, pipe)) > 0) output.append(chunk, got);
  const int raw = ::pclose(pipe);
  *status = raw == -1 ? -1 : (WIFEXITED(raw) ? WEXITSTATUS(raw) : 128 + WTERMSIG(raw));
  return output;
}
std::string Quote(const std::string& s) { return "'" + s + "'"; }
std::string FieldOf(const std::string& text, const std::string& prefix, const std::string& key) {
  std::stringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind(prefix, 0) != 0) continue;
    const auto at = line.find(key + "=");
    if (at == std::string::npos) continue;
    const auto from = at + key.size() + 1;
    return line.substr(from, line.find(' ', from) - from);
  }
  return {};
}
struct CensusView {
  bool ok = false;
  std::string raw, database;
  std::map<std::uint32_t, std::uint64_t> types;
  std::map<std::pair<std::uint32_t, std::string>, std::uint64_t> owners;
};
CensusView RunCensus(const std::string& db) {
  CensusView v;
  int status = 0;
  v.raw = Capture(Quote(SB_RAW_PAGE_CENSUS_BIN) + " census " + Quote(db), &status);
  v.ok = status == 0 && v.raw.find("CENSUS_OK") != std::string::npos;
  v.database = FieldOf(v.raw, "CENSUS ", "database");
  std::stringstream in(v.raw);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("TYPE ", 0) == 0) v.types[static_cast<std::uint32_t>(std::stoul(line.substr(5, 6), nullptr, 16))] = std::stoull(FieldOf(line, "TYPE", "count"));
    if (line.rfind("OWNER ", 0) == 0)
      v.owners[{static_cast<std::uint32_t>(std::stoul(FieldOf(line, "OWNER", "type"), nullptr, 16)), FieldOf(line, "OWNER", "owner")}] = std::stoull(FieldOf(line, "OWNER", "count"));
  }
  return v;
}
int g_driver_failures = 0;
void Expect(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++g_driver_failures;
}
bool OnlyFile(const fs::path& dir, const std::string& name, std::string* listing) {
  int status = 0;
  *listing = Capture(Quote(SB_RAW_PAGE_CENSUS_BIN) + " only-file " + Quote(dir.string()) + " " + Quote(name), &status);
  return status == 0;
}
std::string TypeSet(const CensusView& v) {
  std::string out;
  char buf[16];
  for (const auto& [t, n] : v.types) { std::snprintf(buf, sizeof buf, "0x%04x", t); out += std::string(buf) + ":" + std::to_string(n) + " "; }
  return out;
}

int RunMode(const std::string& self, const std::string& case_name, std::uint32_t page_size) {
  const auto* c = FindCase(case_name);
  if (!c) { std::printf("unknown case %s\n", case_name.c_str()); return 2; }
  std::printf("native_object_verification case=%s page_size=%u kind=%s\n", case_name.c_str(), page_size, c->positive_control ? "positive_control" : "expected_red");
  scratchbird::tests::OwnedTempDirectory temp;
  const auto dir = temp.path() / "db";
  fs::create_directory(dir);
  const std::string file = "e0.sdb";
  const auto db = (dir / file).string();
  std::string listing;
  int status = 0;
  Expect(fs::is_empty(dir), "before create: the database directory is empty");
  // 1. create (child)
  const auto created = Capture(Quote(self) + " create " + Quote(db) + " " + std::to_string(page_size), &status);
  Expect(status == 0 && created.find("CREATED ") != std::string::npos, "create (production native create, child process): " + created.substr(0, 400));
  if (status != 0) { temp.Cleanup(); return 1; }
  const auto database = FieldOf(created, "CREATED", "database");
  { const bool only = OnlyFile(dir, file, &listing); Expect(only, "after create: only the database file: " + listing); }
  // 2. census (its own process)
  const auto c0 = RunCensus(db);
  Expect(c0.ok && c0.database == database, "census after create: no structural fault, database " + database + ": " + TypeSet(c0) + (c0.ok ? "" : c0.raw.substr(0, 600)));
  // 3. write (child)
  const auto wrote = Capture(Quote(self) + " serve " + Quote(db) + " " + case_name + " write 'page_size=" + std::to_string(page_size) + "'", &status);
  std::printf("%s", wrote.c_str());
  const bool write_ok = status == 0 && wrote.find("PHASE_OK write") != std::string::npos;
  { const bool only = OnlyFile(dir, file, &listing); Expect(only, "after the write phase: only the database file: " + listing); }
  const auto c1 = RunCensus(db);
  Expect(c1.ok && c1.database == database, "census after the write phase: no structural fault: " + TypeSet(c1) + (c1.ok ? "" : c1.raw.substr(0, 600)));
  if (!write_ok) {
    // A RED case stops here: its failing step and reason are the child's CASE_FAIL line.
    const auto at = wrote.find("CASE_FAIL");
    Expect(false, "write phase: " + (at == std::string::npos ? "child exited " + std::to_string(status) : wrote.substr(at, wrote.find('\n', at) - at)));
  } else {
    // 4. reopen + read (child)
    std::string kv = "page_size=" + std::to_string(page_size);
    std::stringstream in(wrote);
    std::string line;
    while (std::getline(in, line))
      if (line.rfind("OBJ ", 0) == 0) {
        std::stringstream fields(line.substr(4));
        std::string field;
        while (fields >> field) kv += ";" + field;  // OBJ lines are space-separated k=v; the serve argument is ';'-separated
      }
    if (case_name == "control") {
      const auto tip = Capture(Quote(self) + " tip " + Quote(db) + " " + std::to_string(page_size) + " " + FieldOf(wrote, "OBJ", "committed_order"), &status);
      Expect(status == 0 && tip.find("TIP_OK") != std::string::npos, "the committed order is committed in the TIP (offline, its own process): " + tip.substr(0, 300));
    }
    const auto read = Capture(Quote(self) + " serve " + Quote(db) + " " + case_name + " read " + Quote(kv), &status);
    std::printf("%s", read.c_str());
    const bool read_ok = status == 0 && read.find("PHASE_OK read") != std::string::npos;
    const auto at = read.find("CASE_FAIL");
    Expect(read_ok, "read phase (reopen in a new process): " + (at == std::string::npos ? std::string("ok") : read.substr(at, read.find('\n', at) - at)));
    { const bool only = OnlyFile(dir, file, &listing); Expect(only, "after the reopen: only the database file: " + listing); }
    const auto c2 = RunCensus(db);
    Expect(c2.ok && c2.database == database, "census after the reopen: no structural fault: " + TypeSet(c2) + (c2.ok ? "" : c2.raw.substr(0, 600)));
    // Dedicated page types, attributed by OWNER (allocation-map records; the catalog already uses the B-tree types, so presence proves nothing).
    const auto owned = [&](std::uint32_t type, const std::string& owner) -> std::uint64_t {
      int st = 0;
      char t[16];
      std::snprintf(t, sizeof t, "0x%04x", type);
      const auto out = Capture(Quote(SB_RAW_PAGE_CENSUS_BIN) + " owned " + Quote(db) + " " + t + " " + owner, &st);
      const auto n = FieldOf(out, "OWNED", "count");
      return st == 0 && !n.empty() ? std::stoull(n) : 0;
    };
    const auto table = FieldOf(wrote, "OBJ", "table"), index = FieldOf(wrote, "OBJ", "index");
    if (case_name == "e2_rows") Expect(owned(0x0100, table) >= 1, "row data pages (0x0100) owned by the table " + table);
    if (case_name == "large_text") {
      Expect(owned(0x0100, table) >= 1, "row data pages (0x0100) owned by the table " + table);
      Expect(owned(0x0102, table) >= 3, "overflow pages (0x0102) owned by the table hold the >3-page value " + table);
    }
    if (case_name == "user_btree") {
      Expect(owned(0x0200, index) == 1, "exactly one B-tree root (0x0200) owned by the USER index " + index);
      Expect(owned(0x0200, index) + owned(0x0201, index) + owned(0x0202, index) >= 1, "B-tree pages owned by the USER index " + index);
    }
    if (case_name == "sequence")
      // No generator page type is registered (page-types.yaml has none): this stays a failure until the owner registers one and E5 writes it.
      Expect(false, "generator page type owned by the sequence " + FieldOf(wrote, "OBJ", "sequence") + ": reason=generator_page_type_unregistered");
    if (case_name == "control") {
      // What a database with no user object holds: the create-time families, and no row, overflow or large-object page.
      for (const std::uint32_t t : {0x0001u, 0x0003u, 0x0005u, 0x0006u, 0x0008u, 0x0009u, 0x000au, 0x000bu, 0x0014u, 0x0200u, 0x0202u, 0x0301u, 0x0303u, 0x0518u})
        Expect(c2.types.count(t) == 1, "after the reopen the census holds page type " + std::to_string(t));
      for (const std::uint32_t t : {0x0100u, 0x0101u, 0x0102u, 0x0104u})
        Expect(c2.types.count(t) == 0, "no user object exists, so no page of type " + std::to_string(t));
    }
  }
  temp.Cleanup();
  std::printf("native_object_verification case=%s page_size=%u result=%s failures=%d\n", case_name.c_str(), page_size, g_driver_failures ? "FAIL" : "PASS", g_driver_failures);
  return g_driver_failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "create" && argc == 4) return CreateMode(argv[2], static_cast<std::uint32_t>(std::stoul(argv[3])));
  if (mode == "serve" && (argc == 5 || argc == 6)) return ServeMode(argv[2], argv[3], argv[4], argc == 6 ? argv[5] : "");
  if (mode == "tip" && argc == 5) return TipMode(argv[2], static_cast<std::uint32_t>(std::stoul(argv[3])), std::stoull(argv[4]));
  if (mode == "run" && argc == 4) return RunMode(fs::read_symlink("/proc/self/exe").string(), argv[2], static_cast<std::uint32_t>(std::stoul(argv[3])));
  std::fprintf(stderr, "usage: run <case> <page_size> | create <path> <page_size> | serve <path> <case> <write|read> [k=v;...]\n");
  return 2;
}
