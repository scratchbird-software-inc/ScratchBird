// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_CONFIG_LIFECYCLE_CONFIG

#pragma once

#include "cli.hpp"
#include "diagnostics.hpp"
#include "memory_policy_config.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::server {

inline constexpr const char* kServerConfigFormatCurrent = "SBCD1";
inline constexpr std::uint32_t kServerConfigFormatVersionCurrent = 1;
inline constexpr std::uint32_t kServerConfigFormatVersionMinSupported = 1;
inline constexpr std::uint32_t kServerConfigFormatVersionMaxSupported = 1;

enum class ServerMode {
  kForeground,
  kService,
  kValidationOnly,
  kMaintenance,
  kReadOnly,
};

enum class ServerConfigCompatibilityClass {
  kSupportedCurrent,
  kUnsupportedOld,
  kUnsupportedNew,
  kDowngradeRefused,
  kNewerThanSupportedRefused,
  kMissingMigrationPlanRefused,
  kMigrationRequiredWithoutPlanRefused,
};

// A server listener profile is an opaque controller record for one instance of
// the generic SBgate executable.  The server does not infer any of these
// parser-facing values from a protocol name, a conventional port, an installed
// package, or another parser profile.
struct ServerListenerProfileConfig {
  std::string config_key;
  bool enabled = false;
  std::string protocol_family;
  std::string profile_id;
  std::string parser_package;
  std::string parser_package_uuid;
  std::string dialect_profile_uuid;
  std::string bundle_contract_id;
  std::uint32_t parser_api_major = 0;
  std::filesystem::path parser_executable_path;
  std::string bind_address;
  std::uint64_t port = 0;
  std::string database_selector;
  std::filesystem::path sbps_endpoint;
  std::filesystem::path control_dir;
  std::filesystem::path runtime_dir;
  bool tls_required = true;
  std::filesystem::path tls_cert_file;
  std::filesystem::path tls_key_file;
  std::filesystem::path tls_ca_file;
  std::uint64_t ready_timeout_ms = 5000;
  std::uint32_t warm_pool_min = 2;
  std::uint32_t warm_pool_max = 8;
};

struct ServerBootstrapConfig {
  ServerMode mode = ServerMode::kForeground;
  bool allow_current_directory = true;
  std::filesystem::path data_dir = "/var/lib/scratchbird";
  std::filesystem::path control_dir = "/run/scratchbird";
  std::filesystem::path pid_file;
  std::filesystem::path lifecycle_state_file;
  std::filesystem::path lifecycle_journal_file;
  std::string log_file = "stderr";
  std::string log_level = "info";
  std::uint64_t config_source_epoch = 1;
  std::uint64_t config_reload_generation = 1;
  std::uint64_t cache_invalidation_epoch = 1;
  std::uint64_t capability_policy_generation = 1;
  std::string security_authority_mode = "database_local";
  std::filesystem::path security_database_path;
  std::uint64_t security_policy_generation = 1;
  std::uint64_t security_epoch = 1;
  std::string security_provider_family = "local_password";
  std::uint64_t security_provider_generation = 1;
  std::string security_provider_state = "healthy";
  // Where the server obtains its own startup credential. "none" is the
  // shipped default and means the server presents none, which is the state
  // every build was already in. "service_manager" takes it from
  // $CREDENTIALS_DIRECTORY/<name> (systemd LoadCredential= and equivalents);
  // "file" takes it from an operator-provisioned path owned by this effective
  // user with no group or other bits. There is deliberately no
  // environment-variable source. When a source is selected and the credential
  // cannot be obtained, server mode refuses the database rather than starting
  // uncredentialed.
  std::string startup_credential_source = "none";
  std::string startup_credential_name;
  std::filesystem::path startup_credential_file;
  bool security_default_policy_installed = true;
  std::filesystem::path database_default_path;
  std::filesystem::path database_resource_seed_pack_root;
  std::filesystem::path database_policy_seed_pack_root;
  std::string database_runtime_scope_id;
  bool database_auto_create = false;
  std::uint64_t database_create_page_size_bytes = 16384;
  std::string database_open_mode = "normal";
  // NEW (filespace catalog P3, owner Q23-Q25): the member UUIDs (16 raw bytes each, DATA) the operator accepts as UNAVAILABLE; the database then opens
  // RESTRICTED with those members offline. Empty: a missing serving member refuses the open.
  std::vector<std::array<unsigned char, 16>> database_accept_unavailable_members;
  std::string database_daemon_scope = "dedicated";
  bool database_ownership_prelocked = false;
  // Internal test-only bypass. This field has no public configuration or CLI
  // parser and defaults fail-closed in every packaged build.
  bool allow_uncredentialed_fixture_database = false;
  std::string database_ownership_owner_kind = "server";
  bool embedded_direct_mode = false;
  std::filesystem::path listener_executable_path;
  std::filesystem::path listener_control_dir;
  std::filesystem::path listener_runtime_dir;
  std::vector<ServerListenerProfileConfig> listener_profiles;
  bool metrics_enabled = true;
  std::uint64_t metrics_flush_interval_ms = 5000;
  std::string memory_policy_name = "default_local_server_memory_cache_v1";
  std::uint64_t memory_hard_limit_bytes = 1024ull * 1024ull * 1024ull;
  std::uint64_t memory_soft_limit_bytes = 768ull * 1024ull * 1024ull;
  // Q282 = 1 (owner 2026-11-19): 512 MiB, the same value as the shipped policy pack, SBsrv.conf and
  // DefaultLocalEngineMemoryPolicy. (Was: 256 MiB.)
  std::uint64_t memory_per_context_limit_bytes = 512ull * 1024ull * 1024ull;
  std::uint64_t memory_page_buffer_pool_limit_bytes = 512ull * 1024ull * 1024ull;
  std::uint64_t memory_openssl_budget_bytes =
      scratchbird::core::memory::kDefaultOpenSslMemoryBudgetBytes;
  std::uint64_t memory_min_startup_available_bytes = 1024ull * 1024ull * 1024ull;
  scratchbird::core::memory::AllocationFailureMode memory_failure_mode =
      scratchbird::core::memory::AllocationFailureMode::return_error;
  bool memory_track_allocations = true;
  bool memory_zero_memory_on_allocate = false;
  bool memory_zero_memory_on_release = true;
  bool memory_reject_over_soft_limit = false;
  bool memory_adaptive_page_cache_enabled = true;
  bool memory_index_read_cache_enabled = true;
  bool memory_trim_heap_on_disconnect = false;
  std::string memory_policy_provenance =
      "default_policy_pack:default-local-password:server_memory_cache_policy";
  std::uint64_t memory_policy_generation = 1;
  bool memory_enable_platform_memory_probe = true;
  scratchbird::core::memory::PlatformMemoryCeilingProbePaths memory_probe_paths;
  bool memory_require_platform_memory_ceiling = false;
  bool memory_allow_degraded_container_limit = false;
  std::uint64_t memory_degraded_container_cap_bytes = 0;
  std::filesystem::path parser_registry_path;
  std::uint64_t parser_worker_restart_max = 3;
  std::uint64_t parser_worker_restart_window_ms = 60000;
  bool sbps_enabled = true;
  std::filesystem::path sbps_endpoint;
  std::uint64_t sbps_max_frame_bytes = 1048576;
  std::uint64_t sbps_max_streams = 16;
  std::uint64_t sbps_hello_timeout_ms = 5000;
  // Whole-node standalone shutdown budget, distinct from parser-channel drain.
  std::uint64_t shutdown_drain_timeout_ms = 30000;
  std::vector<std::string> server_agent_runtime_test_options;
  std::optional<std::filesystem::path> selected_config_path;
  std::string selected_config_source = "compiled_defaults";
};

struct ServerConfigLoadResult {
  ServerBootstrapConfig config;
  std::vector<ServerDiagnostic> diagnostics;

  bool ok() const { return diagnostics.empty(); }
};

struct ServerPackagedResourceRoots {
  std::filesystem::path resource_seed_pack_root;
  std::filesystem::path policy_seed_pack_root;
};

struct ServerConfigResolutionContext {
  std::filesystem::path executable_path;
  std::filesystem::path current_directory;
  bool include_environment = true;
  bool include_system_paths = true;
  // Empty selects the host defaults. Tests and embedders may provide an
  // ordered root set so platform precedence is exercised without depending
  // on the machine running the test.
  std::vector<std::filesystem::path> system_config_roots;
  // Trusted embedding/test dependency, never decoded from server configuration
  // or environment. Production defaults inspect the actual process sources.
  scratchbird::core::memory::PlatformMemoryCeilingProbePaths memory_probe_paths;
};

struct ServerConfigCompatibilityResult {
  bool accepted = false;
  bool migration_required = false;
  ServerConfigCompatibilityClass compatibility_class =
      ServerConfigCompatibilityClass::kUnsupportedNew;
  // An empty result slot is not an emitted diagnostic occurrence. In
  // particular a successful pre-provider format check must not invoke RAND.
  // Refusal branches replace this slot with a fully issued source record.
  ServerDiagnostic diagnostic{.occurrence_uuid = {}};
};

const char* ServerModeName(ServerMode mode);
const char* ServerConfigCompatibilityClassName(ServerConfigCompatibilityClass compatibility_class);
ServerConfigCompatibilityResult ClassifyServerConfigFormat(
    std::string_view format,
    std::string_view migration_plan_id = {},
    bool downgrade_requested = false,
    bool migration_plan_required = false);
std::string ServerDatabaseRuntimeScopeId(const std::filesystem::path& database_path);
scratchbird::core::memory::MemoryPolicyConfigResolveResult ResolveServerMemoryAllocationPolicy(
    const ServerBootstrapConfig& config);
ServerPackagedResourceRoots DiscoverServerPackagedResourceRoots(
    const std::filesystem::path& executable_path,
    const std::filesystem::path& current_directory);
std::optional<std::filesystem::path> DiscoverServerConfigPath(
    const ServerCliOptions& cli,
    const ServerConfigResolutionContext& context);
std::filesystem::path ResolveServerConfigRelativePath(
    const std::filesystem::path& value,
    const std::filesystem::path& config_path,
    const ServerConfigResolutionContext& context);
ServerConfigLoadResult ResolveServerBootstrapConfig(
    const ServerCliOptions& cli,
    const ServerConfigResolutionContext& context);
ServerConfigLoadResult ResolveServerBootstrapConfig(const ServerCliOptions& cli);

}  // namespace scratchbird::server
