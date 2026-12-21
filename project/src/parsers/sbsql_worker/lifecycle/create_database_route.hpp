// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_CREATE_TWO_PATHS (owner 2026-12-20). The SBsql worker's side of the two create paths:
//   P1  the FIRST database on a system: the embedded SBsql client, with NO database open, creates it in its own process
//       (EmbeddedEngineClient::CreateDatabaseStandalone -> the server library's standalone create -> the engine);
//   P2  a database exists and its SBsrv is running: the worker, connected over SBPS, asks that SBsrv to create a NEW standalone
//       file (SbpsClient::PlanCreateNamesDetached / CreateDatabaseDetached, messages 746-749); the SBsrv writes and closes it and
//       never opens it.
// Both run the SAME sequence (RunPlannedCreate): 1. the engine's planned names (data; no file); 2. the SBsql rule over them
// (CheckPlannedCreateNames: a caller name that is another planned name under the SBsql rule is refused with its SBSQL.CREATE.*
// code and NOTHING is sent); 3. only then the create. The transports differ; the decision does not.
// Engine-free (the standalone parser worker links this): only std, the parser's name resolution and the core hash library.
#include "common/common.hpp"
#include "create_database_detached_codec.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::parser::sbsql {

// (Moved 2026-12-20 from embedded/embedded_engine_client.hpp, unchanged; that header includes this one.)
// SEARCH_KEY: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19, A = 1, B = 1). The SBsql worker's API call
// that creates a standalone database file through the server it is connected to (in-process: the embedded host). All data:
// the target path, the database name and language, the page size and capacity, the two principal names and the bootstrap
// credential fingerprint. Not a statement and not in any transaction: CREATE DATABASE on the session route stays refused
// (Q125, SB_CREATE_DATABASE_NOT_ON_SESSION_ROUTE).
struct DetachedCreateDatabaseSpec {
  std::string target_path;
  std::string database_name;
  std::array<std::uint8_t, 16> database_language{};
  std::uint32_t page_size_bytes = 16384;
  std::uint64_t total_pages = 0;
  std::string bootstrap_principal_name, bootstrap_credential_fingerprint, internal_service_principal_name;
};
struct DetachedCreateDatabaseOutcome {
  bool ok = false;
  bool sent = false;  // the create was sent to the server (the parser's own check passed)
  std::array<std::uint8_t, 16> database_uuid{};
  std::string path;
  std::string code;   // the refusal's code: the parser's SBSQL.CREATE.* or the engine's DATABASE.*
  MessageVectorSet messages;
};

// One transport step's answer (codes and class tokens only).
struct CreatePlanStep {
  bool ok = false;
  std::vector<ipc::create_detached::PlannedName> names;
  std::string code;  // when !ok
  MessageVectorSet messages;
};
struct CreateWriteStep {
  bool ok = false;
  std::array<std::uint8_t, 16> database_uuid{};
  std::string path;
  std::string code;  // when !ok
  MessageVectorSet messages;
};
using CreatePlanTransport = std::function<CreatePlanStep(const DetachedCreateDatabaseSpec&)>;
using CreateWriteTransport = std::function<CreateWriteStep(const DetachedCreateDatabaseSpec&)>;

// plan -> SBsql rule -> create. `outcome.sent` is true only when the create step was called.
DetachedCreateDatabaseOutcome RunPlannedCreate(const DetachedCreateDatabaseSpec& spec, const CreatePlanTransport& plan,
                                               const CreateWriteTransport& create);

// The wire form of a spec (SB_CREATE_DETACHED_SBPS_WIRE).
ipc::create_detached::Request ToCreateWireRequest(const DetachedCreateDatabaseSpec& spec);

// ---- CREATE DATABASE text ---------------------------------------------------------------------------------------------------
// SEARCH_KEY: SB_CREATE_DATABASE_TEXT (owner 2026-12-20, item 3: CREATE DATABASE text reaches the two paths). The SBsql text the
// worker accepts (Firebird's form is the guide where the specification is silent; every clause beyond the specification's
// create_database grammar is an OWNER DECISION, listed in the round-9 hand-back):
//   CREATE DATABASE '<path>'
//     { USER '<bootstrap principal>' | PASSWORD '<password>' | PAGE_SIZE [=] <n> | LENGTH [=] <n> [PAGE | PAGES]
//       | SERVICE PRINCIPAL '<service principal>' | LANGUAGE '<tag>' } [;]
// Each clause at most once, in any order. Required: the path, USER, PASSWORD, LENGTH (the file's total pages: no default, owner
// Q105 = 1) and SERVICE PRINCIPAL (the native create requires one). PAGE_SIZE defaults to 16384 and LANGUAGE to 'en' (the SBsql
// bootstrap's defaults). The database's name is the file's stem (the SBsql bootstrap's default). The names are taken as written
// (the engine stores them unquoted, as the bootstrap does). The password is turned into the local-password verifier HERE, in the
// parser, and cleared: it never crosses a wire. The specification's own options (IF NOT EXISTS, OWNER, FILESPACE, CHARACTER SET,
// COLLATION, TEMPLATE) and the specification's identifier form (CREATE DATABASE <name> with no path) are refused with their own
// codes, never ignored.
// UPDATE (owner 2026-12-20, round-9 rulings 4): the six clauses above are KEPT (owner approved), and one more:
//   CONFIG '<dbcreate conf file>'   every create setting from a file (src/parsers/shared/create_config/create_database_config.hpp),
//                                   read HERE, by the parser; its password is turned into the verifier and scrubbed like the
//                                   PASSWORD clause's. With a CONFIG clause the path literal may be omitted ([database] path).
// Precedence: a clause, then the CONFIG file, then the default (PAGE_SIZE 16384, LANGUAGE 'en', the name = the file's stem; the
// file's [database] name sets the name, the text having no NAME clause). The file's [packs] keys are refused here
// (SBSQL.CREATE_CONFIG.KEY_NOT_APPLICABLE); conf errors carry their SBSQL.CREATE_CONFIG.* codes.
struct CreateDatabaseText {
  bool ok = false;
  std::string code, detail;  // when !ok: one distinct code per cause, a class token
  DetachedCreateDatabaseSpec spec;
};
// True when `sql` (after leading blanks) begins with the keywords CREATE DATABASE.
bool IsCreateDatabaseText(std::string_view sql);
CreateDatabaseText ParseCreateDatabaseText(std::string_view sql);

}  // namespace scratchbird::parser::sbsql
