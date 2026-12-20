// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_IPC_FOUNDATION_ENDPOINT

#pragma once

#include "config.hpp"
#include "diagnostics.hpp"
#include "engine_host.hpp"
#include "lifecycle.hpp"
#include "session_registry.hpp"
#include "sbps.hpp"
#include "listener_orchestrator.hpp"
#include "parser_server_event_ipc.hpp"
#include "server_agent_runtime.hpp"
#include "catalog/name_list_api.hpp"
#include "lifecycle/engine_lifecycle_api.hpp"

#include <functional>
#include <vector>
#include <exception>

namespace scratchbird::server {

struct ServerIpcEndpointResult {
  int exit_code = 0;
  std::vector<ServerDiagnostic> diagnostics;
  bool ok() const { return diagnostics.empty(); }
};

struct ServerIpcClientCohort;

// Caller-owned, stable-address lifetime cohort. The host must retain this owner
// until DrainServerIpcEndpoint reports completion, even after endpoint throws.
// In particular, an embedded library never terminates its host on drain failure.
// Endpoint and Drain calls require exclusive host access; no detached work.
struct ServerIpcEndpointOwner {
  explicit ServerIpcEndpointOwner(const HostedEngineState& state);
  ~ServerIpcEndpointOwner();
  ServerIpcEndpointOwner(const ServerIpcEndpointOwner&) = delete;
  ServerIpcEndpointOwner& operator=(const ServerIpcEndpointOwner&) = delete;
  // Declaration order keeps actual database locks/runtime references alive
  // until all dependent service and native-resource records have been retired.
  HostedEngineState engine_state;
  ServerSessionRegistry sessions;
  ServerListenerOrchestrator listeners;
  ServerAgentRuntime agents;
  std::exception_ptr first_failure;
  bool entered = false;
  bool endpoint_active = false;
  std::unique_ptr<ServerIpcClientCohort> clients;
};

struct ServerIpcDrainResult {
  bool complete = false;
  bool clients_complete = false;
  bool agents_complete = false;
  bool listeners_complete = false;
  bool sessions_complete = false;
  std::vector<ServerDiagnostic> diagnostics;
};

// One cooperative reconciliation pass, not a hard I/O deadline. The standalone
// process supervisor enforces the approved terminal deadline independently.
ServerIpcDrainResult DrainServerIpcEndpoint(ServerIpcEndpointOwner& owner);

struct ParserServerIpcLifecycleCallbacks {
  std::function<void()> on_ready;
  std::function<void()> on_stopping;
};

// Process-lifetime stop state for the parser-server endpoint. The request API
// is safe to call from service-control and worker threads; the endpoint polls
// it and performs its normal listener/session/lifecycle cleanup before return.
void ResetParserServerStopRequest();
void RequestParserServerStop() noexcept;
bool ParserServerStopRequested();

ServerIpcEndpointResult RunParserServerIpcEndpoint(const ServerBootstrapConfig& config,
                                                   const ServerLifecycleArtifacts& artifacts,
                                                   ServerIpcEndpointOwner& owner,
                                                   const ParserServerIpcLifecycleCallbacks& callbacks = {});

std::vector<std::uint8_t> ResolveNamePublicFrameForEmbedded(
    const sbps::Frame& frame,
    const HostedEngineState& engine_state,
    ServerSessionRegistry* session_registry);
// SB_ENGINE_NAME_LIST_API (Part B S4): the engine's ListNames and UuidToName for an in-process caller, with no frame
// and no wire schema (S5 owns the wire). The session is looked up by UUID in the registry; the engine context is its
// native served database's (a session of a database that is not native served is refused by the engine with
// CATALOG.NAMES_LIST_NOT_NATIVE). Returns the engine's result unchanged; a session that is not in the registry is a
// refusal with CATALOG.NAMES_LIST_SESSION_UNKNOWN.
scratchbird::engine::internal_api::EngineListNamesResult ListNamesForEmbedded(
    const ServerSessionRegistry* session_registry,
    const scratchbird::core::platform::Uuid& session_uuid,
    const scratchbird::core::platform::Uuid& scope_uuid,
    const scratchbird::core::platform::Uuid& language_uuid,
    const std::string& continuation,
    std::uint32_t max_entries);
scratchbird::engine::internal_api::EngineUuidToNameResult UuidToNameForEmbedded(
    const ServerSessionRegistry* session_registry,
    const scratchbird::core::platform::Uuid& session_uuid,
    const scratchbird::core::platform::Uuid& object_uuid,
    const scratchbird::core::platform::Uuid& language_uuid);
std::vector<std::uint8_t> RenderUuidPublicFrameForEmbedded(
    const sbps::Frame& frame,
    const ServerSessionRegistry* session_registry);

// SEARCH_KEY: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19, A = 1, B = 1). The detached CREATE route: a
// separate request type, OUTSIDE any transaction, for a client connected to this server. The server writes the new
// standalone database file and closes it, and returns its UUID and path. Nothing else: no handle, no entry in the hosted
// engine state, no open, no agent, no transaction of the served database; the new file is never given to open logic. Only
// a second server or an embedded client may open it, never this server. The session (by UUID, from the registry)
// identifies and authorises the caller; the server's own pack roots are used (the session holds them from its database).
// The engine refuses a target that is the served database's own file or one of its filespaces
// (DATABASE.CREATE_TARGET_IS_HOST_FILE). In-process callers only, like ListNamesForEmbedded: the remote-parser wire for it
// is not built (open item, as S5 is for ListNames).
// UPDATE 2026-12-20 (SB_CREATE_DETACHED_SBPS_WIRE, SB_CREATE_TWO_PATHS): the remote-parser wire IS built - SBPS messages
// 746-749 (wire/parser_server_ipc/create_database_detached_codec.hpp), handled by this server's SBPS dispatch, which calls the
// SAME two functions below for the bound session (no transaction, no engine state but the read-only declared-member read).
// `host_state` (optional; NEW 2026-12-20): the hosting state, read ONLY to list the filespace member paths the served
// database's catalog declares (SB_CREATE_TARGET_HOST_DECLARED_MEMBER: a read-only committed-catalog read through the served
// loop; nothing is registered, opened or changed). A create whose host_state is given and whose catalog cannot be read is
// refused DATABASE.CREATE_TARGET_GUARD_UNAVAILABLE (fail closed). nullptr: the declared-member check is not run (OLD behaviour).
// PlanCreateNamesForEmbedded is the engine's EnginePlanCreateNames over the SAME request: the parser holds the caller's
// names to its own rule (CheckPlannedCreateNames) BEFORE it sends the create. Writes nothing.
struct DetachedCreateDatabaseRequest {
  std::string target_path;    // the new file's path (data)
  std::string database_name;  // data
  scratchbird::core::platform::Uuid database_language;  // a catalog_language constant
  std::uint32_t page_size_bytes = 16384;
  std::uint64_t total_pages = 0;
  std::string bootstrap_principal_name, bootstrap_credential_fingerprint, internal_service_principal_name;
};
struct DetachedCreateDatabaseResult {
  scratchbird::engine::internal_api::EngineCreateLifecycleResult engine;  // the engine's result, unchanged
  std::array<std::uint8_t, 16> database_uuid{};  // when engine.ok
  std::string path;                               // when engine.ok: the file written and closed
};
scratchbird::engine::internal_api::EnginePlanCreateNamesResult PlanCreateNamesForEmbedded(
    const ServerSessionRegistry* session_registry, const scratchbird::core::platform::Uuid& session_uuid,
    const DetachedCreateDatabaseRequest& spec);
DetachedCreateDatabaseResult CreateDatabaseDetachedForEmbedded(
    const ServerSessionRegistry* session_registry, const scratchbird::core::platform::Uuid& session_uuid,
    const DetachedCreateDatabaseRequest& spec, const HostedEngineState* host_state = nullptr);
// The filespace member paths the served database's catalog declares (see host_state above): every committed locator, resolved
// lexically (kind 1 against the host file's directory; kind 2 / 3 as written). False when the served loop or its catalog cannot
// be read. Read-only.
bool HostDeclaredMemberPaths(const HostedEngineState& host_state, const std::string& host_database_path,
                             std::vector<std::string>* paths);

// SEARCH_KEY: SB_CREATE_TWO_PATHS (owner 2026-12-20, path 1: the FIRST database on a system). The STANDALONE create: no server,
// no session, no served database. The calling process (an embedded SBsql client that has no database open) is the security
// context - its operating-system identity and its write permission on the target are the gate (owner 2026-12-20 item 2: no
// engine right check for now). `policy_seed_pack_root` / `resource_seed_pack_root` are the embedding program's configuration
// (as the SBsql bootstrap passes its own). The engine writes and closes the file; nothing here opens or hosts it. The caller
// must have configured the process memory manager. PlanCreateNamesStandalone writes nothing.
struct StandaloneCreateRoots {
  std::string policy_seed_pack_root, resource_seed_pack_root;
};
scratchbird::engine::internal_api::EnginePlanCreateNamesResult PlanCreateNamesStandalone(
    const DetachedCreateDatabaseRequest& spec, const StandaloneCreateRoots& roots);
DetachedCreateDatabaseResult CreateDatabaseStandalone(const DetachedCreateDatabaseRequest& spec, const StandaloneCreateRoots& roots);

// Server-owned teardown for a physical parser channel that closes without a
// trustworthy disconnect frame.  Session and transaction identities are
// selected exclusively from the registry's channel binding.
std::vector<SessionOperationResult> HandleUnexpectedParserChannelClose(
    ServerSessionRegistry* session_registry,
    const std::array<std::uint8_t, 16>& server_channel_uuid);
bool ParserChannelHelloMayBeAdmittedForTest(
    bool hello_already_admitted,
    bool capability_bitmap_unchanged,
    bool hello_identity_unchanged,
    bool connection_authenticated = false);

// The parser event engine context a bound session produces (S4g part 1: it carries session.native_served_facts, or the facts of the served
// database it chose from the engine state when the session names no path). Test seam as well as production helper.
ParserServerEventEngineContext EventEngineContextFromSession(const ServerSessionRecord& session,
                                                             const HostedEngineState& engine_state,
                                                             const sbps::Frame& request);

}  // namespace scratchbird::server
