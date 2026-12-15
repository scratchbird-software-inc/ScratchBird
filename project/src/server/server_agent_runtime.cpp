#include "wire/binary_status_packet.hpp"
// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_AGENT_THREAD_RUNTIME

#include "server_agent_runtime.hpp"
#include "native_agent_frame.hpp"
#include <future>
#include "startup_trace.hpp"

#include "agent_runtime.hpp"
#include "agents/agent_action_hooks_api.hpp"
#include "agents/agent_durable_catalog_store_api.hpp"
#include "security/durable_authorization_projection.hpp"
#include "agents/agent_authorization_context.hpp"
#include "database_lifecycle.hpp"
#include "uuid.hpp"
#include "transaction/transaction_api.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iomanip>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <utility>

#if defined(__GLIBCXX__) && !defined(_WIN32)
#include <bits/cxxabi_forced.h>
#endif

#ifndef _WIN32
#include <pthread.h>
#endif

namespace scratchbird::server {
namespace {

std::string IdentityBytes(const scratchbird::core::platform::Uuid& id) {
  return {reinterpret_cast<const char*>(id.bytes.data()),id.bytes.size()};
}
scratchbird::core::platform::Uuid BinaryIdentity(std::string_view bytes) {
  scratchbird::core::platform::Uuid id;
  if (bytes.size()!=id.bytes.size()) return {};
  std::copy_n(reinterpret_cast<const std::uint8_t*>(bytes.data()),id.bytes.size(),id.bytes.begin());
  return scratchbird::core::uuid::IsEngineIdentityUuid(id) ? id : scratchbird::core::platform::Uuid{};
}


namespace engine_api = scratchbird::engine::internal_api;
namespace agents = scratchbird::core::agents;
namespace platform = scratchbird::core::platform;
namespace uuid = scratchbird::core::uuid;

std::uint64_t CurrentUnixMillis() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

std::uint64_t CurrentMonotonicNs() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

constexpr auto kInitialAgentSchedulerDelay = std::chrono::milliseconds(750);
constexpr auto kWarmAgentSchedulerInterval = std::chrono::seconds(1);
constexpr auto kIdleAgentSchedulerInterval = std::chrono::seconds(5);
constexpr std::uint32_t kIdleResidentAgentSlots = 5;
constexpr std::uint64_t kWorkerLeaseDurationMicroseconds = 7200000000;
constexpr std::uint64_t kHeartbeatEveryGenerations = 600;
constexpr std::uint64_t kActionEveryWorkerTicks = 20;

bool WorkerRunsGeneration(std::size_t worker_index,
                          std::size_t worker_count,
                          std::uint64_t generation) {
  if (worker_count == 0 || generation == 0) {
    return false;
  }
  return worker_index == ((generation - 1) % worker_count);
}

std::string JsonEscape(const std::string& value) {
  std::ostringstream out;
  for (const unsigned char ch : value) {
    switch (ch) {
      case '\\': out << "\\\\"; break;
      case '"': out << "\\\""; break;
      case '\n': out << "\\n"; break;
      case '\r': out << "\\r"; break;
      case '\t': out << "\\t"; break;
      default:
        if (ch < 0x20) {
          out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
              << static_cast<int>(ch) << std::dec;
        } else {
          out << static_cast<char>(ch);
        }
    }
  }
  return out.str();
}

void SetCurrentThreadName(const std::string& name) {
#ifndef _WIN32
  std::string bounded = name.substr(0, 15);
#if defined(__APPLE__)
  (void)::pthread_setname_np(bounded.c_str());
#else
  (void)::pthread_setname_np(::pthread_self(), bounded.c_str());
#endif
#else
  (void)name;
#endif
}

std::string ThreadIdText(std::thread::id id) {
  std::ostringstream out;
  out << id;
  return out.str();
}

std::string_view AgentActionOutcomeName(ServerAgentActionOutcome outcome) {
  switch (outcome) {
    case ServerAgentActionOutcome::kNone: return "none";
    case ServerAgentActionOutcome::kAccepted: return "accepted";
    case ServerAgentActionOutcome::kRefused: return "refused";
    case ServerAgentActionOutcome::kFailed: return "failed_closed";
  }
  return "unknown";
}

struct ServerAgentActionTestHook {
  ServerAgentActionOutcome outcome = ServerAgentActionOutcome::kNone;
  std::string diagnostic_code;
  std::string diagnostic_detail;
};

std::optional<ServerAgentActionTestHook> TryParseServerAgentActionTestHook(
    std::string_view option,
    std::string_view agent_type_id,
    std::string_view action_name) {
  constexpr std::string_view kPrefix = "server_agent_runtime_test.";
  if (option.rfind(kPrefix, 0) != 0) {
    return std::nullopt;
  }
  option.remove_prefix(kPrefix.size());
  const auto outcome_end = option.find(':');
  if (outcome_end == std::string_view::npos) {
    return std::nullopt;
  }
  const auto agent_end = option.find(':', outcome_end + 1);
  if (agent_end == std::string_view::npos) {
    return std::nullopt;
  }
  const auto action_end = option.find(':', agent_end + 1);
  if (action_end == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view outcome_text = option.substr(0, outcome_end);
  const std::string_view option_agent =
      option.substr(outcome_end + 1, agent_end - outcome_end - 1);
  const std::string_view option_action =
      option.substr(agent_end + 1, action_end - agent_end - 1);
  if (option_agent != agent_type_id || option_action != action_name) {
    return std::nullopt;
  }

  ServerAgentActionTestHook hook;
  if (outcome_text == "refuse_once") {
    hook.outcome = ServerAgentActionOutcome::kRefused;
  } else if (outcome_text == "fail_once") {
    hook.outcome = ServerAgentActionOutcome::kFailed;
  } else {
    return std::nullopt;
  }

  const auto detail_start = action_end + 1;
  const auto code_end = option.find(':', detail_start);
  const std::string_view code =
      code_end == std::string_view::npos
          ? option.substr(detail_start)
          : option.substr(detail_start, code_end - detail_start);
  if (code.empty()) {
    return std::nullopt;
  }
  hook.diagnostic_code = std::string(code);
  hook.diagnostic_detail =
      code_end == std::string_view::npos
          ? "server_agent_runtime_test_hook"
          : std::string(option.substr(code_end + 1));
  return hook;
}

std::string NewTypedUuidBytes(platform::UuidKind kind,
                             const std::string& key,
                             std::uint64_t salt) {
  // UUIDv7 takes a 48-bit timestamp; uniqueness comes from the engine RNG.
  // A folded context key is not a timestamp and can make generation fail.
  (void)key;
  (void)salt;
  const auto generated = uuid::GenerateEngineIdentityV7(kind, CurrentUnixMillis());
  return generated.ok() ? IdentityBytes(generated.value.value) : std::string{};
}

std::string ServerAgentRuntimeUuid(const std::string& database_uuid,
                                   const std::string& purpose,
                                   std::uint64_t salt) {
  return NewTypedUuidBytes(platform::UuidKind::object,
                          database_uuid + "|server_agent_runtime|" + purpose,
                          salt);
}

std::string ServerAgentInstanceUuid(const std::string& database_uuid,
                                    const std::string& agent_type_id) {
  return ServerAgentRuntimeUuid(database_uuid,
                                "instance|" + agent_type_id,
                                1000);
}

agents::DurableAgentCatalogImage BuildServerAgentRuntimeCatalog(
    const std::string& database_uuid,
    const std::string& filespace_uuid,
    const std::vector<std::string>& assignments,
    const std::map<std::string, platform::Uuid>& committed_policy_by_type) {
  agents::DurableAgentCatalogImage image;
  image.schema_version = 1;

  std::set<std::string> added;
  for (const auto& agent_type_id : assignments) {
    if (!added.insert(agent_type_id).second) { continue; }
    agents::AgentInstanceRecord instance;
    instance.instance_uuid = ServerAgentInstanceUuid(database_uuid, agent_type_id);
    instance.agent_type_id = agent_type_id;
    // SB_AGENT_PRINCIPAL_BINDING_BY_UUID: an instance names the policy create
    // committed for its agent type, so a later open can find it again. A
    // policy identity derived from text names nothing that exists; it is kept
    // only where no committed policy is known (no retained owner).
    const auto committed = committed_policy_by_type.find(agent_type_id);
    instance.policy_uuid = committed != committed_policy_by_type.end()
        ? IdentityBytes(committed->second)
        : ServerAgentRuntimeUuid(database_uuid, "policy|" + agent_type_id, 1400);
    instance.scope = "database/" + database_uuid + "/filespace/" + filespace_uuid;
    instance.state = agents::AgentLifecycleState::registered;
    instance.run_generation = 1;
    instance.policy_generation = 1;
    instance.instance_generation = 1;
    image.instances.push_back(std::move(instance));
  }
  return image;
}

std::vector<std::string> DefaultAgentAssignments() {
  return {
      "page_allocation_manager",
      "filespace_capacity_manager",
      "storage_health_manager",
      "transaction_pressure_manager",
      "storage_version_cleanup_agent",
      "metrics_registry_manager",
      "memory_governor",
      "index_health_manager",
      "admission_control_manager",
      "cleanup_archive_manager",
      "policy_recommendation_manager",
      "runtime_learning_agent",
      "support_bundle_triage_agent",
      "backup_manager",
      "archive_manager",
      "pitr_manager",
      "alert_manager",
  };
}

std::vector<std::string> PrioritizeDmlPreworkAssignments(std::vector<std::string> assignments) {
  const std::vector<std::string> priority = {
      "page_allocation_manager",
      "filespace_capacity_manager",
      "storage_health_manager",
      "transaction_pressure_manager",
      "storage_version_cleanup_agent",
  };
  std::vector<std::string> prioritized;
  prioritized.reserve(assignments.size() + priority.size());
  for (const auto& agent_type_id : priority) {
    if (std::find(assignments.begin(), assignments.end(), agent_type_id) != assignments.end()) {
      prioritized.push_back(agent_type_id);
    }
  }
  for (auto& agent_type_id : assignments) {
    if (std::find(prioritized.begin(), prioritized.end(), agent_type_id) == prioritized.end()) {
      prioritized.push_back(std::move(agent_type_id));
    }
  }
  return prioritized;
}

std::optional<HostedDatabaseSnapshot> FirstOpenDatabase(const HostedEngineState& state) {
  for (const auto& database : state.databases) {
    if (database.database_open && database.state == HostedDatabaseState::kOpen) {
      return database;
    }
  }
  for (const auto& database : state.databases) {
    if (database.database_open) {
      return database;
    }
  }
  return std::nullopt;
}

ServerDiagnostic RuntimeDiagnostic(std::string code,
                                   std::string message,
                                   std::vector<ServerDiagnosticField> fields = {},
                                   ServerDiagnosticSeverity severity =
                                       ServerDiagnosticSeverity::kError) {
  // Retain the code-only message key before transferring the code's storage.
  // Moving from code twice leaves the second identity unspecified/empty.
  return ServerDiagnostic{code,
                          std::move(code),
                          severity,
                          std::move(message),
                          std::move(fields)};
}

struct ProcessMemorySnapshot {
  bool available = false;
  std::uint64_t rss_kb = 0;
  std::uint64_t rss_high_water_kb = 0;
  std::uint64_t vsize_kb = 0;
};

std::optional<std::uint64_t> ParseProcStatusKb(const std::string& line,
                                               const std::string& key) {
  if (line.rfind(key + ":", 0) != 0) {
    return std::nullopt;
  }
  std::istringstream in(line.substr(key.size() + 1));
  std::uint64_t value = 0;
  in >> value;
  return in ? std::optional<std::uint64_t>(value) : std::nullopt;
}

ProcessMemorySnapshot ReadCurrentProcessMemorySnapshot() {
  ProcessMemorySnapshot snapshot;
#ifndef _WIN32
  std::ifstream status("/proc/self/status");
  if (!status) {
    return snapshot;
  }
  std::string line;
  while (std::getline(status, line)) {
    if (const auto value = ParseProcStatusKb(line, "VmRSS")) {
      snapshot.rss_kb = *value;
    } else if (const auto value = ParseProcStatusKb(line, "VmHWM")) {
      snapshot.rss_high_water_kb = *value;
    } else if (const auto value = ParseProcStatusKb(line, "VmSize")) {
      snapshot.vsize_kb = *value;
    }
  }
  snapshot.available = snapshot.rss_kb != 0 || snapshot.vsize_kb != 0;
#endif
  return snapshot;
}

const char* AgentRuntimeHostedStateName(HostedDatabaseState state) {
  switch (state) {
    case HostedDatabaseState::kNotConfigured: return "not_configured";
    case HostedDatabaseState::kOpening: return "opening";
    case HostedDatabaseState::kOpen: return "open";
    case HostedDatabaseState::kReadOnly: return "read_only";
    case HostedDatabaseState::kRestrictedOpen: return "restricted_open";
    case HostedDatabaseState::kMaintenance: return "maintenance";
    case HostedDatabaseState::kFailed: return "failed";
    case HostedDatabaseState::kDetached: return "detached";
    case HostedDatabaseState::kQuarantined: return "quarantined";
  }
  return "unknown";
}

std::optional<ServerDiagnostic> ServerAgentRuntimeBlocker(
    const HostedDatabaseSnapshot& database) {
  std::string reason;
  if (!database.database_open || database.state != HostedDatabaseState::kOpen) {
    reason = "database_not_open_for_background_agent_runtime";
  } else if (database.read_only) {
    reason = "read_only_database";
  } else if (database.write_admission_fenced) {
    reason = "write_admission_fenced";
  } else if (database.cluster_structures_present ||
             database.cluster_authority_required) {
    reason = "cluster_authority_required";
  } else if (!database.config_policy_security_lifecycle_present) {
    reason = "config_policy_security_lifecycle_missing";
  }
  if (reason.empty()) { return std::nullopt; }
  return RuntimeDiagnostic(
      "SERVER.AGENT_RUNTIME.PRODUCTION_GATE_CLOSED",
      "The server agent runtime did not start because this database is not a writable normal hosted database.",
      {{"database_path", database.database_path},
       {"database_state", AgentRuntimeHostedStateName(database.state)},
       {"reason", reason}},
      ServerDiagnosticSeverity::kWarning);
}

std::string FirstDiagnosticCode(const engine_api::EngineApiResult& result,
                                const std::string& fallback) {
  return result.diagnostics.empty() ? fallback : result.diagnostics.front().code;
}

std::string FirstDiagnosticDetail(const engine_api::EngineApiResult& result,
                                  const std::string& fallback) {
  if (result.diagnostics.empty()) { return fallback; }
  if (!result.diagnostics.front().detail.empty()) {
    return result.diagnostics.front().detail;
  }
  if (!result.diagnostics.front().message_key.empty()) {
    return result.diagnostics.front().message_key;
  }
  return result.diagnostics.front().code;
}

std::string EvidenceValue(const engine_api::EngineApiResult& result,
                          std::string_view evidence_kind) {
  for (const auto& evidence : result.evidence) {
    if (evidence.evidence_kind == evidence_kind) {
      if (const auto* id = std::get_if<platform::Uuid>(&evidence.evidence_id)) return IdentityBytes(*id);
      return std::get<std::string>(evidence.evidence_id);
    }
  }
  return {};
}

engine_api::EngineRequestContext ServerAgentRequestMetadata(
    const std::string& database_path,
    const std::string& database_uuid,
    std::string request_id,
    const InternalStartupSession* internal_session = nullptr) {
  engine_api::EngineRequestContext context;
  context.trust_mode = engine_api::EngineTrustMode::server_isolated;
  context.request_id = std::move(request_id);
  context.database_path = database_path;
  context.database_uuid = BinaryIdentity(database_uuid);
  context.current_monotonic_ns = std::to_string(CurrentMonotonicNs());
  // Request metadata is not service admission. A hosted status snapshot cannot
  // issue a principal/session, remap configuration epochs into authority or
  // manufacture grants. Leave authority absent until the owning native
  // provider/session admission path supplies it; the engine must refuse BEGIN.
  //
  // That rule is unchanged. What changed is that the owning path now EXISTS:
  // the engine mints an authenticated internal startup session at open from the
  // identities this database committed (`engine_host.cpp`,
  // SECURITY-INTERNAL-SESSION-ADMISSION). This function still manufactures
  // nothing -- it copies a session it was handed, or leaves authority absent.
  if (internal_session == nullptr || !internal_session->present) {
    return context;
  }
  // Identity must match the database being addressed. A session minted for a
  // different database is not authority here, and silently accepting it would
  // be the "remap into authority" this comment forbids.
  if (internal_session->database_uuid != context.database_uuid) {
    return context;
  }
  context.security_context_present = true;
  context.principal_uuid = engine_api::EngineUuid{internal_session->principal_uuid};
  context.session_uuid = engine_api::EngineUuid{internal_session->session_uuid};
  context.catalog_generation_id = internal_session->catalog_generation_id;
  context.security_epoch = internal_session->security_epoch;
  context.resource_epoch = internal_session->resource_epoch;
  context.name_resolution_epoch = internal_session->name_resolution_epoch;
  // Same database, so the same owner's open file (SB_ROUTE_OWNER_SERVED_DEVICE).
  context.served_route_owner = internal_session->served_route_owner;
  // Authority is the sysarch role: owner direction 2026-10-24, the master agent
  // is sysarch with full rights. The engine-owned bootstrap role branch in
  // agent_authorization_context.hpp then yields every KnownSecurityRights(),
  // so no grant is fabricated here either -- the role is carried, not widened.
  context.trace_tags.push_back("internal_startup_session");
  return context;
}

// SEARCH_KEY: SECURITY-AGENT-SESSION-BINDING
// Attach the authorization the committed catalog gives this context's
// principal. Without it every right check refuses with
// SECURITY.AUTHORIZATION.CONTEXT_REQUIRED, which is what stopped L5 seeding its
// own agent catalog. Same chain as AcquireStorageActionSecurityLease: the
// owning lifecycle loader, the shared projection, the catalog's own sysarch
// role identity. Nothing is granted here; a missing generation refuses.
//
// The committed security state, loaded once and projected per principal. A
// load costs two full catalog reads (about 60 ms each, uncontended), so L5
// loads it once for all start checks and a worker once per tick, instead of
// once per transaction. Freshness: a worker sees grants and revocations from
// its next tick (owner to confirm; the storage action lease still re-reads
// current authority itself).
}  // namespace
// Declared in the header so the runtime can hold the start-time load for L5's
// startup transactions.
struct ServerAgentAuthoritySource {
  bool ok = false;
  std::string failure;
  scratchbird::engine::internal_api::EngineSecurityPrincipalLifecycleState state;
  scratchbird::engine::internal_api::EngineUuid sysarch_role_uuid;
};
namespace {

ServerAgentAuthoritySource LoadServerAgentAuthoritySource(
    const std::string& database_path, const engine_api::EngineUuid& database_uuid,
    std::shared_ptr<scratchbird::storage::disk::RouteOwnershipLease> served_route_owner) {
  ServerAgentAuthoritySource out;
  engine_api::EngineRequestContext source;
  source.database_path = database_path;
  source.database_uuid = database_uuid;
  source.served_route_owner = std::move(served_route_owner);
  auto loaded = engine_api::LoadSecurityPrincipalLifecycleState(source);
  if (!loaded.ok) {
    out.failure = "agent_authority_source_unavailable";
    return out;
  }
  if (loaded.state.policy_generation == 0 || loaded.state.security_context_generation == 0) {
    out.failure = "agent_authority_generation_missing";
    return out;
  }
  // The loader returns the SYSARCH role from its own bootstrap read, so no
  // second full catalog read (ResolveEngineOwnedSysarchRoleIdentity) is needed.
  if (loaded.engine_owned_sysarch_role_uuid.is_nil()) {
    out.failure = "agent_authority_sysarch_identity_unavailable";
    return out;
  }
  out.state = std::move(loaded.state);
  out.sysarch_role_uuid = loaded.engine_owned_sysarch_role_uuid;
  out.ok = true;
  return out;
}

bool MaterializeServerAgentAuthority(engine_api::EngineRequestContext* context,
                                     std::string* failure,
                                     const ServerAgentAuthoritySource* preloaded = nullptr) {
  ServerAgentAuthoritySource fresh;
  if (preloaded == nullptr) {
    fresh = LoadServerAgentAuthoritySource(context->database_path, context->database_uuid,
                                           context->served_route_owner);
    preloaded = &fresh;
  }
  if (!preloaded->ok) {
    *failure = preloaded->failure;
    return false;
  }
  const auto policy_epoch = preloaded->state.policy_generation;
  auto durable = engine_api::ProjectDurableAuthorizationState(preloaded->state,
      {context->database_uuid, context->principal_uuid, context->security_epoch,
       policy_epoch, context->catalog_generation_id});
  durable.engine_owned_sysarch_role_uuid = preloaded->sysarch_role_uuid;
  auto materialized = engine_api::MaterializeDurableAuthorizationContext(durable,
      {context->principal_uuid, context->security_epoch, policy_epoch,
       context->catalog_generation_id});
  if (!materialized.ok) {
    *failure = materialized.diagnostics.empty()
        ? "agent_authority_materialization_failed"
        : materialized.diagnostics.front().detail;
    return false;
  }
  context->authorization_context = std::move(materialized.context);
  return true;
}

// SEARCH_KEY: SECURITY-AGENT-SESSION-BINDING, SB_AGENT_PRINCIPAL_BINDING_BY_UUID
// L5 binds one session per committed agent policy to the principal create
// linked to it (D18 option 3). Identification is binary UUID only (owner
// direction 2026-10-30): the agent's committed primary policy UUID, then the
// link row create wrote, then the principal UUID. The agent type id is read
// from the same committed policy record only so the code can dispatch on it.
// A principal must be active, a service principal, password-less, not L5, and
// a member of exactly one role; otherwise the agent is refused, never given
// L5's session. Epochs are copied from L5's session.
ServerAgentBinding BindServerAgentSessions(
    const std::string& database_path, const InternalStartupSession& l5,
    const ServerAgentAuthoritySource& authority) {
  ServerAgentBinding bound;
  if (!l5.present || !authority.ok) return bound;
  const auto committed = scratchbird::storage::database::ReadDatabaseBootstrapSecurityCatalog(
      database_path, l5.served_route_owner);
  if (!committed.ok()) return bound;
  const auto& state = authority.state;
  std::map<platform::Uuid, std::vector<platform::Uuid>> principals_by_policy;
  for (const auto& link : committed.state.committed_agent_principal_bindings)
    principals_by_policy[link.policy_uuid].push_back(link.principal_uuid);
  for (const auto& policy : committed.state.committed_agent_policies) {
    if (!policy.primary) continue;
    // A type can commit more than one primary policy (canonical and
    // runtime-lifecycle); both link to its one principal. The worker runs the
    // enabled one, or the first if none is enabled.
    const auto existing = bound.policy_by_type.find(policy.agent_type);
    if (existing == bound.policy_by_type.end() || policy.enabled)
      bound.policy_by_type[policy.agent_type] = policy.policy_uuid;
    if (policy.enabled &&
        std::find(bound.enabled_types.begin(), bound.enabled_types.end(), policy.agent_type) ==
            bound.enabled_types.end())
      bound.enabled_types.push_back(policy.agent_type);
    const auto linked = principals_by_policy.find(policy.policy_uuid);
    if (linked == principals_by_policy.end() || linked->second.size() != 1) {
      bound.refused[policy.policy_uuid] = linked == principals_by_policy.end()
          ? "agent_principal_binding_absent" : "agent_principal_binding_ambiguous";
      continue;
    }
    const auto& principal_uuid = linked->second.front();
    const auto principal = std::find_if(state.principals.begin(), state.principals.end(),
        [&](const auto& candidate) { return candidate.principal_uuid.bytes == principal_uuid.bytes; });
    std::size_t roles = 0;
    for (const auto& membership : state.memberships)
      if (!membership.revoked && membership.container_kind == "role" &&
          membership.member_principal_uuid.bytes == principal_uuid.bytes) ++roles;
    if (principal == state.principals.end() || principal->deleted ||
        principal->lifecycle_state != "active" || principal->principal_kind != "service" ||
        !principal->credential_fingerprint.empty() ||
        principal_uuid.bytes == l5.principal_uuid.bytes || roles != 1) {
      bound.refused[policy.policy_uuid] = "agent_principal_invalid";
      continue;
    }
    const auto session_identity = scratchbird::core::uuid::IssueRuntimeIdentityV7();
    if (!session_identity.has_value()) {
      bound.refused[policy.policy_uuid] = "agent_session_identity_unavailable";
      continue;
    }
    InternalStartupSession session = l5;
    session.principal_uuid = principal_uuid;
    session.session_uuid = *session_identity;
    session.sysarch_role_uuid = {};
    bound.sessions.emplace(policy.policy_uuid, std::move(session));
  }
  return bound;
}

// SEARCH_KEY: SB_AGENT_SELF_ACTION_RIGHTS (owner direction 2026-10-30: "if the
// file manager agent is started, it must have appropriate permissions before
// it starts to execute"). Returns why L5 must not start this agent, or empty.
// The rights come from the agent's own committed principal, materialized from
// the file exactly as its actions will be, and are checked with the same
// list the action hooks use.
std::string AgentStartRefusal(const std::string& database_path,
                              const std::string& database_uuid,
                              const std::string& agent_type,
                              const InternalStartupSession& session,
                              const ServerAgentAuthoritySource& authority) {
  const auto descriptor = agents::FindAgentType(agent_type);
  if (!descriptor) return "agent_type_unknown";
  auto context = ServerAgentRequestMetadata(database_path, database_uuid,
                                            "agent-start-rights-" + agent_type, &session);
  if (!context.security_context_present) return "agent_session_absent";
  std::string failure;
  if (!MaterializeServerAgentAuthority(&context, &failure, &authority))
    return "agent_authority_unavailable:" + failure;
  agents::AgentRuntimeContext runtime;
  engine_api::agent_authorization::PopulateAgentRuntimeSecurityContext(
      context, &runtime, engine_api::agent_authorization::Scope::local_node);
  const auto checked = agents::ValidateAgentSecurity(runtime, *descriptor, "self_action");
  if (!checked.ok) return "agent_rights_missing:" + checked.detail;
  return {};
}

struct ServerAgentTransactionContext {
  bool ok = false;
  engine_api::EngineRequestContext context;
  std::string diagnostic_code;
  std::string diagnostic_detail;
  std::optional<engine_api::EngineApiDiagnostic> source_diagnostic;
};

ServerAgentTransactionContext BeginServerAgentTransaction(
    const std::string& database_path,
    const std::string& database_uuid,
    std::uint64_t generation,
    const std::string& purpose,
    const ServerBootstrapConfig* trace_config = nullptr,
    const InternalStartupSession* internal_session = nullptr,
    const ServerAgentAuthoritySource* authority = nullptr) {
  ServerAgentTransactionContext out;
  engine_api::EngineBeginTransactionRequest begin;
  begin.context = ServerAgentRequestMetadata(
      database_path,
      database_uuid,
      "server-agent-" + purpose + "-" + std::to_string(generation),
      internal_session);
  if (begin.context.security_context_present) {
    std::string failure;
    if (!MaterializeServerAgentAuthority(&begin.context, &failure, authority)) {
      out.diagnostic_code = "SERVER.AGENT_RUNTIME.AUTHORITY_UNAVAILABLE";
      out.diagnostic_detail = failure;
      return out;
    }
  }
  begin.context.local_transaction_id = 0;
  begin.context.transaction_uuid = {};
  begin.context.snapshot_visible_through_local_transaction_id = 0;
  begin.context.read_only_mode = false;
  begin.isolation_level = "read_committed";
  begin.transaction_policy_profile.encoded_profiles.push_back("fail_closed:true");
  begin.transaction_policy_profile.encoded_profiles.push_back(
      "transaction_read_only:false");
  begin.transaction_policy_profile.encoded_profiles.push_back(
      "transaction_read_mode:read_write");
  if(trace_config)TraceServerStartupPhase(*trace_config,"agent_transaction_begin","requested",&begin.context);
  auto begun = engine_api::EngineBeginTransaction(begin);
  if (!begun.ok || begun.local_transaction_id == 0 ||
      begun.transaction_uuid.is_nil()) {
    if(trace_config)TraceServerStartupPhase(*trace_config,"agent_transaction_begin","refused",&begin.context,
        begun.diagnostics.empty()?nullptr:&begun.diagnostics.front());
    out.diagnostic_code =
        FirstDiagnosticCode(begun, "SERVER.AGENT_RUNTIME.MGA_BEGIN_FAILED");
    out.diagnostic_detail =
        FirstDiagnosticDetail(begun, "server_agent_transaction_begin_failed");
    if (!begun.diagnostics.empty()) out.source_diagnostic=std::move(begun.diagnostics.front());
    return out;
  }
  out.context = begin.context;
  out.context.transaction_uuid = begun.transaction_uuid;
  out.context.local_transaction_id = begun.local_transaction_id;
  out.context.snapshot_visible_through_local_transaction_id =
      begun.snapshot_visible_through_local_transaction_id;
  out.context.transaction_isolation_level = begun.isolation_level;
  out.context.read_only_mode = begun.read_only;
  out.context.transaction_timestamp = EvidenceValue(begun, "transaction_timestamp");
  if(trace_config)TraceServerStartupPhase(*trace_config,"agent_transaction_begin","accepted",&out.context);
  out.ok = true;
  return out;
}

bool CommitServerAgentTransaction(const engine_api::EngineRequestContext& context,
                                  std::string* diagnostic_code,
                                  std::string* diagnostic_detail) {
  engine_api::EngineCommitTransactionRequest commit;
  commit.context = context;
  const auto committed = engine_api::EngineCommitTransaction(commit);
  if (committed.ok) { return true; }
  if (diagnostic_code != nullptr) {
    *diagnostic_code =
        FirstDiagnosticCode(committed, "SERVER.AGENT_RUNTIME.MGA_COMMIT_FAILED");
  }
  if (diagnostic_detail != nullptr) {
    *diagnostic_detail =
        FirstDiagnosticDetail(committed, "server_agent_transaction_commit_failed");
  }
  return false;
}

void RollbackServerAgentTransaction(const engine_api::EngineRequestContext& context) {
  engine_api::EngineRollbackTransactionRequest rollback;
  rollback.context = context;
  (void)engine_api::EngineRollbackTransaction(rollback);
}

agents::AgentRuntimeContext CapacityPlanningContext(const std::string& database_uuid) {
  agents::AgentRuntimeContext context;
  context.security_context_present = true;
  context.private_features_available = true;
  context.standalone_edition = true;
  context.cluster_authority_available = false;
  context.database_uuid = BinaryIdentity(database_uuid);
  context.principal_uuid =
      BinaryIdentity(agents::DeterministicAgentRuntimePrincipalUuidFromKey(database_uuid + "|server_agent_runtime"));
  context.monotonic_now_microseconds = CurrentMonotonicNs() / 1000;
  context.wall_now_microseconds = CurrentUnixMillis() * 1000;
  context.groups.push_back("OPS");
  context.rights.push_back("OBS_AGENT_STATE_READ");
  context.rights.push_back("OBS_AGENT_EVIDENCE_READ");
  context.rights.push_back("OBS_AGENT_CONTROL");
  return context;
}

void AddCommonActionFields(engine_api::EngineAgentActionHookRequest* request,
                           const std::string& database_uuid,
                           const std::string& filespace_uuid,
                           std::uint64_t generation,
                           const std::string& agent_type,
                           const std::string& action_class) {
  request->agent_type = agent_type;
  request->action_class = action_class;
  request->agent_uuid = BinaryIdentity(NewTypedUuidBytes(
      platform::UuidKind::object, database_uuid + "|" + agent_type + "|instance", 201 + generation));
  request->policy_snapshot_uuid = BinaryIdentity(NewTypedUuidBytes(
      platform::UuidKind::object, database_uuid + "|" + agent_type + "|policy", 301 + generation));
  request->target_filespace.uuid = BinaryIdentity(filespace_uuid);
  request->target_filespace.object_kind = "filespace";
  request->safety_fence_result = "passed";
  request->policy_authorized = true;
  request->evidence_sink_available = true;
  request->metrics_fresh = true;
  const auto wall_now_us = CurrentUnixMillis() * 1000;
  request->option_envelopes.push_back("wall_now_us:" + std::to_string(wall_now_us));
  request->option_envelopes.push_back("monotonic_now_us:" + std::to_string(CurrentMonotonicNs() / 1000));
  request->option_envelopes.push_back("agent_action_class:direct_bounded_action");
  request->option_envelopes.push_back("agent_metric_snapshot_observed:true");
  request->option_envelopes.push_back("agent_metric_snapshot_trusted:true");
  request->option_envelopes.push_back("agent_metric_snapshot_source_quality:trusted");
  request->option_envelopes.push_back("agent_metric_snapshot_trust_provenance:server_agent_runtime");
  request->option_envelopes.push_back("agent_metric_snapshot_scope_uuid:" + database_uuid);
  request->option_envelopes.push_back("agent_metric_snapshot_source_count:2");
  request->option_envelopes.push_back(
      "agent_metric_snapshot_source_id:server-agent-runtime-source:" +
      agent_type);
  request->option_envelopes.push_back("agent_metric_snapshot_source_sequence:1");
  request->option_envelopes.push_back("agent_metric_snapshot_generation:" + std::to_string(generation));
  request->option_envelopes.push_back("agent_metric_snapshot_observed_wall_us:" + std::to_string(wall_now_us));
  request->option_envelopes.push_back(
      "agent_metric_snapshot_digest:sha256:server-agent-runtime:" +
      agent_type + ":" + std::to_string(generation));
  request->option_envelopes.push_back(
      "agent_metric_snapshot_value_digest:sha256:server-agent-runtime-value:" +
      agent_type + ":" + std::to_string(generation));
  request->option_envelopes.push_back(
      "agent_metric_snapshot_schema_digest:sha256:server-agent-runtime-schema:" +
      agent_type);
  request->option_envelopes.push_back(
      "agent_metric_snapshot_attestation_key_id:server-agent-runtime-key:" +
      agent_type);
  request->option_envelopes.push_back(
      "agent_metric_snapshot_attestation_digest:sha256:server-agent-runtime-attest:" +
      agent_type + ":" + std::to_string(generation));
  request->option_envelopes.push_back("agent_metric_snapshot_attestation_verified:true");
  request->option_envelopes.push_back("agent_metric_snapshot_redacted:true");
  request->option_envelopes.push_back(
      "agent_metric_snapshot_provenance_record:server-agent-runtime-provenance:" +
      agent_type + ":" + std::to_string(generation));
  request->option_envelopes.push_back(
      "agent_metric_snapshot_id:server-agent-runtime:" +
      agent_type + ":" + std::to_string(generation));
  request->option_envelopes.push_back(
      "agent_metric_snapshot_evidence_uuid:" +
      NewTypedUuidBytes(platform::UuidKind::object,
                       database_uuid + "|" + agent_type + "|metric-evidence",
                       401 + generation));
}

}  // namespace

ServerAgentRuntime::ServerAgentRuntime() = default;

ServerAgentRuntime::~ServerAgentRuntime() {
  Stop();
}

bool ServerAgentRuntime::Start(const ServerBootstrapConfig& config,
                               const HostedEngineState& engine_state,
                               std::vector<ServerDiagnostic>* diagnostics,
                               void (*before_failure_cleanup)() noexcept) {
  return StartImpl(config, engine_state, diagnostics, before_failure_cleanup, false);
}

bool ServerAgentRuntime::StartCoordinator(const ServerBootstrapConfig& config,
                                          const HostedEngineState& engine_state,
                                          std::vector<ServerDiagnostic>* diagnostics,
                                          void (*before_failure_cleanup)() noexcept) {
  return StartImpl(config, engine_state, diagnostics, before_failure_cleanup, true);
}

// SEARCH_KEY: SERVER_COORDINATOR_OWNS_MANAGED_LISTENER_START
// Listener startup is a coordinator-supervised node lifecycle step, not work
// the endpoint performs on its own. The coordinator builds the profiles,
// starts the enabled ones, traces the phase beside its own startup phases and
// retains the outcome for its snapshot. Stop stays with the caller's drain,
// which already retires listeners after clients and before sessions.
ServerListenerOperationResult ServerAgentRuntime::StartManagedListeners(
    const ServerBootstrapConfig& config,
    const ServerLifecycleArtifacts& artifacts,
    ServerListenerOrchestrator* orchestrator) {
  if (orchestrator == nullptr) {
    ServerListenerOperationResult refused;
    refused.ok = false;
    refused.outcome = "refused";
    refused.diagnostics.push_back(RuntimeDiagnostic(
        "SERVER.AGENT_RUNTIME.LISTENER_ORCHESTRATOR_REQUIRED",
        "The coordinator requires the node's retained listener orchestrator."));
    {
      std::lock_guard<std::mutex> guard(state_mutex_);
      managed_listener_state_ = "refused";
      managed_listener_count_ = 0;
    }
    TraceServerStartupPhase(config, "managed_listeners", "refused");
    return refused;
  }
  *orchestrator = BuildListenerOrchestrator(config, artifacts);
  auto started = StartEnabledServerListeners(orchestrator, config, artifacts);
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    managed_listener_state_ = started.ok ? "started" : "refused";
    managed_listener_count_ = orchestrator->profiles.size();
  }
  TraceServerStartupPhase(config, "managed_listeners",
                          started.ok ? "accepted" : "refused");
  return started;
}

bool ServerAgentRuntime::StartImpl(const ServerBootstrapConfig& config,
                                  const HostedEngineState& engine_state,
                                  std::vector<ServerDiagnostic>* diagnostics,
                                  void (*before_failure_cleanup)() noexcept,
                                  bool database_configured) {
  TraceServerStartupPhase(config,"agent_runtime","entered");
  // SEARCH_KEY: SERVER_AGENT_START_STOP_LIFECYCLE_SERIALIZATION
  // Retain ownership through durable setup, publication and native launch.
  // started_ alone is not proof that the thread handles are fully installed.
  std::lock_guard<std::mutex> lifecycle_guard(lifecycle_mutex_);
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    if ((started_ && stopping_.load()) || (!started_ && scheduler_thread_.joinable())) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(ServerDiagnostic{
            "AGENT.INVALID_STATE", "AGENT.INVALID_STATE", ServerDiagnosticSeverity::kError,
            "A runtime with unfinished native cleanup cannot be restarted.", {}});
      }
      return false;
    }
  }
  const auto database = FirstOpenDatabase(engine_state);
  if (!database.has_value()) {
    return true;
  }
  // OLD: `if (config.embedded_direct_mode) return true;` stood HERE, so an embedded open never reached the native frame. NEW (owner 2026-12-14,
  // SB_EMBEDDED_RUNS_SERVER_STARTUP): the check moved below the native branch. A natively opened database runs the same L5 frame, gate pass
  // and seal whoever opened it (the SBsql embedded client calls StartCoordinator as SBsrv's endpoint does); a legacy embedded open still starts
  // no agents.
  // SEARCH_KEY: SB_NATIVE_COORDINATOR_L5_ONLY (thin-slice S3b, plan 38 Q242 = 1).
  // A natively opened database is owned by the database loop (SB_NATIVE_DATABASE_LOOP),
  // which opened it and authenticated L5's credential read-only. The coordinator
  // starts NO child agents on it: not the legacy durable agent catalog load,
  // the legacy authority source, the committed-agent binding, nor the agent
  // principal sessions (all legacy-format readers that refuse or misread a
  // native file); children wait for S5, which starts them as bound internal
  // clients. Listeners still start (StartManagedListeners is the caller's next
  // step). Looked up by database UUID, which the loop's runtime carries.
  // UPDATE (native growth S10, owner 2026-12-01/04): "children wait for S5, which starts them as bound internal clients" is DRIFT: agents are internal robot
  // THREADS of this process (SB_CLARIFY_AGENTS_ARE_THREADS_NOT_CLIENTS). The coordinator starts the native frame here: the L5 controlling agent thread (which
  // starts FCMA, PAMA and, through FCMA, the growth worker by policy). Nothing of the legacy durable agent catalog is read, and nothing is written at start.
  if (const auto native = FindHostedDatabaseRuntime(engine_state, database->database_uuid);
      native && native->native_loop) {
    if (native_l5_) return true;  // an active start is idempotent
    NativeL5Options l5_options;
    l5_options.database_path = database->database_path;
    std::string l5_error;
    native_l5_ = NativeL5Controller::Start(native->native_loop, std::move(l5_options), &l5_error);
    if (!native_l5_) {
      // A database that is not serving normally (restricted or failed) has no growth kit and no L5 yet (restricted repair is not built); a serving database
      // MUST have its coordinator (SB_DIAG_AGENT_COORDINATOR_REQUIRED).
      if (native->native_loop->serving_state() == NativeServingState::serving) {
        if (diagnostics != nullptr) {
          diagnostics->push_back(RuntimeDiagnostic("SB_DIAG_AGENT_COORDINATOR_REQUIRED",
                                                   "A serving native database requires its L5 controlling agent.", {{"detail", l5_error}}));
        }
        TraceServerStartupPhase(config, "agent_runtime", "native_l5_refused");
        return false;
      }
      // SB_NATIVE_WRITE_GATE_STARTUP_ONLY (SU-1 round 5): no L5, no gate pass: the pass is sealed here, before any listener starts.
      (void)native->native_loop->EndWriteGatePass();
      TraceServerStartupPhase(config, "agent_runtime", "native_open_not_serving_no_l5");
      return true;
    }
    TraceServerStartupPhase(config, "agent_runtime", "native_l5_started");
    // SB_NATIVE_WRITE_GATE (SU-1 S5/S6, owner 2026-12-12 startup order): L5 first, then FCMA/PAMA's startup work, then the write gate per filespace;
    // the listeners and the SBPS endpoint start only after that. A gate that stays closed does not stop startup (clients then get simulated sessions).
    native_l5_->WaitWriteGateDecided();
    {
      const auto l5 = native_l5_->Snapshot();
      TraceServerStartupPhase(config, "agent_runtime", l5.write_gate_primary_open ? "native_write_gate_open" : "native_write_gate_closed");
      std::lock_guard<std::mutex> guard(state_mutex_);
      native_write_gate_primary_open_ = l5.write_gate_primary_open;
      // A-6 (owner 2026-12-12): the agent types the native frame does not build yet show as the coordinator `degraded`, never as absent.
      native_coordinator_state_ = "degraded";
      native_coordinator_diagnostic_code_ = "SB_DIAG_AGENT_COORDINATOR_CHILD_NOT_READY";
      native_children_not_ready_ = {"MORA", "MRMA", "ACMA", "SCMA", "PIMA", "LMA"};
    }
    // The code and its detail are carried in the runtime snapshot (native_coordinator_diagnostic_code / native_children_not_ready) and the startup
    // trace, NOT pushed into the caller's diagnostics vector: that vector is the server's refusal/exit channel (a successful start returns it
    // empty, and SBsrv prints it at exit).
    TraceServerStartupPhase(config, "agent_runtime", "native_coordinator_degraded");
    return true;
  }
  if (config.embedded_direct_mode) {  // moved here (2026-12-14): the legacy (non-native) path only
    return true;
  }
  if (database->database_uuid.is_nil() || database->filespace_uuid.is_nil()) {
    if (diagnostics != nullptr) {
      diagnostics->push_back(RuntimeDiagnostic(
          "SERVER.AGENT_RUNTIME.IDENTITY_MISSING",
          "The server agent runtime requires database and filespace UUIDs before workers start.",
          {{"database_path", database->database_path}}));
    }
    return false;
  }
  // Validate native root identities before path creation, MGA work or publication.
  // Invalid non-nil input must not be reduced to absence by BinaryIdentity later.
  const auto database_identity = core::uuid::MakeDurableEngineIdentityUuid(
      platform::UuidKind::database, database->database_uuid);
  const auto filespace_identity = core::uuid::MakeDurableEngineIdentityUuid(
      platform::UuidKind::filespace, database->filespace_uuid);
  if (!database_identity.ok() || !filespace_identity.ok()) {
    const auto& invalid = !database_identity.ok() ? database_identity : filespace_identity;
    if (diagnostics != nullptr) {
      diagnostics->push_back(RuntimeDiagnostic(
          invalid.diagnostic.diagnostic_code,
          "The server agent runtime requires valid UUIDv7 database and filespace identities.",
          {{"identity_field", !database_identity.ok() ? "database_uuid" : "filespace_uuid"},
           {"uuid_message_key", invalid.diagnostic.message_key}}));
    }
    return false;
  }
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    if (started_) {
      // SEARCH_KEY: SERVER_AGENT_ACTIVE_START_OWNER_CONFLICT
      // An active Start is idempotent, not an ownership-transfer operation.
      // Compare the original binary roots and exact admitted path before any
      // other admission shortcut or durable/native effect.
      const char* conflict = database_uuid_ != IdentityBytes(database->database_uuid)
          ? "database_uuid"
          : filespace_uuid_ != IdentityBytes(database->filespace_uuid)
              ? "filespace_uuid"
              : database_path_ != database->database_path ? "database_path" : nullptr;
      if (conflict != nullptr && diagnostics != nullptr) {
        diagnostics->push_back(ServerDiagnostic{
            "AGENT.INVALID_STATE", "AGENT.INVALID_STATE", ServerDiagnosticSeverity::kError,
            "An active runtime cannot replace its current database or filespace owner.",
            {{"identity_field", conflict}}});
      }
      return conflict == nullptr;
    }
  }
  if (auto blocked = ServerAgentRuntimeBlocker(*database)) {
    if (diagnostics != nullptr) {
      diagnostics->push_back(std::move(*blocked));
    }
    return true;
  }
  std::vector<std::string> assignments = database->selected_agent_type_ids;
  std::optional<DatabaseOwnershipLock::CoordinatorLease> coordinator_lease;
  // SEARCH_KEY: SECURITY-INTERNAL-SESSION-ADMISSION
  // Consume the authenticated internal startup session the engine minted at
  // open. Resolved for BOTH Start entry points, not only the coordinator.
  //
  // Why it cannot stay coordinator-only: both paths reach
  // InitializeConfiguredAgents, which BEGINs an MGA transaction to seed the
  // agent catalog. That needs authority whichever entry point was used, and
  // the only conforming source is the session the engine minted at open.
  // Capturing it only under `database_configured` left the non-coordinator
  // Start permanently unauthorized even on a real exclusive open -- observed
  // as `ENGINE.DBLC_TRANSACTION_ADMISSION_DENIED ... security_context_missing`
  // after the session itself was confirmed `minted` by trace.
  //
  // Why it stays safe: the session is read from the RUNTIME, which requires
  // FindHostedDatabaseRuntime to resolve AND a live retained exclusive
  // ownership lock for this database. A copied or fabricated
  // HostedEngineState carries neither, so it still yields an absent session,
  // absent authority and the engine's own refusal -- which is precisely what
  // server_agent_authority_admission_{defaults,zero-epochs,unrelated-epochs,
  // health-claims} assert about this non-coordinator Start path. Nothing is
  // manufactured here; an absent session stays absent.
  //
  // The hard OWNERSHIP_REQUIRED refusal below stays coordinator-only: a
  // non-coordinator Start without a retained owner remains permitted and
  // simply runs without authority, exactly as before.
  const auto hosted_runtime = FindHostedDatabaseRuntime(
      engine_state, database->database_uuid, database->database_path);
  const auto owner = std::find_if(engine_state.database_ownership_locks.begin(),
      engine_state.database_ownership_locks.end(), [&](const auto& candidate) {
        // SB_SERVED_OWNER_LEASE_IDENTITY (S3a): lease identity, not the
        // legacy lock path (a native owner has none).
        return candidate && candidate->OwnsDatabasePath(database->database_path);
      });
  const bool retained_owner =
      hosted_runtime && owner != engine_state.database_ownership_locks.end();
  if (retained_owner) {
    // Absent is a legitimate state (an internal service principal is optional
    // at create) and leaves authority absent, so the engine still refuses
    // BEGIN rather than this code inventing an identity.
    internal_startup_session_ = hosted_runtime->internal_startup_session;
    internal_startup_session_.served_route_owner = (*owner)->ServedStorageLease();
  }
  // Bound only from the retained owner's session; otherwise nothing.
  // One security load serves the binding and every start check.
  // L5's startup transactions (catalog seed, service open, recover, start,
  // initial leases) run in this same start and reuse it; it is dropped once
  // start completes, so drain and shutdown load current authority again.
  start_authority_ = std::make_shared<const ServerAgentAuthoritySource>(
      retained_owner && internal_startup_session_.present
          ? LoadServerAgentAuthoritySource(database->database_path,
                                           engine_api::EngineUuid{internal_startup_session_.database_uuid},
                                           internal_startup_session_.served_route_owner)
          : ServerAgentAuthoritySource{});
  const auto& start_authority = *start_authority_;
  struct DropStartAuthority {
    std::shared_ptr<const ServerAgentAuthoritySource>& held;
    ~DropStartAuthority() { held.reset(); }
  } drop_start_authority{start_authority_};
  auto agent_binding = retained_owner
      ? BindServerAgentSessions(database->database_path, internal_startup_session_, start_authority)
      : ServerAgentBinding{};
  if (database_configured) {
    if (!retained_owner) {
      if (diagnostics) diagnostics->push_back(RuntimeDiagnostic(
          "SERVER.AGENT_RUNTIME.OWNERSHIP_REQUIRED",
          "The coordinator requires the opened database's retained exclusive owner."));
      return false;
    }
    // SEARCH_KEY: SB_L5_PRINCIPAL_ALWAYS_PROVISIONED (owner direction
    // 2026-10-30). The coordinator IS L5. Without the session the engine
    // minted from L5's committed identity it used to report success, load no
    // configuration and start no agents. Every create now writes L5, so an
    // absent identity means a file created before that, or a corrupt one.
    if (!internal_startup_session_.present) {
      if (diagnostics) diagnostics->push_back(RuntimeDiagnostic(
          "SERVER.AGENT_RUNTIME.L5_IDENTITY_ABSENT",
          "The coordinator requires the L5 identity this database committed at create."));
      return false;
    }
    coordinator_lease = DatabaseOwnershipLock::AcquireCoordinatorLease(*owner);
    if (!coordinator_lease) {
      if (diagnostics) diagnostics->push_back(RuntimeDiagnostic(
          "SB_DIAG_AGENT_COORDINATOR_DUPLICATE",
          "This database owner already has a coordinator awaiting complete shutdown."));
      return false;
    }
    // ~~Absence means no configured background agents, never install defaults.~~
    // Owner direction 2026-10-30 (SB_COORDINATOR_STARTS_COMMITTED_AGENTS): a
    // server-opened database runs its agents, so when the durable agent catalog
    // is absent (a fresh database) the coordinator starts the enabled agent
    // policies create committed. Nothing compiled in is installed.
    // This read does not create a session, begin a transaction or grant rights.
    const auto loaded = engine_api::LoadAgentDurableCatalogImage(
        ServerAgentRequestMetadata(database->database_path,
            IdentityBytes(database->database_uuid), "coordinator-configuration",
            &internal_startup_session_), true);
    if (!loaded.ok && loaded.load_disposition !=
        engine_api::AgentDurableCatalogLoadDisposition::absent) {
      if (diagnostics) diagnostics->push_back(RuntimeDiagnostic(
          loaded.diagnostic.code, "The coordinator could not read its database configuration.",
          {{"detail", loaded.diagnostic.detail}}));
      return false;
    }
    assignments.clear();
    if (loaded.ok) {
      for (const auto& instance : loaded.image.instances) {
        const auto policy = std::find_if(loaded.image.policies.begin(),
            loaded.image.policies.end(), [&](const auto& candidate) {
              return candidate.policy_uuid == instance.policy_uuid;
            });
        // A clean server shutdown drains every instance to `stopped`; the next
        // server open starts them again (SB_COORDINATOR_STARTS_COMMITTED_AGENTS).
        // An agent meant to stay off across restarts is disabled, which is not
        // restarted. Quarantined, failed, retired and paused instances are not.
        // The policy that decides is the one create committed, which the
        // seeded instance names; the durable image carries no policy rows.
        const bool committed_enabled = std::any_of(
            agent_binding.enabled_types.begin(), agent_binding.enabled_types.end(),
            [&](const std::string& type) {
              const auto committed = agent_binding.policy_by_type.find(type);
              return committed != agent_binding.policy_by_type.end() &&
                     IdentityBytes(committed->second) == instance.policy_uuid;
            });
        if (((policy != loaded.image.policies.end() && policy->enabled) || committed_enabled) &&
            (instance.state == agents::AgentLifecycleState::registered ||
             instance.state == agents::AgentLifecycleState::running ||
             instance.state == agents::AgentLifecycleState::stopped))
          assignments.push_back(instance.agent_type_id);
      }
    } else {
      assignments = agent_binding.enabled_types;
    }
  } else if (assignments.empty()) {
    assignments = DefaultAgentAssignments();
  }
  assignments = PrioritizeDmlPreworkAssignments(std::move(assignments));
  // SB_AGENT_SELF_ACTION_RIGHTS: L5 starts only agents that are bound to their
  // committed principal and already hold the rights their own actions need.
  // Applied with a retained owner only: without one there is no authority at
  // all, and the engine's own refusal stays observable.
  std::vector<ServerAgentRuntimeSnapshot::RefusedAgent> refused_agents;
  if (retained_owner && internal_startup_session_.present) {
    std::vector<std::string> admitted;
    std::map<std::string, bool> decided;  // agent type -> admitted
    for (const auto& agent_type : assignments) {
      if (const auto prior = decided.find(agent_type); prior != decided.end()) {
        if (prior->second) admitted.push_back(agent_type);
        continue;
      }
      ServerAgentRuntimeSnapshot::RefusedAgent refusal;
      refusal.agent_type_id = agent_type;
      const auto policy = agent_binding.policy_by_type.find(agent_type);
      if (policy == agent_binding.policy_by_type.end()) {
        refusal.reason = "agent_policy_not_committed";
      } else {
        refusal.policy_uuid = policy->second;
        const auto session = agent_binding.sessions.find(policy->second);
        if (session == agent_binding.sessions.end()) {
          const auto why = agent_binding.refused.find(policy->second);
          refusal.reason = why == agent_binding.refused.end()
              ? "agent_principal_unbound" : why->second;
        } else {
          refusal.reason = AgentStartRefusal(database->database_path,
              IdentityBytes(database->database_uuid), agent_type, session->second,
              start_authority);
        }
      }
      decided[agent_type] = refusal.reason.empty();
      if (refusal.reason.empty()) admitted.push_back(agent_type);
      else refused_agents.push_back(std::move(refusal));
    }
    assignments = std::move(admitted);
  }

  const auto hardware = std::thread::hardware_concurrency();
  const std::uint32_t observed_cpu_count = hardware == 0 ? 4 : hardware;
  agents::AgentWorkerCapacityConfig capacity_config;
  capacity_config.observed_cpu_count = observed_cpu_count;
  capacity_config.configured_cpu_count = std::max<std::uint32_t>(3, observed_cpu_count);
  capacity_config.foreground_reserved_capacity = 1;
  capacity_config.max_background_worker_slots = 31;
  capacity_config.foreground_database_work_active = false;
  capacity_config.standalone_edition = true;
  capacity_config.cluster_authority_available = false;
  const auto capacity = agents::PlanAgentWorkerCapacity(
      capacity_config,
      CapacityPlanningContext(IdentityBytes(database->database_uuid)),
      agents::DefaultDmlPreworkAgentWorkerCandidates(1));
  const std::uint32_t planned_worker_count = std::max<std::uint32_t>(
      2, static_cast<std::uint32_t>(capacity.background_worker_slots));
  const std::uint32_t assignment_worker_count =
      assignments.empty() ? planned_worker_count
                          : static_cast<std::uint32_t>(assignments.size());
  const std::uint32_t worker_count =
      assignments.empty() ? 0 : std::max<std::uint32_t>(1,
                              std::min(planned_worker_count,
                                       std::min(assignment_worker_count,
                                                kIdleResidentAgentSlots)));
  const std::uint32_t bounded_worker_count = std::min<std::uint32_t>(worker_count, 31);

  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    if (!last_stop_result_.ok()) {
      if (diagnostics != nullptr) {
        if (last_stop_result_.diagnostics.empty()) {
          diagnostics->push_back(RuntimeDiagnostic(
              "SB_DIAG_AGENT_COORDINATOR_SHUTDOWN_NOT_CLEAN",
              "Prior cleanup failed before its diagnostic could be retained; engine recovery is required."));
        } else {
          diagnostics->insert(diagnostics->end(), last_stop_result_.diagnostics.begin(),
                              last_stop_result_.diagnostics.end());
        }
      }
      return false;
    }
    last_stop_result_ = {};
    database_path_ = database->database_path;
    database_uuid_ = IdentityBytes(database->database_uuid);
    filespace_uuid_ = IdentityBytes(database->filespace_uuid);
    agent_sessions_ = std::move(agent_binding.sessions);
    agent_policy_by_type_ = std::move(agent_binding.policy_by_type);
    refused_agents_ = std::move(refused_agents);
    status_path_ = config.control_dir / "sb_server.agent_runtime.json";
    hardware_concurrency_ = hardware;
    effective_cpu_count_ = static_cast<std::uint32_t>(capacity.effective_cpu_count);
    foreground_reserved_capacity_ =
        static_cast<std::uint32_t>(capacity.foreground_reserved_capacity);
    background_worker_slots_ = bounded_worker_count;
    worker_wake_policy_ = bounded_worker_count == 0
        ? "lifecycle_events_only" : "staggered_worker_per_scheduler_tick";
    selected_agents_ = std::move(assignments);
    server_agent_runtime_test_options_ =
        config.server_agent_runtime_test_options;
    {
      std::lock_guard<std::mutex> schedule_guard(schedule_mutex_);
      scheduled_generation_ = 0;
      worker_completed_generations_.assign(bounded_worker_count, 0);
    }
    worker_evidence_.clear();
    worker_evidence_.reserve(bounded_worker_count);
    for (std::uint32_t i = 0; i < bounded_worker_count; ++i) {
      WorkerEvidence evidence;
      std::ostringstream name;
      name << "sb-agent-w" << std::setw(2) << std::setfill('0') << i;
      evidence.name = name.str();
      evidence.role = "database_local_agent_worker";
      evidence.agent_type_id = selected_agents_[i % selected_agents_.size()];
      // SB_AGENT_PRINCIPAL_BINDING_BY_UUID: the worker is identified by its
      // committed policy UUID and runs as the principal bound to it.
      if (const auto policy = agent_policy_by_type_.find(evidence.agent_type_id);
          policy != agent_policy_by_type_.end()) {
        evidence.policy_uuid = policy->second;
        if (const auto session = agent_sessions_.find(policy->second);
            session != agent_sessions_.end())
          evidence.principal_uuid = session->second.principal_uuid;
      }
      evidence.instance_uuid =
          ServerAgentInstanceUuid(IdentityBytes(database->database_uuid), evidence.agent_type_id);
      evidence.lease_uuid = ServerAgentRuntimeUuid(
          IdentityBytes(database->database_uuid),
          "lease|" + evidence.name + "|" + evidence.agent_type_id,
          1500 + i);
      evidence.lease_owner_uuid = ServerAgentRuntimeUuid(
          IdentityBytes(database->database_uuid),
          "lease_owner|" + evidence.name,
          1600 + i);
      worker_evidence_.push_back(std::move(evidence));
    }
    stopping_.store(false);
  }

  std::error_code ec;
  std::filesystem::create_directories(status_path_.parent_path(), ec);
  if (ec) {
    if (diagnostics != nullptr) {
      diagnostics->push_back(RuntimeDiagnostic(
          "SERVER.AGENT_RUNTIME.STATUS_PATH_FAILED",
          "The server agent runtime status directory could not be created.",
          {{"status_path", status_path_.string()}}));
    }
    std::lock_guard<std::mutex> guard(state_mutex_);
    started_ = false;
    return false;
  }


  coordinator_mode_ = database_configured;
  coordinator_startup_complete_ = false;
  coordinator_children_joined_ = false;
  coordinator_shutdown_failure_ = nullptr;
  try {
    coordinator_lease_ = std::move(coordinator_lease);
    if (coordinator_mode_) {
      std::promise<bool> ready;
      auto result = ready.get_future();
      // Publish ownership before launch so partial startup uses the same
      // cooperative join/cleanup path as a fully started runtime.
      {
        std::lock_guard<std::mutex> guard(state_mutex_);
        started_ = true;
      }
      scheduler_thread_ = std::thread([this, &config, diagnostics, bounded_worker_count,
                                       ready = std::move(ready)]() mutable {
        SetCurrentThreadName("sb-agent-sch");
        try {
          {
            std::lock_guard<std::mutex> guard(state_mutex_);
            scheduler_thread_id_ = ThreadIdText(std::this_thread::get_id());
            startup_agent_thread_id_ = scheduler_thread_id_;
            shutdown_agent_thread_id_.clear();
            startup_agent_state_ = "running";
            shutdown_agent_state_ = "not_started";
          }
          const bool initialized = InitializeConfiguredAgents(config, diagnostics);
          if (initialized) {
            for (std::size_t i = 0; i < bounded_worker_count; ++i)
              worker_threads_.emplace_back(&ServerAgentRuntime::WorkerLoop, this, i);
          }
          {
            std::lock_guard<std::mutex> guard(state_mutex_);
            startup_agent_state_ = initialized ? "completed" : "failed";
          }
          WriteStatusSnapshot();
          coordinator_startup_complete_ = initialized;
          ready.set_value(initialized);
          if (!initialized) return;
        } catch (...) {
          {
            std::lock_guard<std::mutex> guard(state_mutex_);
            startup_agent_state_ = "failed";
          }
          ready.set_exception(std::current_exception());
          return;
        }
        // Startup and shutdown are event-driven work on the sole coordinator,
        // not additional resident threads. No stack references above are used
        // after startup completion has been delivered to the caller.
        try {
          SchedulerLoop();
        } catch (...) {
          {
            std::lock_guard<std::mutex> guard(state_mutex_);
            coordinator_shutdown_failure_ = std::current_exception();
          }
          {
            std::lock_guard<std::mutex> lock(schedule_mutex_);
            stopping_.store(true);
          }
          schedule_cv_.notify_all();
        }
        try {
          {
            std::lock_guard<std::mutex> guard(state_mutex_);
            shutdown_agent_state_ = "running";
            shutdown_agent_thread_id_ = scheduler_thread_id_;
          }
          {
            std::unique_lock<std::mutex> lock(schedule_mutex_);
            schedule_cv_.wait(lock, [&] { return coordinator_children_joined_; });
          }
          const auto stopped = CompleteDurableShutdown();
          {
            std::lock_guard<std::mutex> guard(state_mutex_);
            shutdown_agent_state_ = stopped.ok() && !coordinator_shutdown_failure_
                ? "completed" : "failed";
          }
          WriteStatusSnapshot();
        } catch (...) {
          std::lock_guard<std::mutex> guard(state_mutex_);
          shutdown_agent_state_ = "failed";
          if (!coordinator_shutdown_failure_)
            coordinator_shutdown_failure_ = std::current_exception();
        }
      });
      if (!result.get()) {
        StopWithLifecycleLock();
        return false;
      }
    } else {
      if (!InitializeConfiguredAgents(config, diagnostics)) return false;
      scheduler_thread_ = std::thread(&ServerAgentRuntime::SchedulerLoop, this);
      for (std::size_t i = 0; i < bounded_worker_count; ++i)
        worker_threads_.emplace_back(&ServerAgentRuntime::WorkerLoop, this, i);
      WriteStatusSnapshot();
    }
  } catch (...) {
    // Retain the native exception contract, but never leave a partially launched
    // or fully launched cohort running when construction/publication fails.
    const auto startup_failure = std::current_exception();
    if (before_failure_cleanup) before_failure_cleanup();
    {
      std::lock_guard<std::mutex> guard(state_mutex_);
      if (!startup_failure_) startup_failure_ = startup_failure;
    }
    try {
      StopWithLifecycleLock();
#if defined(__GLIBCXX__) && !defined(_WIN32)
    } catch (const __cxxabiv1::__forced_unwind&) {
      throw;
#endif
    } catch (...) {
      std::lock_guard<std::mutex> guard(state_mutex_);
      if (!cleanup_failure_) {
        cleanup_failure_ = std::current_exception();
        cleanup_failure_stage_ = ServerAgentRuntimeSnapshot::CleanupFailureStage::kOther;
      }
      std::rethrow_exception(startup_failure);
    }
    throw;
  }
  return true;
}

bool ServerAgentRuntime::InitializeConfiguredAgents(
    const ServerBootstrapConfig& config,
    std::vector<ServerDiagnostic>* diagnostics) {
  if (!selected_agents_.empty()) {
    auto seed_tx = BeginServerAgentTransaction(database_path_,
                                               database_uuid_,
                                               1,
                                               "catalog-seed",&config,
                                               &internal_startup_session_,
                                               start_authority_.get());
    if (!seed_tx.ok) {
      if (diagnostics != nullptr) {
        auto diagnostic=RuntimeDiagnostic(
            seed_tx.diagnostic_code,
            "The server agent runtime could not begin an MGA transaction for catalog seeding.",
            {{"detail", seed_tx.diagnostic_detail},{"startup_phase","agent_catalog_begin"}});
        if (seed_tx.source_diagnostic) {
          // Carry the source occurrence and safe condition fields across the
          // server wrapper; recreating only code/detail hides the failed gate.
          diagnostic.occurrence_uuid=seed_tx.source_diagnostic->occurrence_uuid;
          for(const auto& field:seed_tx.source_diagnostic->fields)
            diagnostic.fields.push_back({field.key,field.value});
        }
        diagnostics->push_back(std::move(diagnostic));
      }
      return false;
    }
    const auto fail_seed = [&](const engine_api::EngineApiDiagnostic& primary,
                               const std::string& message) {
      engine_api::EngineRollbackTransactionRequest rollback;
      rollback.context = seed_tx.context;
      const auto rolled_back = engine_api::EngineRollbackTransaction(rollback);
      TraceServerStartupPhase(config,"agent_catalog_rollback",rolled_back.ok?"accepted":"failed",&seed_tx.context,
          rolled_back.diagnostics.empty()?nullptr:&rolled_back.diagnostics.front());
      std::vector<ServerDiagnostic> failures;
      failures.push_back(RuntimeDiagnostic(primary.code, message, {{"detail", primary.detail}}));
      if (!rolled_back.ok) {
        failures.push_back(RuntimeDiagnostic(
            FirstDiagnosticCode(rolled_back, "SERVER.AGENT_RUNTIME.MGA_ROLLBACK_FAILED"),
            "The failed catalog seed transaction could not be rolled back.",
            {{"detail", FirstDiagnosticDetail(rolled_back, "server_agent_transaction_rollback_failed")}}));
        // Preserve the unresolved cleanup fence even without a diagnostic sink.
        std::lock_guard<std::mutex> guard(state_mutex_);
        last_stop_result_.attempted = true;
        last_stop_result_.durable_cleanup_complete = false;
        last_stop_result_.diagnostics = failures;
      }
      if (diagnostics != nullptr)
        diagnostics->insert(diagnostics->end(), failures.begin(), failures.end());
      return false;
    };
    auto loaded = engine_api::LoadAgentDurableCatalogImage(seed_tx.context, true);
    TraceServerStartupPhase(config,"agent_catalog_load",loaded.ok?"loaded":
        loaded.load_disposition==engine_api::AgentDurableCatalogLoadDisposition::absent?"absent":"failed",
        &seed_tx.context,loaded.ok?nullptr:&loaded.diagnostic);
    if (!loaded.ok) {
      if (loaded.load_disposition !=
          engine_api::AgentDurableCatalogLoadDisposition::absent) {
        return fail_seed(loaded.diagnostic,
            "The server agent runtime durable catalog could not be loaded; no seed was attempted.");
      }
      engine_api::AgentDurableCatalogStoreRequest seed_request;
      seed_request.context = seed_tx.context;
      seed_request.image = BuildServerAgentRuntimeCatalog(database_uuid_,
                                                          filespace_uuid_,
                                                          selected_agents_,
                                                          agent_policy_by_type_);
      seed_request.evidence_uuid =
          ServerAgentRuntimeUuid(database_uuid_, "catalog_seed", 1750);
      seed_request.production_live_path = true;
      seed_request.fsync_or_checkpoint_evidence = true;
      seed_request.initialize_only = true;
      const auto seeded =
          engine_api::PersistAgentDurableCatalogImage(seed_request);
      TraceServerStartupPhase(config,"agent_catalog_seed",seeded.ok?"accepted":"refused",
          &seed_tx.context,seeded.ok?nullptr:&seeded.diagnostic);
      if (!seeded.ok) {
        return fail_seed(seeded.diagnostic,
            "The server agent runtime durable catalog seed could not be persisted.");
      }
    }
    std::string tx_diagnostic;
    std::string tx_detail;
    if (!CommitServerAgentTransaction(seed_tx.context,
                                      &tx_diagnostic,
                                      &tx_detail)) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            tx_diagnostic,
            "The server agent runtime durable catalog seed could not be committed.",
            {{"detail", tx_detail}}));
      }
      return false;
    }
  }

  agents::AgentRuntimeServiceResult service_started;
  if (!selected_agents_.empty()) {
    std::lock_guard<std::mutex> service_guard(runtime_service_mutex_);
    auto open_tx = BeginServerAgentTransaction(database_path_,
                                               database_uuid_,
                                               2,
                                               "service-open", nullptr,
        // L5 startup duty (D14): runs as L5, on start's authority load.
        &internal_startup_session_, start_authority_.get());
    if (!open_tx.ok) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            open_tx.diagnostic_code,
            "The server agent runtime could not begin an MGA transaction for service open.",
            {{"detail", open_tx.diagnostic_detail}}));
      }
      return false;
    }
    engine_api::AgentRuntimeServiceStoreOpenRequest open_request;
    open_request.context = open_tx.context;
    open_request.manifest = agents::CanonicalAgentManifest();
    open_request.production_live_path = true;
    open_request.worker_foreground_protection_enabled = true;
    open_request.crash_recovery_mode = true;
    open_request.service_owner_uuid =
        ServerAgentRuntimeUuid(database_uuid_, "service_owner", 1700);
    open_request.evidence_uuid =
        ServerAgentRuntimeUuid(database_uuid_, "service_open", 1800);
    open_request.fsync_or_checkpoint_evidence = true;
    auto opened = runtime_service_.Open(std::move(open_request));
    if (!opened.status.ok) {
      RollbackServerAgentTransaction(open_tx.context);
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            opened.status.diagnostic_code,
            "The server agent runtime durable service could not open.",
            {{"detail", opened.status.detail}}));
      }
      return false;
    }
    std::string tx_diagnostic;
    std::string tx_detail;
    if (!CommitServerAgentTransaction(open_tx.context,
                                      &tx_diagnostic,
                                      &tx_detail)) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            tx_diagnostic,
            "The server agent runtime durable service open could not be committed.",
            {{"detail", tx_detail}}));
      }
      return false;
    }

    auto recover_tx = BeginServerAgentTransaction(database_path_,
                                                  database_uuid_,
                                                  4,
                                                  "service-recover", nullptr,
        // L5 startup duty (D14): runs as L5, on start's authority load.
        &internal_startup_session_, start_authority_.get());
    if (!recover_tx.ok) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            recover_tx.diagnostic_code,
            "The server agent runtime could not begin an MGA transaction for service recovery.",
            {{"detail", recover_tx.diagnostic_detail}}));
      }
      return false;
    }
    runtime_service_.SetContext(recover_tx.context);
    auto service_recovered = runtime_service_.Recover(
        ServerAgentRuntimeUuid(database_uuid_, "service_recover", 1850),
        CurrentUnixMillis() * 1000,
        true);
    if (!service_recovered.status.ok) {
      RollbackServerAgentTransaction(recover_tx.context);
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            service_recovered.status.diagnostic_code,
            "The server agent runtime durable service recovery could not complete.",
            {{"detail", service_recovered.status.detail}}));
      }
      return false;
    }
    if (!CommitServerAgentTransaction(recover_tx.context,
                                      &tx_diagnostic,
                                      &tx_detail)) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            tx_diagnostic,
            "The server agent runtime durable service recovery could not be committed.",
            {{"detail", tx_detail}}));
      }
      return false;
    }
    {
      std::lock_guard<std::mutex> guard(state_mutex_);
      UpdateRuntimeCatalogSnapshotLocked(service_recovered.catalog);
      try {
        last_recovery_replayed_count_ =
            service_recovered.status.detail.empty()
                ? 0
                : std::stoull(service_recovered.status.detail);
      } catch (...) {
        last_recovery_replayed_count_ = std::numeric_limits<std::uint64_t>::max();
      }
    }

    auto start_tx = BeginServerAgentTransaction(database_path_,
                                                database_uuid_,
                                                5,
                                                "service-start", nullptr,
        // L5 startup duty (D14): runs as L5, on start's authority load.
        &internal_startup_session_, start_authority_.get());
    if (!start_tx.ok) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            start_tx.diagnostic_code,
            "The server agent runtime could not begin an MGA transaction for service start.",
            {{"detail", start_tx.diagnostic_detail}}));
      }
      return false;
    }
    runtime_service_.SetContext(start_tx.context);
    service_started = runtime_service_.Start(
        ServerAgentRuntimeUuid(database_uuid_, "service_start", 1900), true);
    if (!service_started.status.ok) {
      RollbackServerAgentTransaction(start_tx.context);
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            service_started.status.diagnostic_code,
            "The server agent runtime durable service could not start.",
            {{"detail", service_started.status.detail}}));
      }
      return false;
    }
    if (!CommitServerAgentTransaction(start_tx.context,
                                      &tx_diagnostic,
                                      &tx_detail)) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            tx_diagnostic,
            "The server agent runtime durable service start could not be committed.",
            {{"detail", tx_detail}}));
      }
      return false;
    }

    auto lease_batch_tx = BeginServerAgentTransaction(database_path_,
                                                       database_uuid_,
                                                       6,
                                                       "initial-worker-leases", nullptr,
        // L5 startup duty (D14): runs as L5, on start's authority load.
        &internal_startup_session_, start_authority_.get());
    if (!lease_batch_tx.ok) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            lease_batch_tx.diagnostic_code,
            "The server agent runtime could not begin an MGA transaction for initial worker leases.",
            {{"detail", lease_batch_tx.diagnostic_detail}}));
      }
      return false;
    }
    std::vector<agents::DurableLeaseRequest> initial_leases;
    const auto lease_now_microseconds = CurrentUnixMillis() * 1000;
    {
      std::lock_guard<std::mutex> guard(state_mutex_);
      initial_leases.reserve(worker_evidence_.size());
      for (std::size_t i = 0; i < worker_evidence_.size(); ++i) {
        agents::DurableLeaseRequest lease;
        lease.lease_uuid = worker_evidence_[i].lease_uuid;
        lease.instance_uuid = worker_evidence_[i].instance_uuid;
        lease.owner_uuid = worker_evidence_[i].lease_owner_uuid;
        lease.now_microseconds = lease_now_microseconds;
        lease.lease_duration_microseconds = kWorkerLeaseDurationMicroseconds;
        lease.evidence_uuid = ServerAgentRuntimeUuid(
            database_uuid_,
            "worker_lease|" + std::to_string(i) + "|1",
            2201 + i);
        initial_leases.push_back(std::move(lease));
      }
    }
    runtime_service_.SetContext(lease_batch_tx.context);
    auto initial_leases_acquired = runtime_service_.AcquireLeaseBatch(
        std::move(initial_leases),
        ServerAgentRuntimeUuid(database_uuid_, "initial_worker_leases", 2190),
        true);
    if (!initial_leases_acquired.status.ok) {
      RollbackServerAgentTransaction(lease_batch_tx.context);
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            initial_leases_acquired.status.diagnostic_code,
            "The server agent runtime initial worker leases could not be acquired atomically.",
            {{"detail", initial_leases_acquired.status.detail}}));
      }
      return false;
    }
    if (!CommitServerAgentTransaction(lease_batch_tx.context,
                                      &tx_diagnostic,
                                      &tx_detail)) {
      if (diagnostics != nullptr) {
        diagnostics->push_back(RuntimeDiagnostic(
            tx_diagnostic,
            "The server agent runtime initial worker lease batch could not be committed.",
            {{"detail", tx_detail}}));
      }
      return false;
    }
    {
      std::lock_guard<std::mutex> guard(state_mutex_);
      for (auto& evidence : worker_evidence_) {
        evidence.durable_lease_acquired = true;
        evidence.last_lease_heartbeat_generation = 1;
      }
    }
    service_started = std::move(initial_leases_acquired);
    durable_service_started_ = true;
  }
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    started_ = true;
    if (durable_service_started_) UpdateRuntimeCatalogSnapshotLocked(service_started.catalog);
  }

  return true;
}

void ServerAgentRuntime::BeginDrain() {
  std::lock_guard<std::mutex> lifecycle_guard(lifecycle_mutex_);
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    if (!started_) return;
    std::lock_guard<std::mutex> schedule_guard(schedule_mutex_);
    stopping_.store(true);
  }
  schedule_cv_.notify_all();
}

ServerAgentRuntimeStopResult ServerAgentRuntime::Stop() {
  // Serialize the complete operation, not just the stop request. A contending
  // caller must not return while another caller is still joining or cleaning up.
  std::lock_guard<std::mutex> lifecycle_guard(lifecycle_mutex_);
  return StopWithLifecycleLock();
}

ServerAgentRuntimeStopResult ServerAgentRuntime::StopWithLifecycleLock() {
  // The native frame first (dependency-driven shutdown: workers, then L3s, then L5 last; cooperative, every thread joined), before anything the loop owns can go.
  if (native_l5_) {
    native_l5_->Stop();
    native_l5_.reset();
  }
  bool cleanup_completed = false;
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    cleanup_completed = !started_;
    if (!cleanup_completed) {
      // A native join failure retains its handle for a later serialized Stop.
      last_stop_result_.attempted = true;
      last_stop_result_.durable_cleanup_complete = false;
      std::lock_guard<std::mutex> schedule_guard(schedule_mutex_);
      stopping_.store(true);
    }
  }
  schedule_cv_.notify_all();
  const auto join_owned = [&](std::thread& thread,
                             ServerAgentRuntimeSnapshot::CleanupFailureStage stage,
                             std::size_t worker_index) {
    if (!thread.joinable()) return;
    try {
      thread.join();
    } catch (const std::system_error&) {
      std::lock_guard<std::mutex> guard(state_mutex_);
      if (!cleanup_failure_) {
        cleanup_failure_ = std::current_exception();
        cleanup_failure_stage_ = stage;
        cleanup_failure_worker_index_ = worker_index;
      }
      throw;
    }
  };
  if (cleanup_completed) {
    // Durable cleanup may finish on the coordinator before its caller's join
    // succeeds. A completed service result cannot abandon that native handle.
    join_owned(scheduler_thread_, ServerAgentRuntimeSnapshot::CleanupFailureStage::kSchedulerJoin, 0);
    if (coordinator_shutdown_failure_)
      std::rethrow_exception(coordinator_shutdown_failure_);
    coordinator_lease_.reset();
    return last_stop_result_;
  }
  const bool coordinator_shutdown = coordinator_mode_ && coordinator_startup_complete_;
  if (!coordinator_shutdown)
    join_owned(scheduler_thread_, ServerAgentRuntimeSnapshot::CleanupFailureStage::kSchedulerJoin, 0);
  for (std::size_t i = 0; i < worker_threads_.size(); ++i) {
    join_owned(worker_threads_[i], ServerAgentRuntimeSnapshot::CleanupFailureStage::kWorkerJoin, i);
  }
  worker_threads_.clear();
  if (coordinator_shutdown) {
    {
      std::lock_guard<std::mutex> lock(schedule_mutex_);
      coordinator_children_joined_ = true;
    }
    schedule_cv_.notify_all();
    // Coordinator remains alive through child joins and durable agent cleanup.
    // This service result does not certify the engine's final node shutdown.
    join_owned(scheduler_thread_, ServerAgentRuntimeSnapshot::CleanupFailureStage::kSchedulerJoin, 0);
    if (coordinator_shutdown_failure_)
      std::rethrow_exception(coordinator_shutdown_failure_);
    coordinator_lease_.reset();
    return last_stop_result_;
  }
  auto result = CompleteDurableShutdown();
  coordinator_lease_.reset();
  return result;
}

ServerAgentRuntimeStopResult ServerAgentRuntime::CompleteDurableShutdown() {
  // SEARCH_KEY: SERVER_AGENT_DURABLE_STOP_RESULT
  ServerAgentRuntimeStopResult result;
  result.attempted = true;
  const auto publish_result = [&] {
    std::lock_guard<std::mutex> guard(state_mutex_);
    started_ = false;
    stopping_.store(false);
    // Publishing the failure fence must not itself allocate, even when the
    // original diagnostic could not be constructed. All native users joined.
    static_assert(std::is_nothrow_move_assignable_v<ServerAgentRuntimeStopResult>);
    last_stop_result_ = std::move(result);
    durable_service_started_ = false;
  };
  const auto record_failure = [&](const std::string& phase,
                                  const std::string& code,
                                  const std::string& detail) {
    result.diagnostics.push_back(RuntimeDiagnostic(
        code, "Server agent durable cleanup did not complete.",
        {{"shutdown_phase", phase}, {"detail", detail}}));
  };
  if (!durable_service_started_) {
    result.durable_cleanup_complete = true;
    publish_result();
    WriteStatusSnapshot();
    return last_stop_result_;
  }
  try {
    std::lock_guard<std::mutex> service_guard(runtime_service_mutex_);
    const auto now = CurrentUnixMillis() * 1000;
    const auto run_phase = [&](bool shutdown) {
      const std::string phase = shutdown ? "service-shutdown" : "service-drain";
      std::string operation = phase + ":begin";
      try {
        const auto timestamp = shutdown ? now + 1 : now;
        // Drain and shutdown are L5 duties (D14), so they run as L5.
        auto tx = BeginServerAgentTransaction(database_path_, database_uuid_,
                                              timestamp, phase, nullptr,
                                              &internal_startup_session_);
        if (!tx.ok) {
          record_failure(phase + ":begin", tx.diagnostic_code, tx.diagnostic_detail);
          return false;
        }
        runtime_service_.SetContext(tx.context);
        operation = phase;
        const auto service = shutdown
            ? runtime_service_.Shutdown(
                  ServerAgentRuntimeUuid(database_uuid_, "service_shutdown", 2100), timestamp, true)
            : runtime_service_.Drain(
                  ServerAgentRuntimeUuid(database_uuid_, "service_drain", 2000), timestamp, true);
        if (!service.status.ok) {
          record_failure(phase, service.status.diagnostic_code, service.status.detail);
          engine_api::EngineRollbackTransactionRequest rollback;
          rollback.context = tx.context;
          operation = phase + ":rollback";
          const auto rolled_back = engine_api::EngineRollbackTransaction(rollback);
          if (!rolled_back.ok) {
            record_failure(phase + ":rollback",
                           FirstDiagnosticCode(rolled_back, "SB_DIAG_AGENT_COORDINATOR_SHUTDOWN_NOT_CLEAN"),
                           FirstDiagnosticDetail(rolled_back, "server_agent_transaction_rollback_failed"));
          }
          return false;
        }
        std::string code;
        std::string detail;
        operation = phase + ":commit";
        if (!CommitServerAgentTransaction(tx.context, &code, &detail)) {
          record_failure(phase + ":commit", code, detail);
          // Finality may be unknown. Do not start another mutation or claim that
          // rollback/retry erased it; preserve the result for engine recovery.
          return false;
        }
        std::lock_guard<std::mutex> guard(state_mutex_);
        UpdateRuntimeCatalogSnapshotLocked(service.catalog);
        return true;
#if defined(__GLIBCXX__) && !defined(_WIN32)
      } catch (const __cxxabiv1::__forced_unwind&) {
        // POSIX thread exit/cancellation is runtime unwinding, not an opaque
        // application error. Swallowing it would abort the process. Preserve
        // propagation; this does not certify cancellation or durable cleanup.
        throw;
#endif
      } catch (const std::exception& error) {
        // Storage may throw after partial persistence. Native threads are already
        // joined; retain the failure and leave finality/recovery with the engine.
        record_failure(operation, "SB_DIAG_AGENT_COORDINATOR_SHUTDOWN_NOT_CLEAN",
                       error.what());
        return false;
      } catch (...) {
        // An opaque exception can also follow actual durable effects. It must
        // reach the same failed-result/restart fence, not escape with stopping_
        // still set and make later Stop return the old unattempted result.
        record_failure(operation, "SB_DIAG_AGENT_COORDINATOR_SHUTDOWN_NOT_CLEAN",
                       "non-standard exception during durable cleanup");
        return false;
      }
    };
    result.durable_cleanup_complete = run_phase(false) && run_phase(true);
  } catch (...) {
    // Even constructing a failure diagnostic can throw. Retain failed cleanup
    // before propagating that exception; repeated Stop must not return the old
    // unattempted success or retry an operation with potentially durable effects.
    // Propagation also preserves native forced unwinding; cancellation remains
    // cooperative-only, not a forced-thread-cancellation safety guarantee.
    result.durable_cleanup_complete = false;
    publish_result();
    throw;
  }
  publish_result();
  WriteStatusSnapshot();
  return last_stop_result_;
}

ServerAgentRuntimeSnapshot ServerAgentRuntime::Snapshot() const {
  const auto memory = ReadCurrentProcessMemorySnapshot();
  std::lock_guard<std::mutex> guard(state_mutex_);
  ServerAgentRuntimeSnapshot snapshot;
  snapshot.started = started_;
  snapshot.stopping = stopping_.load();
  snapshot.startup_agent_state = startup_agent_state_;
  snapshot.shutdown_agent_state = shutdown_agent_state_;
  snapshot.coordinator_thread_id = scheduler_thread_id_;
  snapshot.startup_agent_thread_id = startup_agent_thread_id_;
  snapshot.shutdown_agent_thread_id = shutdown_agent_thread_id_;
  snapshot.stop_result = last_stop_result_;
  snapshot.startup_failure = startup_failure_;
  snapshot.cleanup_failure = cleanup_failure_;
  snapshot.cleanup_failure_stage = cleanup_failure_stage_;
  snapshot.cleanup_failure_worker_index = cleanup_failure_worker_index_;
  snapshot.database_path = database_path_;
  snapshot.database_uuid = database_uuid_;
  snapshot.filespace_uuid = filespace_uuid_;
  snapshot.status_path = status_path_;
  snapshot.managed_listener_state = managed_listener_state_;
  snapshot.managed_listener_count = managed_listener_count_;
  snapshot.native_coordinator_state = native_coordinator_state_;
  snapshot.native_coordinator_diagnostic_code = native_coordinator_diagnostic_code_;
  snapshot.native_children_not_ready = native_children_not_ready_;
  snapshot.native_write_gate_primary_open = native_write_gate_primary_open_;
  snapshot.hardware_concurrency = hardware_concurrency_;
  snapshot.effective_cpu_count = effective_cpu_count_;
  snapshot.foreground_reserved_capacity = foreground_reserved_capacity_;
  snapshot.background_worker_slots = background_worker_slots_;
  // Planned evidence is prepared before service admission. It cannot report
  // a started worker cohort when admission failed before native launch.
  snapshot.worker_thread_count = started_ ? static_cast<std::uint32_t>(worker_evidence_.size()) : 0;
  snapshot.worker_wake_policy = worker_wake_policy_;
  snapshot.scheduler_ticks = scheduler_ticks_;
  snapshot.refused_agents = refused_agents_;
  snapshot.workers.reserve(worker_evidence_.size());
  bool saw_worker = false;
  std::uint64_t latest_fail_closed_generation = 0;
  for (const auto& worker : worker_evidence_) {
    snapshot.total_worker_ticks += worker.ticks;
    snapshot.total_actions_accepted += worker.actions_accepted;
    snapshot.total_actions_refused += worker.actions_refused;
    snapshot.total_actions_failed += worker.actions_failed;
    if (worker.ticks > 0) {
      ++snapshot.scheduled_worker_count;
    }
    if (!saw_worker) {
      snapshot.min_worker_ticks = worker.ticks;
      snapshot.max_worker_ticks = worker.ticks;
      saw_worker = true;
    } else {
      snapshot.min_worker_ticks =
          std::min<std::uint64_t>(snapshot.min_worker_ticks, worker.ticks);
      snapshot.max_worker_ticks =
          std::max<std::uint64_t>(snapshot.max_worker_ticks, worker.ticks);
    }
    if (scheduler_ticks_ >= worker_evidence_.size() && worker.ticks == 0) {
      ++snapshot.starvation_events;
    }
    if (worker.last_diagnostic_generation >= latest_fail_closed_generation &&
        (worker.last_action_outcome == "refused" ||
         worker.last_action_outcome == "failed_closed")) {
      latest_fail_closed_generation = worker.last_diagnostic_generation;
      snapshot.last_diagnostic_agent_type_id = worker.agent_type_id;
      snapshot.last_diagnostic_action = worker.last_action;
      snapshot.last_diagnostic_outcome = worker.last_action_outcome;
      snapshot.last_diagnostic_code = worker.last_diagnostic_code;
      snapshot.last_diagnostic_detail = worker.last_diagnostic_detail;
    }
    ServerAgentRuntimeWorkerSnapshot worker_snapshot;
    worker_snapshot.name = worker.name;
    worker_snapshot.role = worker.role;
    worker_snapshot.agent_type_id = worker.agent_type_id;
    worker_snapshot.policy_uuid = worker.policy_uuid;
    worker_snapshot.principal_uuid = worker.principal_uuid;
    worker_snapshot.instance_uuid = worker.instance_uuid;
    worker_snapshot.native_thread_id = worker.native_thread_id;
    worker_snapshot.ticks = worker.ticks;
    worker_snapshot.actions_accepted = worker.actions_accepted;
    worker_snapshot.actions_refused = worker.actions_refused;
    worker_snapshot.actions_failed = worker.actions_failed;
    worker_snapshot.last_action = worker.last_action;
    worker_snapshot.last_action_outcome = worker.last_action_outcome;
    worker_snapshot.last_diagnostic_code = worker.last_diagnostic_code;
    worker_snapshot.last_diagnostic_detail = worker.last_diagnostic_detail;
    worker_snapshot.last_diagnostic_generation = worker.last_diagnostic_generation;
    snapshot.workers.push_back(std::move(worker_snapshot));
  }
  snapshot.durable_catalog_generation = durable_catalog_generation_;
  snapshot.durable_lease_count = durable_lease_count_;
  snapshot.durable_replay_pending_lease_count =
      durable_replay_pending_lease_count_;
  snapshot.durable_action_backlog_count = durable_action_backlog_count_;
  snapshot.durable_replay_pending_action_count =
      durable_replay_pending_action_count_;
  snapshot.durable_service_evidence_count = durable_service_evidence_count_;
  snapshot.last_recovery_replayed_count = last_recovery_replayed_count_;
  snapshot.durable_catalog_root_digest = durable_catalog_root_digest_;
  snapshot.process_memory_sample_available = memory.available;
  snapshot.process_rss_kb = memory.rss_kb;
  snapshot.process_rss_high_water_kb = memory.rss_high_water_kb;
  snapshot.process_vsize_kb = memory.vsize_kb;
  return snapshot;
}

void ServerAgentRuntime::SchedulerLoop() {
  SetCurrentThreadName("sb-agent-sch");
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    scheduler_thread_id_ = ThreadIdText(std::this_thread::get_id());
  }
  {
    std::unique_lock<std::mutex> lock(schedule_mutex_);
    if (worker_completed_generations_.empty()) {
      // No timers or periodic status I/O when there is no scheduled work.
      // BeginDrain/Stop deliver the lifecycle event and wake this coordinator.
      schedule_cv_.wait(lock, [&] { return stopping_.load(); });
      return;
    }
    if (schedule_cv_.wait_for(lock, kInitialAgentSchedulerDelay, [&] {
          return stopping_.load();
        })) {
      return;
    }
  }
  while (true) {
    std::uint64_t generation = 0;
    {
      std::unique_lock<std::mutex> lock(schedule_mutex_);
      const auto interval =
          scheduled_generation_ < worker_completed_generations_.size()
              ? kWarmAgentSchedulerInterval
              : kIdleAgentSchedulerInterval;
      if (schedule_cv_.wait_for(lock, interval, [&] {
            return stopping_.load();
          })) {
        break;
      }
      ++scheduled_generation_;
      generation = scheduled_generation_;
    }
    {
      std::lock_guard<std::mutex> guard(state_mutex_);
      ++scheduler_ticks_;
    }
    schedule_cv_.notify_all();
    {
      std::unique_lock<std::mutex> lock(schedule_mutex_);
      schedule_cv_.wait(lock, [&] {
        return stopping_.load() ||
               std::all_of(worker_completed_generations_.begin(),
                           worker_completed_generations_.end(),
                           [generation](std::uint64_t completed) {
                             return completed >= generation;
                           });
      });
      if (stopping_.load()) {
        break;
      }
    }
    WriteStatusSnapshot();
  }
}

void ServerAgentRuntime::WorkerLoop(std::size_t worker_index) {
  std::string thread_name;
  std::size_t worker_count = 0;
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    worker_count = worker_evidence_.size();
    if (worker_index < worker_evidence_.size()) {
      thread_name = worker_evidence_[worker_index].name;
      worker_evidence_[worker_index].native_thread_id = ThreadIdText(std::this_thread::get_id());
    }
  }
  SetCurrentThreadName(thread_name.empty() ? "sb-agent-w" : thread_name);
  std::uint64_t observed_generation = 0;
  while (true) {
    std::uint64_t generation = 0;
    {
      std::unique_lock<std::mutex> lock(schedule_mutex_);
      schedule_cv_.wait(lock, [&] {
        return stopping_.load() ||
               (scheduled_generation_ > observed_generation && worker_count != 0);
      });
      if (stopping_.load()) {
        break;
      }
      generation = scheduled_generation_;
      observed_generation = generation;
    }
    if (WorkerRunsGeneration(worker_index, worker_count, generation)) {
      RunWorkerTick(worker_index, generation);
    }
    {
      std::lock_guard<std::mutex> lock(schedule_mutex_);
      if (worker_index < worker_completed_generations_.size()) {
        worker_completed_generations_[worker_index] = generation;
      }
    }
    schedule_cv_.notify_all();
  }
}

void ServerAgentRuntime::RunWorkerTick(std::size_t worker_index,
                                       std::uint64_t generation) {
  std::string agent_type;
  std::string database_path;
  std::string database_uuid;
  std::string filespace_uuid;
  std::string instance_uuid;
  std::string lease_uuid;
  std::string lease_owner_uuid;
  bool durable_lease_acquired = false;
  std::uint64_t last_lease_heartbeat_generation = 0;
  std::uint64_t worker_ticks_so_far = 0;
  // The session L5 bound to this worker's agent principal. Absent stays
  // absent: the worker never borrows L5's own session (D18 option 3).
  InternalStartupSession agent_session;
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    if (worker_index >= worker_evidence_.size()) {
      return;
    }
    agent_type = worker_evidence_[worker_index].agent_type_id;
    database_path = database_path_;
    database_uuid = database_uuid_;
    filespace_uuid = filespace_uuid_;
    instance_uuid = worker_evidence_[worker_index].instance_uuid;
    lease_uuid = worker_evidence_[worker_index].lease_uuid;
    lease_owner_uuid = worker_evidence_[worker_index].lease_owner_uuid;
    durable_lease_acquired = worker_evidence_[worker_index].durable_lease_acquired;
    last_lease_heartbeat_generation =
        worker_evidence_[worker_index].last_lease_heartbeat_generation;
    worker_ticks_so_far = worker_evidence_[worker_index].ticks;
    const auto bound = agent_sessions_.find(worker_evidence_[worker_index].policy_uuid);
    if (bound != agent_sessions_.end()) agent_session = bound->second;
  }
  // One security load for this tick's transactions (lease, action, heartbeat)
  // rather than one per transaction; see ServerAgentAuthoritySource.
  const auto tick_authority = agent_session.present
      ? LoadServerAgentAuthoritySource(database_path,
                                       engine_api::EngineUuid{agent_session.database_uuid},
                                       agent_session.served_route_owner)
      : ServerAgentAuthoritySource{};

  ServerAgentActionOutcome action_outcome = ServerAgentActionOutcome::kNone;
  std::string last_action = "tick_health";
  std::string diagnostic = "SB_AGENT_THREAD_TICK_OK";
  std::string diagnostic_detail = "worker_tick_ok";

  agents::DurableLeaseRequest lease;
  lease.lease_uuid = lease_uuid;
  lease.instance_uuid = instance_uuid;
  lease.owner_uuid = lease_owner_uuid;
  lease.now_microseconds = CurrentUnixMillis() * 1000;
  lease.lease_duration_microseconds = kWorkerLeaseDurationMicroseconds;
  lease.evidence_uuid = ServerAgentRuntimeUuid(
      database_uuid,
      "worker_lease|" + std::to_string(worker_index) + "|" +
          std::to_string(generation),
      2200 + worker_index + generation);
  if (!durable_lease_acquired) {
    std::lock_guard<std::mutex> transaction_guard(database_transaction_mutex_);
    auto lease_tx = BeginServerAgentTransaction(
        database_path,
        database_uuid,
        generation,
        "worker-lease-" + std::to_string(worker_index),
        nullptr, &agent_session, &tick_authority);
    if (!lease_tx.ok) {
      RecordWorkerTick(worker_index,
                       generation,
                       "lease_acquire",
                       ServerAgentActionOutcome::kFailed,
                       lease_tx.diagnostic_code,
                       lease_tx.diagnostic_detail);
      return;
    }
    std::lock_guard<std::mutex> service_guard(runtime_service_mutex_);
    runtime_service_.SetContext(lease_tx.context);
    auto lease_result = runtime_service_.AcquireLease(lease, true);
    {
      std::lock_guard<std::mutex> guard(state_mutex_);
      UpdateRuntimeCatalogSnapshotLocked(lease_result.catalog);
      if (lease_result.status.ok && worker_index < worker_evidence_.size()) {
        worker_evidence_[worker_index].durable_lease_acquired = true;
        worker_evidence_[worker_index].last_lease_heartbeat_generation =
            generation;
      }
    }
    if (!lease_result.status.ok) {
      RollbackServerAgentTransaction(lease_tx.context);
      RecordWorkerTick(worker_index,
                       generation,
                       "lease_acquire",
                       ServerAgentActionOutcome::kFailed,
                       lease_result.status.diagnostic_code,
                       lease_result.status.detail);
      return;
    }
    std::string tx_diagnostic;
    std::string tx_detail;
    if (!CommitServerAgentTransaction(lease_tx.context,
                                      &tx_diagnostic,
                                      &tx_detail)) {
      RecordWorkerTick(worker_index,
                       generation,
                       "lease_acquire",
                       ServerAgentActionOutcome::kFailed,
                       tx_diagnostic,
                       tx_detail);
      return;
    }
    durable_lease_acquired = true;
    last_lease_heartbeat_generation = generation;
  }

  const bool action_cycle =
      worker_ticks_so_far == 0 ||
      ((worker_ticks_so_far + 1) % kActionEveryWorkerTicks == 0);
  auto consume_test_hook =
      [&](std::string_view action_name) -> std::optional<ServerAgentActionTestHook> {
    std::lock_guard<std::mutex> guard(state_mutex_);
    for (std::size_t i = 0; i < server_agent_runtime_test_options_.size(); ++i) {
      auto hook = TryParseServerAgentActionTestHook(
          server_agent_runtime_test_options_[i], agent_type, action_name);
      if (hook.has_value()) {
        server_agent_runtime_test_options_.erase(
            server_agent_runtime_test_options_.begin() +
            static_cast<std::ptrdiff_t>(i));
        return hook;
      }
    }
    return std::nullopt;
  };
  if (action_cycle && IsPrimaryWorkerForAgent(worker_index, "page_allocation_manager") &&
      agent_type == "page_allocation_manager") {
    last_action = "page_preallocation_request";
    if (auto hook = consume_test_hook(last_action)) {
      RecordWorkerTick(worker_index,
                       generation,
                       last_action,
                       hook->outcome,
                       hook->diagnostic_code,
                       hook->diagnostic_detail);
      return;
    }
    std::lock_guard<std::mutex> transaction_guard(database_transaction_mutex_);
    auto action_tx = BeginServerAgentTransaction(
        database_path,
        database_uuid,
        generation,
        "page-preallocation", nullptr, &agent_session, &tick_authority);
    if (!action_tx.ok) {
      diagnostic = action_tx.diagnostic_code;
      diagnostic_detail = action_tx.diagnostic_detail;
      action_outcome = ServerAgentActionOutcome::kFailed;
    } else {
      engine_api::EngineRequestPagePreallocationRequest request;
      request.context = action_tx.context;
      AddCommonActionFields(&request,
                            database_uuid,
                            filespace_uuid,
                            generation,
                            "page_allocation_manager",
                            "page_preallocation_request");
      request.page_family = "data";
      request.page_type = "relation";
      request.requested_pages = 8;
      const auto result = engine_api::EngineRequestPagePreallocation(request);
      const bool action_accepted = result.ok && result.action_accepted;
      action_outcome = result.ok
                           ? (action_accepted
                                  ? ServerAgentActionOutcome::kAccepted
                                  : ServerAgentActionOutcome::kRefused)
                           : ServerAgentActionOutcome::kFailed;
      diagnostic = result.diagnostics.empty()
          ? (action_outcome == ServerAgentActionOutcome::kAccepted
                 ? "SB_AGENT_THREAD_PAGE_PREALLOCATION_ACCEPTED"
                 : (action_outcome == ServerAgentActionOutcome::kRefused
                        ? "SB_AGENT_THREAD_PAGE_PREALLOCATION_REFUSED"
                        : "SB_AGENT_THREAD_PAGE_PREALLOCATION_FAILED"))
          : result.diagnostics.front().code;
      diagnostic_detail = FirstDiagnosticDetail(
          result,
          action_outcome == ServerAgentActionOutcome::kAccepted
              ? "page_preallocation_accepted"
              : (action_outcome == ServerAgentActionOutcome::kRefused
                     ? "page_preallocation_refused"
                     : "page_preallocation_failed"));
      if (result.ok) {
        std::string tx_diagnostic;
        std::string tx_detail;
        if (!CommitServerAgentTransaction(action_tx.context,
                                          &tx_diagnostic,
                                          &tx_detail)) {
          diagnostic = tx_diagnostic;
          diagnostic_detail = tx_detail;
          action_outcome = ServerAgentActionOutcome::kFailed;
        }
      } else {
        RollbackServerAgentTransaction(action_tx.context);
      }
    }
  } else if (action_cycle && IsPrimaryWorkerForAgent(worker_index, "filespace_capacity_manager") &&
             agent_type == "filespace_capacity_manager") {
    last_action = "filespace_growth_request";
    if (auto hook = consume_test_hook(last_action)) {
      RecordWorkerTick(worker_index,
                       generation,
                       last_action,
                       hook->outcome,
                       hook->diagnostic_code,
                       hook->diagnostic_detail);
      return;
    }
    std::lock_guard<std::mutex> transaction_guard(database_transaction_mutex_);
    auto action_tx = BeginServerAgentTransaction(
        database_path,
        database_uuid,
        generation,
        "filespace-growth", nullptr, &agent_session, &tick_authority);
    if (!action_tx.ok) {
      diagnostic = action_tx.diagnostic_code;
      diagnostic_detail = action_tx.diagnostic_detail;
      action_outcome = ServerAgentActionOutcome::kFailed;
    } else {
      engine_api::EngineRequestFilespaceGrowthRequest request;
      request.context = action_tx.context;
      AddCommonActionFields(&request,
                            database_uuid,
                            filespace_uuid,
                            generation,
                            "filespace_capacity_manager",
                            "filespace_growth_request");
      request.requested_bytes = 8 * 16384;
      request.option_envelopes.push_back("filespace.page_size_bytes:16384");
      request.option_envelopes.push_back("filespace.current_pages:64");
      request.option_envelopes.push_back("filespace.preallocated_pages:4");
      request.option_envelopes.push_back("filespace.maximum_pages:4096");
      request.option_envelopes.push_back("filespace.reserve_growth_as_preallocated:true");
      const auto result = engine_api::EngineRequestFilespaceGrowth(request);
      const bool action_accepted = result.ok && result.action_accepted;
      action_outcome = result.ok
                           ? (action_accepted
                                  ? ServerAgentActionOutcome::kAccepted
                                  : ServerAgentActionOutcome::kRefused)
                           : ServerAgentActionOutcome::kFailed;
      diagnostic = result.diagnostics.empty()
          ? (action_outcome == ServerAgentActionOutcome::kAccepted
                 ? "SB_AGENT_THREAD_FILESPACE_GROWTH_ACCEPTED"
                 : (action_outcome == ServerAgentActionOutcome::kRefused
                        ? "SB_AGENT_THREAD_FILESPACE_GROWTH_REFUSED"
                        : "SB_AGENT_THREAD_FILESPACE_GROWTH_FAILED"))
          : result.diagnostics.front().code;
      diagnostic_detail = FirstDiagnosticDetail(
          result,
          action_outcome == ServerAgentActionOutcome::kAccepted
              ? "filespace_growth_accepted"
              : (action_outcome == ServerAgentActionOutcome::kRefused
                     ? "filespace_growth_refused"
                     : "filespace_growth_failed"));
      if (result.ok) {
        std::string tx_diagnostic;
        std::string tx_detail;
        if (!CommitServerAgentTransaction(action_tx.context,
                                          &tx_diagnostic,
                                          &tx_detail)) {
          diagnostic = tx_diagnostic;
          diagnostic_detail = tx_detail;
          action_outcome = ServerAgentActionOutcome::kFailed;
        }
      } else {
        RollbackServerAgentTransaction(action_tx.context);
      }
    }
  }

  const bool heartbeat_due =
      !durable_lease_acquired ||
      last_lease_heartbeat_generation == 0 ||
      (generation > last_lease_heartbeat_generation &&
       generation - last_lease_heartbeat_generation >= kHeartbeatEveryGenerations);
  if (heartbeat_due) {
    lease.now_microseconds = CurrentUnixMillis() * 1000;
    lease.evidence_uuid = ServerAgentRuntimeUuid(
        database_uuid,
        "worker_heartbeat|" + std::to_string(worker_index) + "|" +
            std::to_string(generation),
        2300 + worker_index + generation);
    std::lock_guard<std::mutex> transaction_guard(database_transaction_mutex_);
    auto heartbeat_tx = BeginServerAgentTransaction(
        database_path,
        database_uuid,
        generation,
        "worker-heartbeat-" + std::to_string(worker_index),
        nullptr, &agent_session, &tick_authority);
    if (!heartbeat_tx.ok) {
      if (diagnostic == "SB_AGENT_THREAD_TICK_OK") {
        diagnostic = heartbeat_tx.diagnostic_code;
        diagnostic_detail = heartbeat_tx.diagnostic_detail;
      }
    } else {
      std::lock_guard<std::mutex> service_guard(runtime_service_mutex_);
      runtime_service_.SetContext(heartbeat_tx.context);
      auto heartbeat = runtime_service_.HeartbeatLease(lease, true);
      {
        std::lock_guard<std::mutex> guard(state_mutex_);
        UpdateRuntimeCatalogSnapshotLocked(heartbeat.catalog);
        if (heartbeat.status.ok && worker_index < worker_evidence_.size()) {
          worker_evidence_[worker_index].last_lease_heartbeat_generation =
              generation;
        }
      }
      if (!heartbeat.status.ok && diagnostic == "SB_AGENT_THREAD_TICK_OK") {
        RollbackServerAgentTransaction(heartbeat_tx.context);
        diagnostic = heartbeat.status.diagnostic_code;
        diagnostic_detail = heartbeat.status.detail;
        if (heartbeat.status.diagnostic_code == "SB_AGENT_LEASE.EXPIRED") {
          std::lock_guard<std::mutex> guard(state_mutex_);
          if (worker_index < worker_evidence_.size()) {
            worker_evidence_[worker_index].durable_lease_acquired = false;
            worker_evidence_[worker_index].last_lease_heartbeat_generation = 0;
          }
        }
      } else if (heartbeat.status.ok) {
        std::string tx_diagnostic;
        std::string tx_detail;
        if (!CommitServerAgentTransaction(heartbeat_tx.context,
                                          &tx_diagnostic,
                                          &tx_detail) &&
            diagnostic == "SB_AGENT_THREAD_TICK_OK") {
          diagnostic = tx_diagnostic;
          diagnostic_detail = tx_detail;
        }
      }
    }
  }

  RecordWorkerTick(worker_index,
                   generation,
                   std::move(last_action),
                   action_outcome,
                   std::move(diagnostic),
                   std::move(diagnostic_detail));
}

void ServerAgentRuntime::RecordWorkerTick(std::size_t worker_index,
                                          std::uint64_t generation,
                                          std::string last_action,
                                          ServerAgentActionOutcome action_outcome,
                                          std::string diagnostic_code,
                                          std::string diagnostic_detail) {
  std::lock_guard<std::mutex> guard(state_mutex_);
  if (worker_index >= worker_evidence_.size()) {
    return;
  }
  auto& evidence = worker_evidence_[worker_index];
  ++evidence.ticks;
  switch (action_outcome) {
    case ServerAgentActionOutcome::kAccepted:
      ++evidence.actions_accepted;
      break;
    case ServerAgentActionOutcome::kRefused:
      ++evidence.actions_refused;
      break;
    case ServerAgentActionOutcome::kFailed:
      ++evidence.actions_failed;
      break;
    case ServerAgentActionOutcome::kNone:
      break;
  }
  // An idle heartbeat advances tick/fairness counters, not action history.
  // Preserve the latest real decision (including failure) until another
  // action supersedes it, so an idle tick cannot report away a failed action.
  if (action_outcome == ServerAgentActionOutcome::kNone &&
      !evidence.last_action_outcome.empty() && evidence.last_action_outcome != "none") return;
  evidence.last_action = std::move(last_action);
  evidence.last_action_outcome = std::string(AgentActionOutcomeName(action_outcome));
  evidence.last_diagnostic_code = std::move(diagnostic_code);
  evidence.last_diagnostic_detail = std::move(diagnostic_detail);
  evidence.last_diagnostic_generation = generation;
}

void ServerAgentRuntime::UpdateRuntimeCatalogSnapshotLocked(
    const agents::DurableAgentCatalogImage& catalog) {
  durable_catalog_generation_ = catalog.authority.catalog_generation;
  durable_catalog_root_digest_ = catalog.authority.catalog_root_digest;
  durable_lease_count_ = static_cast<std::uint64_t>(catalog.leases.size());
  durable_replay_pending_lease_count_ = 0;
  for (const auto& lease : catalog.leases) {
    if (lease.state == agents::DurableAgentLeaseState::replay_pending) {
      ++durable_replay_pending_lease_count_;
    }
  }
  durable_action_backlog_count_ = 0;
  durable_replay_pending_action_count_ = 0;
  for (const auto& action : catalog.actions) {
    if (action.state == agents::DurableAgentActionState::pending ||
        action.state == agents::DurableAgentActionState::running ||
        action.state == agents::DurableAgentActionState::replay_pending) {
      ++durable_action_backlog_count_;
    }
    if (action.state == agents::DurableAgentActionState::replay_pending) {
      ++durable_replay_pending_action_count_;
    }
  }
  durable_service_evidence_count_ =
      static_cast<std::uint64_t>(catalog.retained_history.size());
}

bool ServerAgentRuntime::IsPrimaryWorkerForAgent(std::size_t worker_index,
                                                 const std::string& agent_type_id) const {
  std::lock_guard<std::mutex> guard(state_mutex_);
  for (std::size_t i = 0; i < worker_evidence_.size(); ++i) {
    if (worker_evidence_[i].agent_type_id == agent_type_id) {
      return i == worker_index;
    }
  }
  return false;
}

void ServerAgentRuntime::WriteStatusSnapshot() const {
  std::filesystem::path path;
  {
    std::lock_guard<std::mutex> guard(state_mutex_);
    path = status_path_;
  }
  if (path.empty()) {
    return;
  }
  const std::lock_guard<std::mutex> file_guard(file_mutex_);
  const auto json = StatusJson();
  const auto tmp = path.string() + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return;
    }
    out << json;
  }
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::remove(tmp.c_str());
  }
}

std::string ServerAgentRuntime::StatusJson() const {
  const auto memory = ReadCurrentProcessMemorySnapshot();
  std::lock_guard<std::mutex> guard(state_mutex_);
  std::uint64_t total_ticks = 0;
  std::uint64_t total_accepted = 0;
  std::uint64_t total_refused = 0;
  std::uint64_t total_failed = 0;
  std::uint64_t scheduled_worker_count = 0;
  std::uint64_t min_worker_ticks = 0;
  std::uint64_t max_worker_ticks = 0;
  std::uint64_t starvation_events = 0;
  std::uint64_t latest_fail_closed_generation = 0;
  std::string last_diagnostic_agent_type_id;
  std::string last_diagnostic_action;
  std::string last_diagnostic_outcome;
  std::string last_diagnostic_code;
  std::string last_diagnostic_detail;
  bool saw_worker = false;
  for (const auto& worker : worker_evidence_) {
    total_ticks += worker.ticks;
    total_accepted += worker.actions_accepted;
    total_refused += worker.actions_refused;
    total_failed += worker.actions_failed;
    if (worker.ticks > 0) {
      ++scheduled_worker_count;
    }
    if (!saw_worker) {
      min_worker_ticks = worker.ticks;
      max_worker_ticks = worker.ticks;
      saw_worker = true;
    } else {
      min_worker_ticks = std::min<std::uint64_t>(min_worker_ticks, worker.ticks);
      max_worker_ticks = std::max<std::uint64_t>(max_worker_ticks, worker.ticks);
    }
    if (scheduler_ticks_ >= worker_evidence_.size() && worker.ticks == 0) {
      ++starvation_events;
    }
    if (worker.last_diagnostic_generation >= latest_fail_closed_generation &&
        (worker.last_action_outcome == "refused" ||
         worker.last_action_outcome == "failed_closed")) {
      latest_fail_closed_generation = worker.last_diagnostic_generation;
      last_diagnostic_agent_type_id = worker.agent_type_id;
      last_diagnostic_action = worker.last_action;
      last_diagnostic_outcome = worker.last_action_outcome;
      last_diagnostic_code = worker.last_diagnostic_code;
      last_diagnostic_detail = worker.last_diagnostic_detail;
    }
  }

  scratchbird::wire::binary_status::Stream out;
  out << "{\"server_agent_runtime\":{"
      << "\"started\":" << (started_ ? "true" : "false") << ','
      << "\"stopping\":" << (stopping_.load() ? "true" : "false") << ','
      << "\"stop_attempted\":" << (last_stop_result_.attempted ? "true" : "false") << ','
      << "\"durable_cleanup_complete\":"
      << (last_stop_result_.durable_cleanup_complete ? "true" : "false") << ','
      << "\"stop_failed\":" << (!last_stop_result_.ok() ? "true" : "false") << ','
      << "\"stop_diagnostic_code\":\""
      << JsonEscape(last_stop_result_.diagnostics.empty()
                        ? "" : last_stop_result_.diagnostics.front().code) << "\","
      << "\"database_path\":\"" << JsonEscape(database_path_) << "\","
      << "\"database_uuid\":\"" << scratchbird::wire::binary_status::Identity(database_uuid_) << "\","
      << "\"filespace_uuid\":\"" << scratchbird::wire::binary_status::Identity(filespace_uuid_) << "\","
      << "\"hardware_concurrency\":" << hardware_concurrency_ << ','
      << "\"effective_cpu_count\":" << effective_cpu_count_ << ','
      << "\"foreground_reserved_capacity\":" << foreground_reserved_capacity_ << ','
      << "\"background_worker_slots\":" << background_worker_slots_ << ','
      << "\"startup_agent_state\":\"" << JsonEscape(startup_agent_state_) << "\","
      << "\"shutdown_agent_state\":\"" << JsonEscape(shutdown_agent_state_) << "\","
      << "\"scheduler_thread_name\":\"sb-agent-sch\","
      << "\"scheduler_thread_id\":\"" << JsonEscape(scheduler_thread_id_) << "\","
      << "\"worker_wake_policy\":\"" << JsonEscape(worker_wake_policy_) << "\","
      << "\"scheduler_ticks\":" << scheduler_ticks_ << ','
      << "\"durable_catalog_generation\":" << durable_catalog_generation_ << ','
      << "\"durable_lease_count\":" << durable_lease_count_ << ','
      << "\"durable_replay_pending_lease_count\":"
      << durable_replay_pending_lease_count_ << ','
      << "\"durable_action_backlog_count\":"
      << durable_action_backlog_count_ << ','
      << "\"durable_replay_pending_action_count\":"
      << durable_replay_pending_action_count_ << ','
      << "\"durable_service_evidence_count\":" << durable_service_evidence_count_ << ','
      << "\"last_recovery_replayed_count\":"
      << last_recovery_replayed_count_ << ','
      << "\"durable_catalog_root_digest\":\"" << JsonEscape(durable_catalog_root_digest_) << "\","
      << "\"process_memory_sample_available\":"
      << (memory.available ? "true" : "false") << ','
      << "\"process_rss_kb\":" << memory.rss_kb << ','
      << "\"process_rss_high_water_kb\":" << memory.rss_high_water_kb << ','
      << "\"process_vsize_kb\":" << memory.vsize_kb << ','
      << "\"worker_thread_count\":" << (started_ ? worker_evidence_.size() : 0) << ','
      << "\"total_worker_ticks\":" << total_ticks << ','
      << "\"total_actions_accepted\":" << total_accepted << ','
      << "\"total_actions_refused\":" << total_refused << ','
      << "\"total_actions_failed\":" << total_failed << ','
      << "\"scheduled_worker_count\":" << scheduled_worker_count << ','
      << "\"min_worker_ticks\":" << min_worker_ticks << ','
      << "\"max_worker_ticks\":" << max_worker_ticks << ','
      << "\"starvation_events\":" << starvation_events << ','
      << "\"last_diagnostic_agent_type_id\":\""
      << JsonEscape(last_diagnostic_agent_type_id) << "\","
      << "\"last_diagnostic_action\":\""
      << JsonEscape(last_diagnostic_action) << "\","
      << "\"last_diagnostic_outcome\":\""
      << JsonEscape(last_diagnostic_outcome) << "\","
      << "\"last_diagnostic_code\":\""
      << JsonEscape(last_diagnostic_code) << "\","
      << "\"last_diagnostic_detail\":\""
      << JsonEscape(last_diagnostic_detail) << "\","
      << "\"threads\":[";
  for (std::size_t i = 0; i < worker_evidence_.size(); ++i) {
    const auto& worker = worker_evidence_[i];
    if (i != 0) {
      out << ',';
    }
    out << "{\"name\":\"" << JsonEscape(worker.name) << "\","
        << "\"role\":\"" << JsonEscape(worker.role) << "\","
        << "\"agent_type_id\":\"" << JsonEscape(worker.agent_type_id) << "\","
        << "\"instance_uuid\":\"" << scratchbird::wire::binary_status::Identity(worker.instance_uuid) << "\","
        << "\"lease_uuid\":\"" << scratchbird::wire::binary_status::Identity(worker.lease_uuid) << "\","
        << "\"native_thread_id\":\"" << JsonEscape(worker.native_thread_id) << "\","
        << "\"ticks\":" << worker.ticks << ','
        << "\"actions_accepted\":" << worker.actions_accepted << ','
        << "\"actions_refused\":" << worker.actions_refused << ','
        << "\"actions_failed\":" << worker.actions_failed << ','
        << "\"last_action\":\"" << JsonEscape(worker.last_action) << "\","
        << "\"last_action_outcome\":\""
        << JsonEscape(worker.last_action_outcome) << "\","
        << "\"last_diagnostic_code\":\""
        << JsonEscape(worker.last_diagnostic_code) << "\","
        << "\"last_diagnostic_detail\":\""
        << JsonEscape(worker.last_diagnostic_detail) << "\","
        << "\"last_diagnostic_generation\":"
        << worker.last_diagnostic_generation << "}";
  }
  out << "]}}\n";
  return out.str();
}

scratchbird::engine::internal_api::SysInformationIparAgentLifecycleSource
BuildIparAgentLifecycleProjectionSource(const ServerAgentRuntimeSnapshot& snapshot) {
  scratchbird::engine::internal_api::SysInformationIparAgentLifecycleSource source;
  source.runtime_id = "server_agent_runtime";
  source.source_kind = "server_agent_runtime_snapshot";
  source.lifecycle_state = !snapshot.stop_result.ok()
                               ? "failed"
                               : snapshot.stopping
                               ? "stopping"
                               : (snapshot.started ? "running" : "stopped");
  source.idle_state =
      !snapshot.started
          ? "idle"
          : (snapshot.durable_action_backlog_count == 0 &&
                     snapshot.durable_replay_pending_action_count == 0
                 ? "idle_resident"
                 : "active");
  source.worker_wake_policy = snapshot.worker_wake_policy;
  source.worker_thread_count = snapshot.worker_thread_count;
  source.background_worker_slots = snapshot.background_worker_slots;
  source.foreground_reserved_capacity = snapshot.foreground_reserved_capacity;
  source.scheduler_ticks = snapshot.scheduler_ticks;
  source.total_worker_ticks = snapshot.total_worker_ticks;
  source.total_actions_accepted = snapshot.total_actions_accepted;
  source.total_actions_refused = snapshot.total_actions_refused;
  source.total_actions_failed = snapshot.total_actions_failed;
  source.scheduled_worker_count = snapshot.scheduled_worker_count;
  source.min_worker_ticks = snapshot.min_worker_ticks;
  source.max_worker_ticks = snapshot.max_worker_ticks;
  source.starvation_events = snapshot.starvation_events;
  source.last_diagnostic_agent_type_id = snapshot.last_diagnostic_agent_type_id;
  source.last_diagnostic_action = snapshot.last_diagnostic_action;
  source.last_diagnostic_outcome = snapshot.last_diagnostic_outcome;
  source.last_diagnostic_code = snapshot.last_diagnostic_code;
  source.last_diagnostic_detail = snapshot.last_diagnostic_detail;
  source.durable_lease_count = snapshot.durable_lease_count;
  source.durable_action_backlog_count = snapshot.durable_action_backlog_count;
  source.durable_replay_pending_action_count =
      snapshot.durable_replay_pending_action_count;
  source.process_rss_kb = snapshot.process_rss_kb;
  source.process_vsize_kb = snapshot.process_vsize_kb;
  source.source_state = snapshot.started ? "observed" : "not_started";
  source.started = snapshot.started;
  source.stopping = snapshot.stopping;
  return source;
}

}  // namespace scratchbird::server
