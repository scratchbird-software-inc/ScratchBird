// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "api_types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::engine::internal_api {

// SEARCH_KEY: SB_ENGINE_INTERNAL_API_LIFECYCLE_API
// Database creation is an engine-owned lifecycle mutation. The caller supplies
// authenticated management context and policy options; the engine assigns the
// database/filespace identities and owns storage/catalog bootstrap finality.

struct EngineOpenLifecycleRequest : EngineApiRequest {};
struct EngineOpenLifecycleResult : EngineApiResult {};
EngineOpenLifecycleResult EngineOpenLifecycle(const EngineOpenLifecycleRequest& request);

// SEARCH_KEY: SB_ENGINE_CREATE_DATABASE_FORMAT (owner Q92/Q93/Q95 = 1,
// 2026-11-13; plan 31 step S2). The database format is an explicit choice on
// the request. legacy (the default) is the existing create, unchanged until
// workstream C; native writes the single-file database (one file, no side
// files, no lock files) through CreateNativeDatabaseOnOpenDevice. The native
// format takes the database name as DATA and its language as the
// catalog_language constant (16 binary bytes, never a text tag); the engine
// mints every identity and returns them. The SBLR create descriptor v2
// (SB_LIFECYCLE_CREATE_DATABASE_DESCRIPTOR_V2) fills these fields.
enum class EngineDatabaseFormat : std::uint8_t { legacy = 0, native = 1 };
struct EngineCreateLifecycleRequest : EngineApiRequest {
  EngineDatabaseFormat database_format = EngineDatabaseFormat::legacy;
  std::string database_name;      // native: data, written as the name row
  EngineUuid database_language;   // native: a catalog_language constant
  // SEARCH_KEY: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19, A = 1). When a create runs inside a server
  // that serves a database, that database's own file (the server's value, DATA, never an identifier; empty when the caller
  // serves none). The native create refuses a target that is this file, or any native data file this process holds the
  // ownership flock on (the served database's filespaces), with DATABASE.CREATE_TARGET_IS_HOST_FILE, before anything else.
  std::string host_database_path;
  // SEARCH_KEY: SB_CREATE_TARGET_HOST_DECLARED_MEMBER (owner 2026-12-20, round-8 open item 3: the guard consistent with the 12-19
  // invariant). Every filespace member path the serving database's catalog DECLARES (the server's values, DATA: each committed
  // locator resolved lexically - kind 1 against the host file's directory, kind 2 / 3 as written - whether the member is supplied,
  // deferred, unavailable or missing). A target equal to one of them (lexically normalised, or the same canonical file when both
  // exist) is refused DATABASE.CREATE_TARGET_IS_HOST_FILE with the class token
  // create_target_is_a_filespace_member_the_host_catalog_declares, before anything else - INCLUDING when the target does not exist
  // (a missing member's path must not receive a foreign database). Empty when the caller serves none.
  std::vector<std::string> host_declared_member_paths;
};
struct EngineCreateLifecycleResult : EngineApiResult {};
EngineCreateLifecycleResult EngineCreateLifecycle(const EngineCreateLifecycleRequest& request);

// SEARCH_KEY: SB_ENGINE_PLAN_CREATE_NAMES (owner 2026-12-18, Q2 = option 1). "Planned create names": a read-only data
// [2026-12-19 SB_CREATE_RESERVED_ROOT_NAME: besides the written names, ONE reserved entry that is never written ("ROOT", origin 4,
// nil object, the service principal's scope/language/kind).] // call over the SAME native create plan EngineCreateLifecycle runs (the same request, the same checks and refusals, up to
// the point the plan's names are final), opening no file and writing nothing. One entry per name the create would write:
// the object, its scope and language UUIDs, the u16 object kind and the name bytes exactly as given, the quoted datum as
// stored, and which of the caller's names it is. The engine folds and compares nothing; whether a caller's name is the
// same name as another is the parser's rule (parsers/shared/name_resolution CheckPlannedCreateNames), checked before the
// create is sent. The UUIDs are this plan's: a later create issues its own (a parser compares within one answer). The
// same entries are also published as result rows (the message vector): object_uuid, scope_uuid, language_uuid,
// object_kind, name (binary, the bytes), was_quoted, origin.
enum class EnginePlannedCreateNameOrigin : std::uint8_t {
  built_in = 0, database_name = 1, bootstrap_principal_name = 2, service_principal_name = 3,
  // SB_CREATE_RESERVED_ROOT_NAME (owner 2026-12-19, C = 1): "ROOT", reserved for the service principal, never written; nil object.
  reserved_service_principal_name = 4,
};
struct EnginePlannedCreateName {
  EngineUuid object_uuid;
  EngineUuid scope_uuid;
  EngineUuid language_uuid;
  std::uint16_t object_kind = 0;
  std::string name;
  bool was_quoted = false;
  std::uint8_t quote_style = 0;
  std::uint8_t name_class = 1;
  EnginePlannedCreateNameOrigin origin = EnginePlannedCreateNameOrigin::built_in;
};
struct EnginePlanCreateNamesResult : EngineApiResult {
  std::vector<EnginePlannedCreateName> names;
};
EnginePlanCreateNamesResult EnginePlanCreateNames(const EngineCreateLifecycleRequest& request);

struct EngineAttachLifecycleRequest : EngineApiRequest {};
struct EngineAttachLifecycleResult : EngineApiResult {};
EngineAttachLifecycleResult EngineAttachLifecycle(const EngineAttachLifecycleRequest& request);

struct EngineDetachLifecycleRequest : EngineApiRequest {};
struct EngineDetachLifecycleResult : EngineApiResult {};
EngineDetachLifecycleResult EngineDetachLifecycle(const EngineDetachLifecycleRequest& request);

struct EngineShutdownLifecycleRequest : EngineApiRequest {};
struct EngineShutdownLifecycleResult : EngineApiResult {};
EngineShutdownLifecycleResult EngineShutdownLifecycle(const EngineShutdownLifecycleRequest& request);

struct EngineEnterMaintenanceLifecycleRequest : EngineApiRequest {};
struct EngineEnterMaintenanceLifecycleResult : EngineApiResult {};
EngineEnterMaintenanceLifecycleResult EngineEnterMaintenanceLifecycle(const EngineEnterMaintenanceLifecycleRequest& request);

struct EngineExitMaintenanceLifecycleRequest : EngineApiRequest {};
struct EngineExitMaintenanceLifecycleResult : EngineApiResult {};
EngineExitMaintenanceLifecycleResult EngineExitMaintenanceLifecycle(const EngineExitMaintenanceLifecycleRequest& request);

struct EngineEnterRestrictedOpenLifecycleRequest : EngineApiRequest {};
struct EngineEnterRestrictedOpenLifecycleResult : EngineApiResult {};
EngineEnterRestrictedOpenLifecycleResult EngineEnterRestrictedOpenLifecycle(const EngineEnterRestrictedOpenLifecycleRequest& request);

struct EngineExitRestrictedOpenLifecycleRequest : EngineApiRequest {};
struct EngineExitRestrictedOpenLifecycleResult : EngineApiResult {};
EngineExitRestrictedOpenLifecycleResult EngineExitRestrictedOpenLifecycle(const EngineExitRestrictedOpenLifecycleRequest& request);

struct EngineInspectLifecycleRequest : EngineApiRequest {};
struct EngineInspectLifecycleResult : EngineApiResult {};
EngineInspectLifecycleResult EngineInspectLifecycle(const EngineInspectLifecycleRequest& request);

struct EngineVerifyLifecycleRequest : EngineApiRequest {};
struct EngineVerifyLifecycleResult : EngineApiResult {};
EngineVerifyLifecycleResult EngineVerifyLifecycle(const EngineVerifyLifecycleRequest& request);

struct EngineRepairLifecycleRequest : EngineApiRequest {};
struct EngineRepairLifecycleResult : EngineApiResult {};
EngineRepairLifecycleResult EngineRepairLifecycle(const EngineRepairLifecycleRequest& request);

struct EngineForceShutdownLifecycleRequest : EngineApiRequest {};
struct EngineForceShutdownLifecycleResult : EngineApiResult {};
EngineForceShutdownLifecycleResult EngineForceShutdownLifecycle(const EngineForceShutdownLifecycleRequest& request);

struct EngineAcknowledgeShutdownLifecycleRequest : EngineApiRequest {};
struct EngineAcknowledgeShutdownLifecycleResult : EngineApiResult {};
EngineAcknowledgeShutdownLifecycleResult EngineAcknowledgeShutdownLifecycle(
    const EngineAcknowledgeShutdownLifecycleRequest& request);

struct EngineDropLifecycleRequest : EngineApiRequest {};
struct EngineDropLifecycleResult : EngineApiResult {};
EngineDropLifecycleResult EngineDropLifecycle(const EngineDropLifecycleRequest& request);

}  // namespace scratchbird::engine::internal_api
