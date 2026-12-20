// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "database_lifecycle.hpp"
#include "native_policy_creation.hpp"
#include "native_policy_families.hpp"
#include "catalog_authorization_policy.hpp"
#include "catalog_evidence_policy.hpp"
#include "catalog_lock_policy.hpp"
#include "catalog_naming_dialect_profile.hpp"
#include "catalog_policy_snapshot.hpp"
#include "catalog_text_definitions.hpp"
#include "catalog_records.hpp"
#include "catalog_transaction_policy.hpp"
#include "native_bootstrap_definition_metadata.hpp"
#include "native_database_create.hpp"
#include "native_initial_policy_catalogs.hpp"
#include "native_catalog_index_rows.hpp"
#include "catalog_builtin_type_domain.hpp"
#include "datatype_catalog_manifest.hpp"
#include "native_construction_audit.hpp"
#include "native_creation_catalog_layout.hpp"
#include "native_catalog_relation_lease_reader.hpp"
#include "catalog_construction_intent.hpp"
#include "catalog_audit_chain_anchor.hpp"
#include "audit_chain_page.hpp"
#include <deque>
#include "catalog_bootstrap_policy.hpp"
#include "catalog_memory_configuration.hpp"
#include "catalog_runtime_authority_binding.hpp"
#include "catalog_agent_bootstrap.hpp"
#include "catalog_native_agent_record.hpp"
#include "agent_bootstrap_configuration.hpp"
#include "bootstrap_security_validation.hpp"
#include "native_drop_evidence.hpp"
#include "../disk/filespace_bootstrap.hpp"

#include "bootstrap_schema_roots.hpp"
#include "catalog_record_codec.hpp"
#include "catalog_metric_retention_policy.hpp"
#include "catalog_metric_descriptor.hpp"
#include "catalog_metric_config_materialization.hpp"
#include "metric_builtin_definitions.hpp"
#include "../../core/config/metric_policy_config.hpp"
#include "catalog_metric_current_value.hpp"
#include "catalog_database_record_codec.hpp"
#include "catalog_schema_record_codec.hpp"
#include "catalog_filespace_record_codec.hpp"
#include "catalog_storage_record_codec.hpp"
#include "catalog_localized_record_codec.hpp"
#include "catalog_resource_record_codec.hpp"
#include "catalog_security_record_codec.hpp"
#include "catalog_native_security_record.hpp"
#include "resource_artifact_content_codec.hpp"
#include "catalog_resource_artifacts.hpp"
#include "hash_digest_parts.hpp"
#include "cluster_catalog_schema_versioning.hpp"
#include "agent_engine_lifecycle.hpp"
#include "catalog_page.hpp"
#include "database_local_private_relation_locator.hpp"
#include "database_dirty_manifest.hpp"
#include "datatype_descriptor.hpp"
#include "admitted_datatype_cohort.hpp"
#include "memory.hpp"
#include "metric_registry.hpp"
#include "metric_retention_policy.hpp"
#include "page_cache.hpp"
#include "page_manager.hpp"
#include "local_transaction_store.hpp"
#include "transaction_inventory_page.hpp"
#include "transaction_recovery.hpp"
#include "whole_store_crash_injection.hpp"

#include <array>
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <iomanip>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <openssl/sha.h>

namespace scratchbird::storage::database {
namespace {

DatabaseBootstrapSecurityCatalogReadResult ReadBootstrapSecurityCatalogFromOwnedDevice(
    disk::FileDevice& device, const std::string& path,
    const core::platform::Uuid& expected_database = {},
    const core::platform::Uuid& expected_filespace = {});

using scratchbird::core::platform::DiagnosticArgument;
using scratchbird::core::platform::MakeDiagnostic;
using scratchbird::core::platform::Severity;
using scratchbird::core::platform::StatusCode;
using scratchbird::core::platform::Subsystem;
using scratchbird::core::platform::UuidKind;
using scratchbird::core::platform::Uuid;
using scratchbird::core::platform::u16;
using scratchbird::core::catalog::CatalogRecordKind;
using scratchbird::core::catalog::CatalogRecordKindName;
using scratchbird::core::catalog::CatalogTypedRecord;
using scratchbird::core::catalog::ClusterCatalogCompatibilityClass;
using scratchbird::core::catalog::ClusterCatalogCompatibilityRequest;
using scratchbird::core::catalog::DecodeCatalogTypedRecord;
using scratchbird::core::catalog::EncodeCatalogTypedRecord;
using scratchbird::core::catalog::EvaluateClusterCatalogCompatibility;
using scratchbird::core::catalog::kBootstrapCatalogTransactionId;
using scratchbird::core::catalog::kClusterUserHomePolicyRoot;
using scratchbird::core::catalog::kLocalAppSchemaPath;
using scratchbird::core::catalog::kLocalClusterSchemaPath;
using scratchbird::core::catalog::kLocalEmulatedSchemaPath;
using scratchbird::core::catalog::kLocalRemoteSchemaPath;
using scratchbird::core::catalog::kLocalSysAgentsSchemaPath;
using scratchbird::core::catalog::kLocalSysAuditSchemaPath;
using scratchbird::core::catalog::kLocalSysCatalogReadableSchemaPath;
using scratchbird::core::catalog::kLocalSysCatalogSchemaPath;
using scratchbird::core::catalog::kLocalSysCompatibilitySchemaPath;
using scratchbird::core::catalog::kLocalSysConfigurationSchemaPath;
using scratchbird::core::catalog::kLocalSysDiagnosticsSchemaPath;
using scratchbird::core::catalog::kLocalSysFnSchemaPath;
using scratchbird::core::catalog::kLocalSysInformationTrueSchemaPath;
using scratchbird::core::catalog::kLocalSysInformationSchemaPath;
using scratchbird::core::catalog::kLocalSysManagementSchemaPath;
using scratchbird::core::catalog::kLocalSysMetricsSchemaPath;
using scratchbird::core::catalog::kLocalSysMgaSchemaPath;
using scratchbird::core::catalog::kLocalSysParserSchemaPath;
using scratchbird::core::catalog::kLocalSysSchemaPath;
using scratchbird::core::catalog::kLocalSysSecuritySchemaPath;
using scratchbird::core::catalog::kLocalSysStorageSchemaPath;
using scratchbird::core::catalog::kLocalSysUdrSchemaPath;
using scratchbird::core::catalog::kLocalUserHomePolicyName;
using scratchbird::core::catalog::kLocalUserHomePublicPath;
using scratchbird::core::catalog::kLocalUserHomePolicyRoot;
using scratchbird::core::catalog::kLocalUsersPublicSchemaPath;
using scratchbird::core::catalog::kLocalUsersSchemaPath;
using scratchbird::core::catalog::LookupCatalogRecordDescriptor;
using scratchbird::core::datatypes::BuiltinDatatypeDescriptors;
using scratchbird::core::datatypes::CanonicalTypeName;
using scratchbird::core::datatypes::TypeFamilyName;
using scratchbird::core::datatypes::TypeWidthClassName;
using scratchbird::core::metrics::MetricRetentionPolicyDefinitions;
using scratchbird::core::metrics::DefaultMetricRegistry;
using scratchbird::core::metrics::MetricDescriptor;
using scratchbird::core::metrics::MetricReadinessName;
using scratchbird::core::metrics::MetricRetentionModeName;
using scratchbird::core::metrics::MetricRollupGrainName;
using scratchbird::core::metrics::MetricTypeName;
using scratchbird::core::metrics::MetricUnitName;
using scratchbird::core::metrics::MetricVisibilityScopeName;
using scratchbird::core::agents::AgentActivationProfileName;
using scratchbird::core::agents::AgentAuthorityClassName;
using scratchbird::core::agents::AgentCatalogRecordLayouts;
using scratchbird::core::agents::AgentDeploymentName;
using scratchbird::core::agents::AgentFeatureAvailability;
using scratchbird::core::agents::AgentFeatureAvailabilityName;
using scratchbird::core::agents::AgentLifecycleMode;
using scratchbird::core::agents::AgentLifecycleModeName;
using scratchbird::core::agents::AgentRuntimeLayerName;
using scratchbird::core::agents::AgentPersistenceUsesScratchBirdStorageAuthority;
using scratchbird::core::agents::AgentRuntimeContext;
using scratchbird::core::agents::BaselinePolicyForAgent;
using scratchbird::core::agents::CanonicalAgentRegistry;
using scratchbird::core::agents::DatabaseEngineAgentHealthPublication;
using scratchbird::core::agents::DatabaseEngineAgentInput;
using scratchbird::core::agents::DatabaseEngineAgentLifecycleState;
using scratchbird::core::agents::DeterministicAgentRuntimeObjectUuidFromKey;
using scratchbird::core::agents::EffectiveActivationForLifecycle;
using scratchbird::core::agents::EvaluateAgentFeatureAvailability;
using scratchbird::core::agents::SerializeDatabaseEngineAgentHealthJson;
using scratchbird::core::agents::StartDatabaseEngineLifecycleAgent;
using scratchbird::core::agents::StopDatabaseEngineLifecycleAgent;
using scratchbird::core::agents::ValidateCanonicalAgentRegistry;
using scratchbird::core::agents::ValidateAgentPolicy;
using scratchbird::core::memory::ConfigureDefaultMemoryManagerForFixture;
using scratchbird::core::memory::DefaultMemoryManager;
using scratchbird::core::memory::DefaultMemoryManagerState;
using scratchbird::core::memory::DefaultLocalEngineMemoryPolicy;
using scratchbird::core::memory::MemoryCategory;
using scratchbird::core::memory::MemoryLifetime;
using scratchbird::core::memory::MemoryTag;
using scratchbird::core::resources::LoadResourceSeedPack;
using scratchbird::core::resources::ResourceSeedAlias;
using scratchbird::core::resources::ResourceSeedArtifact;
using scratchbird::core::resources::ResourceSeedCatalogImage;
using scratchbird::core::resources::ResourceSeedCharsetDescriptor;
using scratchbird::core::resources::ResourceSeedCollationDescriptor;
using scratchbird::core::resources::ResourceSeedFamily;
using scratchbird::core::resources::ResourceSeedFamilyName;
using scratchbird::core::resources::ResourceSeedLoadConfig;
using scratchbird::core::resources::ValidateResourceSeedCatalogImage;
using scratchbird::transaction::mga::ComputeLocalTransactionHorizons;
using scratchbird::transaction::mga::ApplyLocalTransactionInventoryRecovery;
using scratchbird::transaction::mga::BeginLocalTransaction;
using scratchbird::transaction::mga::ClassifyLocalTransactionInventoryForRecovery;
using scratchbird::transaction::mga::CommitLocalTransaction;
using scratchbird::transaction::mga::LocalTransactionHorizons;
using scratchbird::transaction::mga::LocalTransactionInventory;
using scratchbird::transaction::mga::LookupLocalTransaction;
using scratchbird::transaction::mga::MakeLocalTransactionId;
using scratchbird::transaction::mga::MakeEmptyLocalTransactionInventory;
using scratchbird::transaction::mga::TransactionState;
using scratchbird::core::uuid::GenerateEngineIdentityV7;
using scratchbird::core::uuid::IsEngineIdentityUuid;
using scratchbird::core::uuid::ParseTypedUuid;
using scratchbird::storage::disk::FileDevice;
using scratchbird::storage::disk::FileOpenMode;
using scratchbird::storage::disk::CheckDiskDeviceHealth;
using scratchbird::storage::disk::DiskAccessMode;
using scratchbird::storage::disk::DiskChecksumPolicy;
using scratchbird::storage::disk::DiskDevicePolicy;
using scratchbird::storage::disk::DiskFsyncPolicy;
using scratchbird::storage::disk::DiskHealthSnapshot;
using scratchbird::storage::disk::ReadDevicePageHeader;
using scratchbird::storage::disk::SyncFileDeviceWithPolicy;
using scratchbird::storage::disk::UnknownPagePolicy;
using scratchbird::storage::disk::kPageHeaderSerializedBytes;
using scratchbird::storage::disk::MakeDatabaseHeader;
using scratchbird::storage::disk::PageType;
using scratchbird::storage::disk::ParsePageHeader;
using scratchbird::storage::disk::ParseDatabaseHeader;
using scratchbird::storage::disk::SerializeDatabaseHeader;
using scratchbird::storage::disk::SerializedDatabaseHeader;
using scratchbird::storage::page::BuildManagedPageHeader;
using scratchbird::storage::page::BuildCatalogPageSet;
using scratchbird::storage::page::CatalogPageRow;
using scratchbird::storage::page::CatalogPageRowKind;
using scratchbird::storage::page::AllocateManagedPageBuffer;
using scratchbird::storage::page::CheckpointPageCacheLifecycle;
using scratchbird::storage::page::ParseCatalogPageBody;
using scratchbird::storage::page::ManagedPageHeaderRequest;
using scratchbird::storage::page::MarkPageCacheEntryDirty;
using scratchbird::storage::page::PageCacheCheckpointMode;
using scratchbird::storage::page::PageCacheCheckpointPublication;
using scratchbird::storage::page::PageCacheEntry;
using scratchbird::storage::page::PageCacheLedger;
using scratchbird::storage::page::PageCacheLifecycleInput;
using scratchbird::storage::page::PageCacheLifecycleState;
using scratchbird::storage::page::PageCachePolicy;
using scratchbird::storage::page::MakeAdaptivePageCachePolicyFromMemoryPolicy;
using scratchbird::storage::page::PageManagerContext;
using scratchbird::storage::page::CheckedPageBodyOffset;
using scratchbird::storage::page::CheckedPageOffset;
using scratchbird::storage::page::SerializePageCacheCheckpoint;
using scratchbird::storage::page::ShutdownFlushPageCacheLifecycle;
using scratchbird::storage::page::StartPageCacheLifecycle;
using scratchbird::storage::page::BuildTransactionInventoryPageBody;
using scratchbird::storage::page::ParseTransactionInventoryPageBody;
using scratchbird::storage::page::TransactionInventoryPageBody;
using scratchbird::storage::database::LoadLocalTransactionInventoryFromOpenDevice;
using scratchbird::storage::database::PersistLocalTransactionInventoryToOpenDevice;

constexpr u64 kFirstOpenActivationLocalTransactionId = 2;
constexpr u32 kDatabaseCatalogManifestFormatCurrent = 1;
constexpr u32 kDatabaseCatalogManifestFormatMinSupported = 1;
constexpr u32 kDatabaseCatalogManifestFormatMaxSupported = 1;
constexpr u32 kResourceSeedManifestFormatCurrent = 1;
constexpr u32 kResourceSeedManifestFormatMinSupported = 1;
constexpr u32 kResourceSeedManifestFormatMaxSupported = 1;

Status DatabaseLifecycleOkStatus() {
  return {StatusCode::ok, Severity::info, Subsystem::storage_disk};
}

Status DatabaseLifecycleErrorStatus() {
  return {StatusCode::platform_required_feature_missing, Severity::error, Subsystem::storage_disk};
}

StartupWriteResult StartupLifecycleOkStatus() {
  StartupWriteResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

StartupWriteResult StartupLifecycleError(std::string diagnostic_code,
                                         std::string message_key,
                                         std::string path = {},
                                         std::string detail = {}) {
  StartupWriteResult result;
  result.status = DatabaseLifecycleErrorStatus();
  result.diagnostic = MakeDatabaseLifecycleDiagnostic(result.status,
                                                      std::move(diagnostic_code),
                                                      std::move(message_key),
                                                      std::move(path),
                                                      std::move(detail));
  return result;
}

StartupWriteResult StartupLifecyclePropagate(Status status, DiagnosticRecord diagnostic) {
  StartupWriteResult result;
  result.status = status;
  result.diagnostic = std::move(diagnostic);
  return result;
}

bool IsTypedEngineIdentity(const TypedUuid& uuid, UuidKind kind) {
  return uuid.kind == kind && uuid.valid() && IsEngineIdentityUuid(uuid.value);
}

u64 CurrentUnixEpochMillis() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

DatabaseLifecycleResult LifecycleError(std::string diagnostic_code,
                                       std::string message_key,
                                       std::string path = {},
                                       std::string detail = {}) {
  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleErrorStatus();
  result.state.phase = DatabaseLifecyclePhase::failed;
  result.diagnostic = MakeDatabaseLifecycleDiagnostic(result.status,
                                                      std::move(diagnostic_code),
                                                      std::move(message_key),
                                                      std::move(path),
                                                      std::move(detail));
  return result;
}

DatabaseLifecycleResult CheckCreateArtifactAbsence(const std::string& path) {
  // A successful create_new of the main path never transfers ownership of
  // other directory entries. Inspect links themselves, including dangling ones.
  static constexpr std::array<const char*, 4> suffixes{{
      ".sb.txn_publish.tmp", ".sb.txn_publish",
      ".sb.security_principal_events", ".sb.local_password_auth"}};
  for (const auto* suffix : suffixes) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path + suffix, error);
    if (status.type() == std::filesystem::file_type::not_found &&
        (!error || error == std::errc::no_such_file_or_directory)) continue;
    if (error || status.type() == std::filesystem::file_type::none ||
        status.type() == std::filesystem::file_type::unknown) {
      return LifecycleError("STORAGE.CREATE_ARTIFACT_INSPECTION_FAILED",
                            "storage.database_lifecycle.create_artifact_inspection_failed",
                            path, std::string(suffix) + ":" + error.message());
    }
    return LifecycleError("STORAGE.CREATE_ARTIFACT_CONFLICT",
                          "storage.database_lifecycle.create_artifact_conflict", path, suffix);
  }
  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult PropagateDiagnostic(Status status,
                                            DiagnosticRecord diagnostic,
                                            DatabaseLifecyclePhase phase = DatabaseLifecyclePhase::failed) {
  DatabaseLifecycleResult result;
  result.status = status;
  result.state.phase = phase;
  result.diagnostic = std::move(diagnostic);
  return result;
}

DatabaseLifecycleResult PropagateStorageFailure(Status status,
                                                DiagnosticRecord diagnostic,
                                                std::string path,
                                                std::string phase_name,
                                                bool partial_success_possible) {
  DatabaseLifecycleResult result;
  result.status = status;
  result.state.phase = DatabaseLifecyclePhase::failed;
  result.state.path = std::move(path);
  result.state.storage_partial_success_possible = partial_success_possible;
  result.state.storage_partial_success_phase = std::move(phase_name);
  result.state.storage_failure_diagnostic_code = diagnostic.diagnostic_code;
  result.diagnostic = std::move(diagnostic);
  return result;
}

DatabaseLifecycleResult MarkStoragePartial(DatabaseLifecycleResult failure,
                                           const std::string& path,
                                           const std::string& phase_name) {
  failure.state.phase = DatabaseLifecyclePhase::failed;
  failure.state.path = path;
  failure.state.storage_partial_success_possible = true;
  failure.state.storage_partial_success_phase = phase_name;
  if (failure.state.storage_failure_diagnostic_code.empty()) {
    failure.state.storage_failure_diagnostic_code = failure.diagnostic.diagnostic_code;
  }
  return failure;
}

DiskDevicePolicy LifecycleDiskPolicy(u32 page_size, bool read_only, bool require_size_alignment) {
  DiskDevicePolicy policy;
  policy.page_size = page_size;
  policy.access_mode = read_only ? DiskAccessMode::read_only : DiskAccessMode::read_write;
  policy.fsync_policy = read_only ? DiskFsyncPolicy::never : DiskFsyncPolicy::after_mutation;
  policy.checksum_policy = DiskChecksumPolicy::require_valid;
  policy.unknown_page_policy = UnknownPagePolicy::reject_all;
  policy.require_size_alignment = require_size_alignment;
  return policy;
}

bool ResourceSeedPackMismatch(const ResourceSeedCatalogImage& image,
                              const DatabaseOpenConfig& config,
                              std::string* detail) {
  auto mismatch = [detail](std::string field,
                           const std::string& actual,
                           const std::string& expected) {
    if (expected.empty() || actual == expected) {
      return false;
    }
    if (detail != nullptr && detail->empty()) {
      *detail = std::move(field) + "=" + actual + " expected=" + expected;
    }
    return true;
  };

  bool mismatched = false;
  mismatched |= mismatch("seed_pack_name",
                         image.seed_pack_name,
                         config.expected_resource_seed_pack_name);
  mismatched |= mismatch("seed_pack_version",
                         image.seed_pack_version,
                         config.expected_resource_seed_pack_version);
  mismatched |= mismatch("seed_pack_content_hash",
                         image.content_hash,
                         config.expected_resource_seed_pack_content_hash);
  return mismatched;
}

DatabaseLifecycleResult ValidateCorePageHeaders(FileDevice* device,
                                                u32 page_size,
                                                const DiskDevicePolicy& policy,
                                                PageType private_security_page_type) {
  const std::array<std::pair<PageType, u64>, 5> expected = {{
      {PageType::system_state, kSystemStatePageNumber},
      {PageType::catalog, kCatalogPageNumber},
      {PageType::allocation_map, kAllocationMapPageNumber},
      {PageType::transaction_inventory, kTransactionInventoryPageNumber},
      {private_security_page_type, kBootstrapReservedPageNumber},
  }};

  for (const auto& entry : expected) {
    const auto page = ReadDevicePageHeader(device, page_size, entry.second, policy);
    if (!page.ok()) {
      return PropagateDiagnostic(page.status, page.diagnostic);
    }
    if (page.classification.page_type != entry.first) {
      return LifecycleError("SB-DB-LIFECYCLE-CORE-PAGE-TYPE-MISMATCH",
                            "storage.database_lifecycle.core_page_type_mismatch",
                            device == nullptr ? std::string{} : device->path(),
                            std::to_string(entry.second));
    }
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult ValidateStartupPageIdentities(FileDevice* device,
                                                      u32 page_size,
                                                      const DiskDevicePolicy& policy,
                                                      const TypedUuid& database_uuid,
                                                      const TypedUuid& first_filespace_uuid) {
  const std::array<u64, 5> fixed_pages = {{
      kSystemStatePageNumber,
      kCatalogPageNumber,
      kAllocationMapPageNumber,
      kTransactionInventoryPageNumber,
      kBootstrapReservedPageNumber,
  }};
  for (const u64 page_number : fixed_pages) {
    const auto page = ReadDevicePageHeader(device, page_size, page_number, policy);
    if (!page.ok()) {
      return PropagateDiagnostic(page.status, page.diagnostic);
    }
    const auto parsed = ParsePageHeader(page.serialized);
    if (!parsed.ok()) {
      return PropagateDiagnostic(parsed.status, parsed.diagnostic);
    }
    if (!(parsed.header.database_uuid == database_uuid.value)) {
      return LifecycleError("SB-DB-LIFECYCLE-STARTUP-PAGE-DATABASE-UUID-MISMATCH",
                            "storage.database_lifecycle.startup_page_database_uuid_mismatch",
                            device == nullptr ? std::string{} : device->path(),
                            std::to_string(page_number));
    }
    if (!(parsed.header.filespace_uuid == first_filespace_uuid.value)) {
      return LifecycleError("SB-DB-LIFECYCLE-STARTUP-PAGE-FILESPACE-UUID-MISMATCH",
                            "storage.database_lifecycle.startup_page_filespace_uuid_mismatch",
                            device == nullptr ? std::string{} : device->path(),
                            std::to_string(page_number));
    }
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

std::map<std::string, std::string> ParseKeyValuePayload(const std::string& payload);
u32 ParseU32Field(const std::map<std::string, std::string>& fields, const std::string& key);

DatabaseLifecycleResult ValidateFilespaceCatalogManifest(const std::vector<CatalogPageRow>& rows,
                                                         const TypedUuid& database_uuid,
                                                         const TypedUuid& first_filespace_uuid,
                                                         u32 page_size,
                                                         const std::string& path) {
  u32 active_primary_count = 0;
  u32 first_filespace_count = 0;
  scratchbird::core::platform::Uuid database_object{};
  std::set<scratchbird::core::platform::Uuid> filespaces;
  std::vector<CatalogTypedRecord> storage_records;
  for (const CatalogPageRow& row : rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
    const auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok()) return PropagateDiagnostic(decoded.status, decoded.diagnostic);
    if (decoded.record.header.kind == CatalogRecordKind::storage_descriptor) {
      storage_records.push_back(decoded.record);
      continue;
    }
    if (decoded.record.header.kind == CatalogRecordKind::database) {
      const auto payload = scratchbird::core::catalog::DecodeCatalogDatabaseRecord(decoded.record.payload);
      if (!payload.ok() || payload.record->database_uuid.value != database_uuid.value ||
          !database_object.is_nil()) {
        return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-MANIFEST-FIELD-MISMATCH",
            "storage.database_lifecycle.filespace_manifest_field_mismatch", path, "database_catalog_owner");
      }
      database_object = decoded.record.header.object_uuid.value;
      continue;
    }
    if (decoded.record.header.kind != CatalogRecordKind::filespace) continue;
    const auto payload = scratchbird::core::catalog::DecodeCatalogFilespaceRecord(decoded.record.payload);
    if (!payload.ok()) {
      return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-MANIFEST-FIELD-MISSING",
                            "storage.database_lifecycle.filespace_manifest_field_missing",
                            path, "filespace_binary_payload_invalid");
    }
    const auto& m = *payload.record;
    filespaces.insert(m.filespace_uuid.value);
    if (m.database_uuid.kind != database_uuid.kind || m.database_uuid.value != database_uuid.value) {
      return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-MANIFEST-FIELD-MISMATCH",
                            "storage.database_lifecycle.filespace_manifest_field_mismatch",
                            path, "database_uuid");
    }
    if (m.filespace_role == 1) ++active_primary_count;
    if (m.filespace_uuid.kind != first_filespace_uuid.kind ||
        m.filespace_uuid.value != first_filespace_uuid.value) continue;
    ++first_filespace_count;
    // Preserve the bootstrap manifest contract without text conversion.
    // These declarations do not substitute for actual lifecycle execution.
    const bool primary_manifest =
        m.filespace_role == 1 &&
        m.first_filespace &&
        m.startup_authority &&
        m.catalog_persistence_owner &&
        m.filespace_manifest_owner &&
        m.recovery_evidence_owner &&
        !m.read_only &&
        m.state == 1 &&
        m.physical_filespace_id == 0 &&
        m.lifecycle_generation == 1 &&
        m.filespace_manifest_generation == 1 &&
        m.catalog_manifest_format_version == 1 &&
        m.resource_seed_manifest_format_version == 1 &&
        m.registered_txn == 1 &&
        m.last_lifecycle_transaction == 1 &&
        m.uuid_source == 1 &&
        m.header_database_uuid_match_required &&
        m.header_filespace_uuid_match_required &&
        m.startup_state_coupled &&
        m.page_header_coupled &&
        m.open_validate_header &&
        m.attach_admission_validate_header &&
        m.transaction_admission_validate_filespace &&
        m.maintenance_validate_header &&
        m.verify_repair_validate_header &&
        m.shutdown_validate_header &&
        m.recovery_validate_header &&
        m.drop_requires_database_lifecycle &&
        m.quarantine_on_ambiguous &&
        m.state_change_evidence_before_success &&
        m.mga_visibility_required &&
        m.path_is_locator_not_identity &&
        m.duplicate_identity_refusal &&
        m.stale_identity_refusal &&
        m.creator_transaction_number == 1;
    if (!primary_manifest) {
      return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-MANIFEST-FIELD-MISMATCH",
                            "storage.database_lifecycle.filespace_manifest_field_mismatch",
                            path, "primary_manifest");
    }
  }
  if (active_primary_count != 1) {
    return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-ACTIVE-PRIMARY-COUNT-INVALID",
                          "storage.database_lifecycle.filespace_active_primary_count_invalid",
                          path, std::to_string(active_primary_count));
  }
  if (first_filespace_count != 1) {
    return LifecycleError("SB-DB-LIFECYCLE-FIRST-FILESPACE-MANIFEST-MISSING",
                          "storage.database_lifecycle.first_filespace_manifest_missing",
                          path, "first_filespace_identity_count");
  }
  u32 primary_storage_count = 0;
  for (const auto& record : storage_records) {
    const auto decoded = scratchbird::core::catalog::DecodeCatalogStorageRecord(record.payload);
    if (!decoded.ok() || database_object.is_nil() ||
        record.header.parent_uuid.kind != UuidKind::object ||
        record.header.parent_uuid.value != database_object ||
        !filespaces.contains(decoded.record->filespace_uuid.value)) {
      return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-MANIFEST-FIELD-MISMATCH",
          "storage.database_lifecycle.filespace_manifest_field_mismatch", path, "storage_filespace_binding");
    }
    if (decoded.record->filespace_uuid.value == first_filespace_uuid.value) {
      ++primary_storage_count;
      if (decoded.record->page_size != page_size || decoded.record->creator_transaction_number != 1) {
        return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-MANIFEST-FIELD-MISMATCH",
            "storage.database_lifecycle.filespace_manifest_field_mismatch", path, "primary_storage_profile");
      }
    }
  }
  if (primary_storage_count != 1) {
    return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-MANIFEST-FIELD-MISMATCH",
        "storage.database_lifecycle.filespace_manifest_field_mismatch", path, "primary_storage_descriptor_count");
  }
  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

bool LocalizedPayloadMatchesParent(const CatalogTypedRecord& record) {
  const auto& parent = record.header.parent_uuid;
  if (record.header.kind == CatalogRecordKind::localized_name) {
    const auto decoded = scratchbird::core::catalog::DecodeCatalogLocalizedName(record.payload);
    return decoded.ok() && decoded.record->target_object_uuid.kind == parent.kind &&
        decoded.record->target_object_uuid.value == parent.value;
  }
  if (record.header.kind == CatalogRecordKind::localized_comment) {
    const auto decoded = scratchbird::core::catalog::DecodeCatalogLocalizedComment(record.payload);
    return decoded.ok() && decoded.record->target_object_uuid.kind == parent.kind &&
        decoded.record->target_object_uuid.value == parent.value;
  }
  return false;
}

DatabaseLifecycleResult ValidateCatalogMigrationEvidence(const std::vector<CatalogPageRow>& rows,
                                                         const TypedUuid& database_uuid,
                                                         const TypedUuid& first_filespace_uuid,
                                                         const std::string& migration_plan_id,
                                                         const std::string& path) {
  DatabaseCatalogMigrationEvidence evidence;
  std::vector<CatalogTypedRecord> graph_records;
  evidence.database_catalog_record_count = 0;
  evidence.active_primary_filespace_record_count = 0;
  evidence.database_uuid_matches_header = false;
  evidence.filespace_uuid_matches_startup = false;
  evidence.migration_plan_id = migration_plan_id;

  bool saw_resource_seed_manifest = false;

  for (const CatalogPageRow& row : rows) {
    if (row.kind == CatalogPageRowKind::resource_seed_pack) {
      const auto fields = ParseKeyValuePayload(row.payload);
      evidence.resource_seed_manifest_format_version =
          ParseU32Field(fields, "resource_seed_manifest_format_version");
      saw_resource_seed_manifest = true;
      continue;
    }
    if (row.kind != CatalogPageRowKind::typed_catalog_record) {
      continue;
    }
    const auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok()) {
      return PropagateDiagnostic(decoded.status, decoded.diagnostic);
    }
    graph_records.push_back(decoded.record);
    if (decoded.record.header.kind == CatalogRecordKind::schema &&
        !scratchbird::core::catalog::CatalogSchemaPayloadMatchesHeader(decoded.record)) {
      return LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing", path, "schema_binary_payload_or_header_invalid");
    }
    if (decoded.record.header.kind == CatalogRecordKind::localized_name ||
        decoded.record.header.kind == CatalogRecordKind::localized_comment) {
      if (!LocalizedPayloadMatchesParent(decoded.record)) {
        return LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
                              "catalog.record_codec.fields_missing", path,
                              "localized_binary_payload_or_parent_invalid");
      }
      continue;
    }
    if (decoded.record.header.kind == CatalogRecordKind::database) {
      const auto payload = scratchbird::core::catalog::DecodeCatalogDatabaseRecord(decoded.record.payload);
      if (!payload.ok()) {
        return LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
                              "catalog.record_codec.fields_missing", path,
                              "database_binary_payload_invalid");
      }
      ++evidence.database_catalog_record_count;
      evidence.database_uuid_matches_header = payload.record->database_uuid.kind == database_uuid.kind &&
          payload.record->database_uuid.value == database_uuid.value;
      evidence.database_catalog_manifest_format_version =
          static_cast<u32>(payload.record->catalog_manifest_format_version);
    } else if (decoded.record.header.kind == CatalogRecordKind::filespace) {
      const auto payload = scratchbird::core::catalog::DecodeCatalogFilespaceRecord(decoded.record.payload);
      if (!payload.ok()) {
        return LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
                              "catalog.record_codec.fields_missing", path,
                              "filespace_binary_payload_invalid");
      }
      const auto& manifest = *payload.record;
      if (manifest.filespace_role == 1) ++evidence.active_primary_filespace_record_count;
      if (manifest.database_uuid.kind == database_uuid.kind &&
          manifest.database_uuid.value == database_uuid.value &&
          manifest.filespace_uuid.kind == first_filespace_uuid.kind &&
          manifest.filespace_uuid.value == first_filespace_uuid.value) {
        evidence.filespace_uuid_matches_startup = true;
        evidence.filespace_catalog_manifest_format_version =
            static_cast<u32>(manifest.catalog_manifest_format_version);
        evidence.filespace_resource_seed_manifest_format_version =
            static_cast<u32>(manifest.resource_seed_manifest_format_version);
      }
    }
  }

  if (!saw_resource_seed_manifest) {
    evidence.resource_seed_manifest_format_version = 0;
  }

  if (!scratchbird::core::catalog::ValidateCatalogSchemaGraph(graph_records)) {
    return LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", path, "schema_binary_parent_graph_invalid");
  }
  if (!scratchbird::core::catalog::ValidateCatalogResourceGraph(graph_records)) {
    return LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", path, "resource_binary_payload_or_graph_invalid");
  }
  const auto classified = ClassifyDatabaseCatalogMigrationEvidence(evidence);
  if (!classified.ok()) {
    DatabaseLifecycleResult result;
    result.status = classified.status;
    result.state.phase = DatabaseLifecyclePhase::failed;
    result.state.path = path;
    result.state.database_open_compatibility_class = classified.compatibility_class;
    result.diagnostic = classified.diagnostic;
    if (!result.diagnostic.arguments.empty()) {
      result.diagnostic.arguments.push_back({"path", path});
    }
    return result;
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

scratchbird::storage::page::ManagedPageHeaderResult BuildInitialPageHeader(
    const PageManagerContext& context, PageType page_type, u64 page_number,
    u64 creation_unix_epoch_millis) {
  const auto generated = GenerateEngineIdentityV7(UuidKind::page, creation_unix_epoch_millis + page_number);
  if (!generated.ok()) {
    scratchbird::storage::page::ManagedPageHeaderResult result;
    result.status = generated.status;
    result.diagnostic = generated.diagnostic;
    return result;
  }
  ManagedPageHeaderRequest request;
  request.context = context;
  request.page_type = page_type;
  request.page_number = page_number;
  request.page_uuid = generated.value;
  request.page_generation = 1;
  return BuildManagedPageHeader(request);
}

DatabaseLifecycleResult WriteInitialPageHeader(FileDevice* device,
                                               const PageManagerContext& context,
                                               PageType page_type,
                                               u64 page_number,
                                               u64 creation_unix_epoch_millis);

std::string EscapeField(std::string value) {
  for (char& ch : value) {
    if (ch == '\n' || ch == '\r' || ch == '|') {
      ch = ' ';
    }
  }
  return value;
}

std::string KeyValuePayload(const std::vector<std::pair<std::string, std::string>>& fields) {
  std::string result;
  for (const auto& field : fields) {
    result += field.first;
    result += '=';
    result += EscapeField(field.second);
    result += '\n';
  }
  return result;
}

std::map<std::string, std::string> ParseKeyValuePayload(const std::string& payload) {
  std::map<std::string, std::string> result;
  std::stringstream stream(payload);
  std::string line;
  while (std::getline(stream, line)) {
    std::stringstream tokens(line);
    std::string token;
    while (tokens >> token) {
      const std::size_t split = token.find('=');
      if (split == std::string::npos) {
        continue;
      }
      result[token.substr(0, split)] = token.substr(split + 1);
    }
  }
  return result;
}

struct DirtyManifestOpenClassification {
  Status status;
  DirtyObjectManifest manifest;
  DirtyManifestRecoveryResult recovery;
  DiagnosticRecord diagnostic;
  bool manifest_present = false;
  bool recovery_evidence_required = false;

  bool ok() const {
    return status.ok();
  }
};

std::string DirtyManifestPathForDatabase(const std::string& database_path) {
  return database_path + ".dirty.manifest";
}

std::string DirtyRecoveryEvidencePathForDatabase(const std::string& database_path) {
  return database_path + ".recovery.evidence";
}

DirtyManifestOpenClassification DirtyManifestClassificationOk() {
  DirtyManifestOpenClassification result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DirtyManifestOpenClassification DirtyManifestClassificationError(Status status,
                                                                 DiagnosticRecord diagnostic) {
  DirtyManifestOpenClassification result;
  result.status = status;
  result.diagnostic = std::move(diagnostic);
  return result;
}

DirtyManifestOpenClassification ClassifyDirtyManifestSidecarForOpen(const std::string& database_path,
                                                                    const StartupStateRecord& startup_state) {
  if (!startup_state.startup_dirty) {
    return DirtyManifestClassificationOk();
  }

  const std::string manifest_path = DirtyManifestPathForDatabase(database_path);
  std::error_code stat_error;
  if (!std::filesystem::exists(manifest_path, stat_error)) {
    return DirtyManifestClassificationOk();
  }
  if (stat_error || !std::filesystem::is_regular_file(manifest_path, stat_error)) {
    return DirtyManifestClassificationError(
        DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
                                        "SB-DB-LIFECYCLE-DIRTY-MANIFEST-UNREADABLE",
                                        "storage.database_lifecycle.dirty_manifest_unreadable",
                                        database_path,
                                        manifest_path));
  }

  std::ifstream input(manifest_path, std::ios::binary);
  if (!input) {
    return DirtyManifestClassificationError(
        DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
                                        "SB-DB-LIFECYCLE-DIRTY-MANIFEST-UNREADABLE",
                                        "storage.database_lifecycle.dirty_manifest_unreadable",
                                        database_path,
                                        manifest_path));
  }
  const std::string serialized((std::istreambuf_iterator<char>(input)),
                               std::istreambuf_iterator<char>());
  const auto parsed = ParseDirtyObjectManifest(serialized);
  if (!parsed.ok()) {
    return DirtyManifestClassificationError(parsed.status, parsed.diagnostic);
  }
  const auto recovery = ClassifyDirtyObjectManifestForRecovery(parsed.manifest);
  if (!recovery.ok()) {
    return DirtyManifestClassificationError(recovery.status, recovery.diagnostic);
  }
  if (parsed.manifest.checkpoint_generation > startup_state.checkpoint_generation) {
    return DirtyManifestClassificationError(
        DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
                                        "SB-DB-LIFECYCLE-RECOVERY-UNPROVEN-MANIFEST",
                                        "storage.database_lifecycle.recovery_unproven_manifest",
                                        database_path,
                                        manifest_path));
  }
  if (recovery.quarantine_required) {
    return DirtyManifestClassificationError(
        DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
                                        "SB-DB-LIFECYCLE-RECOVERY-QUARANTINE-REQUIRED",
                                        "storage.database_lifecycle.recovery_quarantine_required",
                                        database_path,
                                        manifest_path));
  }

  DirtyManifestOpenClassification result;
  result.status = DatabaseLifecycleOkStatus();
  result.manifest_present = true;
  result.recovery_evidence_required = recovery.rebuild_by_scan_required ||
                                      !recovery.classifications.empty();
  result.manifest = parsed.manifest;
  result.recovery = recovery;
  return result;
}

u64 StableRecoveryTextChecksum(const std::string& value) {
  u64 checksum = 1469598103934665603ull;
  for (unsigned char c : value) {
    checksum ^= static_cast<u64>(c);
    checksum *= 1099511628211ull;
  }
  return checksum;
}

DirtyObjectKind DirtyObjectKindForPageType(PageType page_type) {
  switch (page_type) {
    case PageType::database_header:
      return DirtyObjectKind::database_header;
    case PageType::system_state:
      return DirtyObjectKind::startup_state;
    case PageType::transaction_inventory:
      return DirtyObjectKind::transaction_inventory;
    case PageType::catalog:
      return DirtyObjectKind::catalog_page;
    case PageType::allocation_map:
      return DirtyObjectKind::allocation_map;
    case PageType::row_data:
      return DirtyObjectKind::row_data_page;
    case PageType::index_btree:
    case PageType::index_btree_root:
    case PageType::index_btree_branch:
    case PageType::index_btree_leaf:
    case PageType::index_btree_posting:
    case PageType::index_hash:
    case PageType::index_bitmap:
    case PageType::index_summary:
    case PageType::index_inverted:
    case PageType::index_spatial:
    case PageType::index_vector:
    case PageType::index_graph:
    case PageType::index_temporary:
    case PageType::index_statistics:
    case PageType::index_special_root:
      return DirtyObjectKind::index_page;
    case PageType::metrics:
      return DirtyObjectKind::metric_history;
    case PageType::filespace_directory:
      return DirtyObjectKind::filespace_header;
    default:
      return DirtyObjectKind::unknown;
  }
}

DatabaseLifecycleResult EmitDirtyManifestForCheckpoint(const std::string& database_path,
                                                       const StartupStateRecord& startup_state,
                                                       const std::vector<PageCacheEntry>& entries) {
  const u64 local_transaction_id = startup_state.clean_shutdown_local_transaction_id != 0
      ? startup_state.clean_shutdown_local_transaction_id
      : startup_state.last_lifecycle_local_transaction_id;
  if (database_path.empty() || startup_state.checkpoint_generation == 0 || local_transaction_id == 0) {
    return LifecycleError("SB-DB-LIFECYCLE-DIRTY-MANIFEST-EVIDENCE-MISSING",
                          "storage.database_lifecycle.dirty_manifest_evidence_missing",
                          database_path);
  }

  DirtyObjectManifest manifest;
  manifest.format_version = kDirtyObjectManifestFormatVersion;
  manifest.checkpoint_generation = startup_state.checkpoint_generation;
  manifest.completed = true;
  manifest.classification_only = true;

  for (const auto& page : entries) {
    DirtyObjectManifestEntry entry;
    entry.kind = DirtyObjectKindForPageType(page.page_type);
    if (entry.kind == DirtyObjectKind::unknown) {
      continue;
    }
    entry.object_uuid = page.page_uuid;
    entry.page_number = page.page_number;
    entry.page_generation = page.page_generation;
    const std::string object_material =
        std::to_string(page.page_number) + ":" +
        std::to_string(page.page_generation) + ":" +
        std::to_string(static_cast<u32>(page.page_type)) + ":" +
        std::string(reinterpret_cast<const char*>(page.page_uuid.value.bytes.data()), 16);
    entry.object_checksum = StableRecoveryTextChecksum(object_material);
    entry.local_transaction_id = local_transaction_id;
    entry.operation_envelope_checksum = StableRecoveryTextChecksum(
        "checkpoint:" + std::to_string(startup_state.checkpoint_generation) +
        ":page:" + std::to_string(page.page_number) +
        ":tx:" + std::to_string(local_transaction_id));
    entry.transaction_evidence_checksum = StableRecoveryTextChecksum(
        "transaction_inventory:" + std::to_string(local_transaction_id) +
        ":lifecycle:" + std::to_string(startup_state.lifecycle_generation));
    entry.dirty = true;
    entry.authoritative = true;
    manifest.entries.push_back(std::move(entry));
  }

  const auto built = BuildDirtyObjectManifest(manifest);
  if (!built.ok()) {
    return PropagateDiagnostic(built.status, built.diagnostic);
  }
  std::ofstream output(DirtyManifestPathForDatabase(database_path), std::ios::binary | std::ios::trunc);
  if (!output) {
    return LifecycleError("SB-DB-LIFECYCLE-DIRTY-MANIFEST-WRITE-FAILED",
                          "storage.database_lifecycle.dirty_manifest_write_failed",
                          database_path);
  }
  output << built.serialized;
  output.flush();
  if (!output) {
    return LifecycleError("SB-DB-LIFECYCLE-DIRTY-MANIFEST-WRITE-FAILED",
                          "storage.database_lifecycle.dirty_manifest_write_failed",
                          database_path);
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult PersistDirtyManifestRecoveryEvidenceForOpen(
    const std::string& database_path,
    const DirtyManifestOpenClassification& dirty_manifest) {
  if (!dirty_manifest.manifest_present || !dirty_manifest.recovery_evidence_required) {
    DatabaseLifecycleResult result;
    result.status = DatabaseLifecycleOkStatus();
    return result;
  }
  const auto recovery_run_uuid = GenerateEngineIdentityV7(UuidKind::object, CurrentUnixEpochMillis());
  if (!recovery_run_uuid.ok()) {
    return PropagateDiagnostic(recovery_run_uuid.status, recovery_run_uuid.diagnostic);
  }
  const auto evidence = PersistDirtyManifestRecoveryRunEvidence(
      DirtyRecoveryEvidencePathForDatabase(database_path),
      dirty_manifest.manifest,
      dirty_manifest.recovery,
      recovery_run_uuid.value);
  if (!evidence.ok()) {
    return PropagateDiagnostic(evidence.status, evidence.diagnostic);
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

u32 ParseU32Field(const std::map<std::string, std::string>& fields, const std::string& key) {
  const auto found = fields.find(key);
  if (found == fields.end()) {
    return 0;
  }
  return static_cast<u32>(std::strtoul(found->second.c_str(), nullptr, 10));
}

u64 ParseU64Field(const std::map<std::string, std::string>& fields, const std::string& key) {
  const auto found = fields.find(key);
  if (found == fields.end()) {
    return 0;
  }
  return static_cast<u64>(std::strtoull(found->second.c_str(), nullptr, 10));
}

ResourceSeedFamily ParseResourceFamilyName(const std::string& value) {
  for (ResourceSeedFamily family : {ResourceSeedFamily::charset,
                                    ResourceSeedFamily::charset_mapping,
                                    ResourceSeedFamily::charset_mapping_schema,
                                    ResourceSeedFamily::collation,
                                    ResourceSeedFamily::locale,
                                    ResourceSeedFamily::uca,
                                    ResourceSeedFamily::uca_manifest,
                                    ResourceSeedFamily::i18n_version,
                                    ResourceSeedFamily::timezone_version,
                                    ResourceSeedFamily::timezone_source,
                                    ResourceSeedFamily::timezone_tables,
                                    ResourceSeedFamily::timezone_leaps,
                                    ResourceSeedFamily::timezone_archives}) {
    if (value == ResourceSeedFamilyName(family)) {
      return family;
    }
  }
  return ResourceSeedFamily::unknown;
}

CatalogPageRow Row(CatalogPageRowKind kind, u32 ordinal, std::string payload) {
  CatalogPageRow row;
  row.kind = kind;
  row.ordinal = ordinal;
  row.payload = std::move(payload);
  return row;
}

std::string JoinStrings(const std::vector<std::string>& values, const char* separator = ",") {
  std::string joined;
  bool first = true;
  for (const auto& value : values) {
    if (!first) {
      joined += separator;
    }
    joined += value;
    first = false;
  }
  return joined;
}

std::vector<std::string> SplitStrings(const std::string& value,
                                      char separator = ',') {
  std::vector<std::string> values;
  std::stringstream stream(value);
  std::string item;
  while (std::getline(stream, item, separator)) {
    if (!item.empty()) {
      values.push_back(std::move(item));
    }
  }
  return values;
}

std::string HexEncodeCatalogText(std::string_view value) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string encoded;
  encoded.reserve(value.size() * 2);
  for (const unsigned char ch : value) {
    encoded.push_back(kHex[(ch >> 4u) & 0x0fu]);
    encoded.push_back(kHex[ch & 0x0fu]);
  }
  return encoded;
}

std::string HexDecodeCatalogText(std::string_view value) {
  auto nibble = [](char ch) -> int {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
  };
  if ((value.size() % 2) != 0) return {};
  std::string decoded;
  decoded.reserve(value.size() / 2);
  for (std::size_t offset = 0; offset < value.size(); offset += 2) {
    const int high = nibble(value[offset]);
    const int low = nibble(value[offset + 1]);
    if (high < 0 || low < 0) return {};
    decoded.push_back(static_cast<char>((high << 4) | low));
  }
  return decoded;
}

std::string JoinHexEncodedCatalogStrings(const std::vector<std::string>& values) {
  std::vector<std::string> encoded;
  encoded.reserve(values.size());
  for (const auto& value : values) {
    encoded.push_back(HexEncodeCatalogText(value));
  }
  return JoinStrings(encoded);
}

std::vector<std::string> SplitHexEncodedCatalogStrings(const std::string& value) {
  std::vector<std::string> decoded;
  for (const auto& item : SplitStrings(value)) {
    decoded.push_back(HexDecodeCatalogText(item));
  }
  return decoded;
}

struct CatalogRowsBuildResult {
  Status status;
  std::vector<CatalogPageRow> rows;
  TypedUuid bootstrap_principal_uuid;
  TypedUuid bootstrap_sysarch_role_uuid;
  TypedUuid bootstrap_membership_uuid;
  TypedUuid internal_service_principal_uuid;
  std::vector<TypedUuid> internal_principal_uuids;
  // Create-time only: each pack agent type's principal, so the agent policy
  // records written later in the same create can be linked to it by UUID.
  std::vector<std::pair<std::string, TypedUuid>> agent_principals;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

struct DatabaseCatalogSummaryResult {
  Status status;
  u32 typed_record_count = 0;
  std::vector<std::string> typed_record_kinds;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

CatalogRowsBuildResult CatalogRowsBuildError(Status status, DiagnosticRecord diagnostic) {
  CatalogRowsBuildResult result;
  result.status = status;
  result.diagnostic = std::move(diagnostic);
  return result;
}

DatabaseCatalogSummaryResult DatabaseCatalogSummaryError(Status status, DiagnosticRecord diagnostic) {
  DatabaseCatalogSummaryResult result;
  result.status = status;
  result.diagnostic = std::move(diagnostic);
  return result;
}

struct PolicyProviderSeed {
  Uuid provider_uuid;
  scratchbird::core::catalog::BootstrapProviderFamily family=
      static_cast<scratchbird::core::catalog::BootstrapProviderFamily>(0);
  scratchbird::core::catalog::BootstrapProviderAuthority authority=
      static_cast<scratchbird::core::catalog::BootstrapProviderAuthority>(0);
  std::optional<scratchbird::core::catalog::BootstrapVerifierPolicy> verifier_policy;
  bool enabled_by_default = false;
  bool external_provider = false;
};

struct PolicyRoleSeed {
  Uuid role_uuid;
  std::string role_code;
  std::string description;
  std::string default_assignment;
};

struct PolicyGroupSeed {
  Uuid group_uuid;
  std::string group_code;
  std::string description;
};

struct PolicyGroupMembershipSeed {
  Uuid member_uuid;
  std::string member_kind;
  Uuid parent_uuid;
  std::string parent_kind;
};

struct PolicyGrantSeed {
  Uuid grant_uuid;
  Uuid subject_uuid;
  std::string subject_kind;
  std::optional<Uuid> target_uuid;
  std::string right;
  std::string effect;
};

// Agent authority declared by the configuration policy files.
//
// Keyed by agent TYPE ID, not by a pre-declared uuid: an agent principal's uuid
// is generated during create (GenerateEngineIdentityV7), so the pack cannot
// reference it in advance the way grants.json references fixed role uuids.
// Create resolves type id -> the principal it just provisioned.
struct PolicyAgentAuthoritySeed {
  std::string agent_type_id;
  std::string authority_class;
  std::string deployment;
  std::vector<std::string> rights;
};

// One agent type and the task-group role its principal is a member of
// (appendix-agent-security-roles.md, accepted 2026-10-29). L1 readers map to
// the group's READ role, which carries no write of any kind; L2-L4 map to its
// WRITE role. The role is a pack role, so its uuid is fixed in the pack.
struct PolicyAgentTypeSeed {
  std::string agent_type_id;
  std::string runtime_layer;
  std::string task_group;
  Uuid role_uuid;
};

struct PolicyProfileSeed {
  Uuid profile_uuid;
  // 3b: constants, mapped from the pack's text at import.
  scratchbird::core::catalog::BootstrapPolicyArea area{};
  scratchbird::core::catalog::BootstrapPolicyMode mode{};
};

struct PolicyDefaultSeed {
  std::string policy_key;
  std::string default_profile;
  std::string state;
  std::string override_class;
  std::string required_properties;
};

struct PolicyMemoryConfigurationSeed {
  scratchbird::core::catalog::CatalogMemoryConfiguration values;
  std::array<char,768> labels{};
  std::array<std::size_t,3> lengths{};
  // 3b: the record carries no text; the import's policy_name is kept here only
  // as the configuration's reference name (names table). Do not retain
  // self-referential views across package moves/copies.
  scratchbird::core::catalog::CatalogMemoryConfiguration Borrow() const {return values;}
  std::string ReferenceName() const {return std::string(labels.data()+lengths[0],lengths[1]);}
};

struct LoadedPolicySeedPack {
  PolicySeedPackCatalogImage image;
  std::vector<PolicyProviderSeed> providers;
  std::vector<PolicyRoleSeed> roles;
  std::vector<PolicyGroupSeed> groups;
  std::vector<PolicyGroupMembershipSeed> memberships;
  std::vector<PolicyGrantSeed> grants;
  std::vector<PolicyProfileSeed> profiles;
  std::vector<PolicyDefaultSeed> default_policies;
  std::optional<PolicyMemoryConfigurationSeed> memory_configuration;
  // Optional: packs created before agent authority was declared carry none, and
  // such a pack must still load. Empty means "no agent authority declared",
  // which leaves agent principals at the minimal grant they get today rather
  // than failing the create.
  std::vector<PolicyAgentAuthoritySeed> agent_authority;
  // Present whenever agent_authority is: every non-cluster agent type and its
  // task-group role.
  std::vector<PolicyAgentTypeSeed> agent_types;
  // SB_NATIVE_POLICY_FAMILY_SEEDS: present when the pack declares the four
  // native policy family files; absent for a pack that declares none.
  std::optional<NativePolicyFamilySeeds> native_families;
};

struct PolicyPackLoadResult {
  Status status;
  LoadedPolicySeedPack pack;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

PolicyPackLoadResult PolicyPackLoadError(std::string diagnostic_code,
                                         std::string detail) {
  PolicyPackLoadResult result;
  result.status = DatabaseLifecycleErrorStatus();
  result.diagnostic = MakeDatabaseLifecycleDiagnostic(result.status,
                                                      std::move(diagnostic_code),
                                                      "storage.database_lifecycle.policy_pack_invalid",
                                                      {},
                                                      std::move(detail));
  return result;
}

PolicyPackLoadResult PolicyPackLoadOk(LoadedPolicySeedPack pack) {
  PolicyPackLoadResult result;
  result.status = DatabaseLifecycleOkStatus();
  result.pack = std::move(pack);
  return result;
}

std::string ReadTextFileOrEmpty(const std::filesystem::path& path, bool* ok) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    *ok = false;
    return {};
  }
  *ok = true;
  // SB_POLICY_PACK_READ_CHUNKED (2026-12-22). OLD: std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()) (one streambuf call and
  // one append per BYTE: 6.08% of the policy-assemble instruction count, 3,173 pack-file reads, 120 per database create). NEW: the same bytes, taken from
  // the same streambuf in 64 KiB chunks until it stops yielding (EOF or a read error, exactly where the iterator stopped). The language (bytes) and the
  // `ok` contract (false only when the file does not open; a directory opens and reads as empty) are unchanged.
  std::string text;
  char chunk[1 << 16];
  std::streambuf* const buffer = input.rdbuf();
  for (;;) {
    const std::streamsize got = buffer->sgetn(chunk, static_cast<std::streamsize>(sizeof chunk));
    if (got <= 0) break;
    text.append(chunk, static_cast<std::size_t>(got));
  }
  return text;
}

std::string HexDigest(const unsigned char* digest, std::size_t size) {
  std::ostringstream stream;
  stream << std::hex << std::setfill('0');
  for (std::size_t i = 0; i < size; ++i) {
    stream << std::setw(2) << static_cast<unsigned int>(digest[i]);
  }
  return stream.str();
}

std::string Sha256Hex(const std::string& payload) {
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char*>(payload.data()), payload.size(), digest);
  return HexDigest(digest, SHA256_DIGEST_LENGTH);
}

std::string CanonicalPolicyPackHashPayload(const std::string& payload) {
  std::string canonical;
  canonical.reserve(payload.size());
  for (std::size_t i = 0; i < payload.size(); ++i) {
    if (payload[i] == '\r') {
      if (i + 1 < payload.size() && payload[i + 1] == '\n') {
        ++i;
      }
      canonical.push_back('\n');
      continue;
    }
    canonical.push_back(payload[i]);
  }
  return canonical;
}

bool IsSafePackRelativePath(const std::string& rel_path) {
  if (rel_path.empty()) {
    return false;
  }
  const std::filesystem::path path(rel_path);
  if (path.is_absolute()) {
    return false;
  }
  for (const auto& part : path) {
    if (part == "..") {
      return false;
    }
  }
  return true;
}

// ---- policy-pack field scanners --------------------------------------------------------------------------------
// The pack readers below used to build a std::regex per field per object ("key" \s* : \s* value). Compiling a
// std::regex costs far more than the match; a policy-pack load runs hundreds of these per load, and the loader runs once
// per create/assemble. These scanners accept exactly the language the regexes accepted (leftmost match, ECMAScript \s =
// space \t \n \v \f \r) without compiling anything and without heap allocation beyond the returned value. A key that is
// not a plain [A-Za-z0-9_] word (none is passed today) is routed to the original regex path so the pattern text keeps
// its old meaning for any such caller.
bool IsPolicyJsonSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

bool IsPlainPolicyJsonKey(const std::string& key) {
  for (const char c : key) {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

// Next occurrence of "key" \s* : at or after `from`. On success *token_at is the opening quote, *colon_end the
// position just past the colon.
bool NextPolicyJsonKeyColon(const std::string& object, const std::string& token, std::size_t from,
                            std::size_t* token_at, std::size_t* colon_end) {
  for (std::size_t at = object.find(token, from); at != std::string::npos; at = object.find(token, at + 1)) {
    std::size_t cursor = at + token.size();
    while (cursor < object.size() && IsPolicyJsonSpace(object[cursor])) ++cursor;
    if (cursor < object.size() && object[cursor] == ':') {
      *token_at = at;
      *colon_end = cursor + 1;
      return true;
    }
  }
  return false;
}

std::size_t SkipPolicyJsonSpace(const std::string& object, std::size_t cursor) {
  while (cursor < object.size() && IsPolicyJsonSpace(object[cursor])) ++cursor;
  return cursor;
}

// Calls `value_at(value_begin)` for each "key" \s* : \s* candidate in order until it returns true (the regex
// engine's retry at the next start position when the value does not match).
template <typename ValueAt>
bool ScanPolicyJsonKeyValue(const std::string& object, const std::string& key, ValueAt value_at) {
  const std::string token = "\"" + key + "\"";
  std::size_t from = 0, token_at = 0, colon_end = 0;
  while (NextPolicyJsonKeyColon(object, token, from, &token_at, &colon_end)) {
    if (value_at(SkipPolicyJsonSpace(object, colon_end))) return true;
    from = token_at + 1;
  }
  return false;
}

bool ExtractStringFieldRegex(const std::string& object, const std::string& key, std::string* value) {
  const std::regex pattern("\"" + key + "\"\\s*:\\s*\"([^\"]*)\"");
  std::smatch match;
  if (!std::regex_search(object, match, pattern)) {
    return false;
  }
  *value = match[1].str();
  return true;
}

bool ExtractStringField(const std::string& object, const std::string& key, std::string* value) {
  if (!IsPlainPolicyJsonKey(key)) return ExtractStringFieldRegex(object, key, value);
  return ScanPolicyJsonKeyValue(object, key, [&](std::size_t at) {
    if (at >= object.size() || object[at] != '"') return false;
    const auto close = object.find('"', at + 1);
    if (close == std::string::npos) return false;
    value->assign(object, at + 1, close - at - 1);
    return true;
  });
}

// Optional is not synonymous with malformed. Reject duplicate keys and present
// non-string values rather than silently converting either into absence.
bool ExtractOptionalStringFieldRegex(const std::string& object, const std::string& key,
                                     std::string* value) {
  const std::regex key_pattern("\"" + key + "\"\\s*:");
  const auto first = std::sregex_iterator(object.begin(), object.end(), key_pattern);
  if (first == std::sregex_iterator()) { value->clear(); return true; }
  auto next = first;
  if (++next != std::sregex_iterator()) return false;
  return ExtractStringField(object, key, value);
}

bool ExtractOptionalStringField(const std::string& object, const std::string& key,
                                std::string* value) {
  if (!IsPlainPolicyJsonKey(key)) return ExtractOptionalStringFieldRegex(object, key, value);
  const std::string token = "\"" + key + "\"";
  std::size_t token_at = 0, colon_end = 0;
  if (!NextPolicyJsonKeyColon(object, token, 0, &token_at, &colon_end)) { value->clear(); return true; }
  std::size_t second_at = 0, second_end = 0;
  if (NextPolicyJsonKeyColon(object, token, colon_end, &second_at, &second_end)) return false;
  return ExtractStringField(object, key, value);
}

bool ExtractU32FieldRegex(const std::string& object, const std::string& key, u32* value) {
  const std::regex pattern("\"" + key + "\"\\s*:\\s*([0-9]+)");
  std::smatch match;
  if (!std::regex_search(object, match, pattern)) {
    return false;
  }
  *value = static_cast<u32>(std::stoul(match[1].str()));
  return true;
}

// The decimal digit run starting at `at`; empty when there is none.
std::string PolicyJsonDigitRun(const std::string& object, std::size_t at) {
  std::size_t end = at;
  while (end < object.size() && object[end] >= '0' && object[end] <= '9') ++end;
  return object.substr(at, end - at);
}

bool ExtractU32Field(const std::string& object, const std::string& key, u32* value) {
  if (!IsPlainPolicyJsonKey(key)) return ExtractU32FieldRegex(object, key, value);
  std::string digits;
  const bool found = ScanPolicyJsonKeyValue(object, key, [&](std::size_t at) {
    digits = PolicyJsonDigitRun(object, at);
    return !digits.empty();
  });
  if (!found) return false;
  *value = static_cast<u32>(std::stoul(digits));
  return true;
}

bool ExtractBoolFieldRegex(const std::string& object, const std::string& key, bool* value) {
  const std::regex pattern("\"" + key + "\"\\s*:\\s*(true|false)");
  std::smatch match;
  if (!std::regex_search(object, match, pattern)) {
    return false;
  }
  *value = match[1].str() == "true";
  return true;
}

bool ExtractBoolField(const std::string& object, const std::string& key, bool* value) {
  if (!IsPlainPolicyJsonKey(key)) return ExtractBoolFieldRegex(object, key, value);
  bool parsed = false;
  const bool found = ScanPolicyJsonKeyValue(object, key, [&](std::size_t at) {
    if (object.compare(at, 4, "true") == 0) { parsed = true; return true; }
    if (object.compare(at, 5, "false") == 0) { parsed = false; return true; }
    return false;
  });
  if (!found) return false;
  *value = parsed;
  return true;
}

bool ExtractU64FieldRegex(const std::string& object, const std::string& key, u64* value) {
  const std::regex pattern("\"" + key + "\"\\s*:\\s*([0-9]+)");
  std::smatch match;
  if (!std::regex_search(object, match, pattern) || match[1].length() > 20) return false;
  try {
    std::size_t used = 0;
    const auto parsed = std::stoull(match[1].str(), &used, 10);
    if (used != static_cast<std::size_t>(match[1].length())) return false;
    *value = parsed;
    return true;
  } catch (...) {
    return false;
  }
}

bool ExtractU64Field(const std::string& object, const std::string& key, u64* value) {
  if (!IsPlainPolicyJsonKey(key)) return ExtractU64FieldRegex(object, key, value);
  std::string digits;
  const bool found = ScanPolicyJsonKeyValue(object, key, [&](std::size_t at) {
    digits = PolicyJsonDigitRun(object, at);
    return !digits.empty();
  });
  if (!found || digits.size() > 20) return false;
  try {
    std::size_t used = 0;
    const auto parsed = std::stoull(digits, &used, 10);
    if (used != digits.size()) return false;
    *value = parsed;
    return true;
  } catch (...) {
    return false;
  }
}

bool ExtractArrayBody(const std::string& text, const std::string& key, std::string* body);

// A JSON array of bit positions 0..63, folded into a mask. An empty array is a
// zero mask; a repeated or out-of-range position refuses.
bool ExtractBitListField(const std::string& object, const std::string& key, u64* mask) {
  std::string body;
  if (!ExtractArrayBody(object, key, &body)) return false;
  u64 out = 0;
  std::size_t at = 0;
  while (at < body.size()) {
    while (at < body.size() && (body[at] == ' ' || body[at] == '\n' || body[at] == '\t' || body[at] == ',')) ++at;
    if (at == body.size()) break;
    std::size_t end = at;
    while (end < body.size() && body[end] >= '0' && body[end] <= '9') ++end;
    if (end == at || end - at > 2) return false;
    const auto bit = std::stoul(body.substr(at, end - at));
    if (bit > 63 || (out & (u64{1} << bit))) return false;
    out |= u64{1} << bit;
    at = end;
  }
  *mask = out;
  return true;
}

bool ExtractArrayBody(const std::string& text, const std::string& key, std::string* body) {
  const std::string token = "\"" + key + "\"";
  const std::size_t key_pos = text.find(token);
  if (key_pos == std::string::npos) {
    return false;
  }
  const std::size_t start = text.find('[', key_pos + token.size());
  if (start == std::string::npos) {
    return false;
  }
  bool in_string = false;
  bool escaped = false;
  int depth = 0;
  std::size_t body_start = std::string::npos;
  for (std::size_t i = start; i < text.size(); ++i) {
    const char ch = text[i];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '"') {
      in_string = true;
      continue;
    }
    if (ch == '[') {
      ++depth;
      if (depth == 1) {
        body_start = i + 1;
      }
      continue;
    }
    if (ch == ']') {
      --depth;
      if (depth == 0 && body_start != std::string::npos) {
        *body = text.substr(body_start, i - body_start);
        return true;
      }
    }
  }
  return false;
}

std::vector<std::string> ExtractStringArrayField(const std::string& text,
                                                 const std::string& key) {
  std::vector<std::string> values;
  std::string body;
  if (!ExtractArrayBody(text, key, &body)) {
    return values;
  }

  bool in_string = false;
  bool escaped = false;
  std::string current;
  for (char ch : body) {
    if (!in_string) {
      if (ch == '"') {
        in_string = true;
        current.clear();
      }
      continue;
    }
    if (escaped) {
      current.push_back(ch);
      escaped = false;
      continue;
    }
    if (ch == '\\') {
      escaped = true;
      continue;
    }
    if (ch == '"') {
      values.push_back(current);
      in_string = false;
      continue;
    }
    current.push_back(ch);
  }
  return values;
}

std::string JoinComma(const std::vector<std::string>& values) {
  std::string joined;
  for (const auto& value : values) {
    if (!joined.empty()) {
      joined.push_back(',');
    }
    joined += value;
  }
  return joined;
}

std::vector<std::string> SplitTopLevelObjects(const std::string& array_body) {
  std::vector<std::string> objects;
  bool in_string = false;
  bool escaped = false;
  int depth = 0;
  std::size_t object_start = std::string::npos;
  for (std::size_t i = 0; i < array_body.size(); ++i) {
    const char ch = array_body[i];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '"') {
      in_string = true;
      continue;
    }
    if (ch == '{') {
      if (depth == 0) {
        object_start = i;
      }
      ++depth;
      continue;
    }
    if (ch == '}') {
      --depth;
      if (depth == 0 && object_start != std::string::npos) {
        objects.push_back(array_body.substr(object_start, i - object_start + 1));
        object_start = std::string::npos;
      }
    }
  }
  return objects;
}

// Configuration import boundary only: no textual identity survives in loaded
// provider/role/group/grant/profile definitions or their relationship indexes.
bool ExtractPolicyIdentity(const std::string& object,const std::string& field,Uuid* out) {
  std::string text;
  if(!ExtractOptionalStringField(object,field,&text)||text.empty())return false;
  const auto parsed=ParseTypedUuid(UuidKind::object,text);
  if(!parsed.ok())return false;
  *out=parsed.value.value;return true;
}

bool ArrayContainsString(const std::string& text,
                         const std::string& array_key,
                         const std::string& value) {
  std::string body;
  if (!ExtractArrayBody(text, array_key, &body)) {
    return false;
  }
  return body.find("\"" + value + "\"") != std::string::npos;
}

bool IsSafePolicyPackId(const std::string& value) {
  if (value.empty() || value.size() > 128) {
    return false;
  }
  for (const char ch : value) {
    const auto uch = static_cast<unsigned char>(ch);
    if (!std::isalnum(uch) && ch != '-' && ch != '_' && ch != '.') {
      return false;
    }
  }
  return value.find("..") == std::string::npos;
}

bool IsSha256Hex(const std::string& value) {
  if (value.size() != 64) {
    return false;
  }
  for (const char ch : value) {
    const auto uch = static_cast<unsigned char>(ch);
    if (!std::isxdigit(uch)) {
      return false;
    }
  }
  return true;
}

// SEARCH_KEY: SB_NATIVE_CREATE_PRINCIPAL_NAMES_UNDER_PACK_PROFILE (owner
// Q135 = 1, 2026-11-14). The principal-name character rule without a length
// cap: non-empty; the first byte an ASCII letter or '_'; every byte an ASCII
// letter, digit, '_', '-' or '.' (so the name is ASCII and its octet and
// scalar counts are equal). Native create (PlanNativeDatabaseCreateImpl,
// AssembleNativeInitialPolicyRecordsImpl) applies only this rule here: the
// name's maximum length is the pack's identifier profile's, checked before
// the open (NativeCreateLifecycle, Q133) and again by key derivation when the
// name row is built. (Was: IsSafeBootstrapPrincipalName, with its
// hand-written `value.size() > 128` cap, on the native path too.)
bool IsSafeBootstrapPrincipalNameCharacters(std::string_view value) {
  if (value.empty()) {
    return false;
  }
  const auto first = static_cast<unsigned char>(value.front());
  if (!std::isalpha(first) && value.front() != '_') {
    return false;
  }
  for (const char ch : value) {
    const auto uch = static_cast<unsigned char>(ch);
    if (!std::isalnum(uch) && ch != '_' && ch != '-' && ch != '.') {
      return false;
    }
  }
  return true;
}

// Q135 (2026-11-14): kept, with its 128-byte cap, ONLY for callers that hold
// no identifier profile: the policy-pack loader's agent_type_id keys (not
// principal names; since Q141 = 1 they have their own rule,
// IsValidPolicyPackAgentTypeIdKey, below), the legacy create paths (ValidateCreateConfig,
// MaterializeBootstrapSecurityRows) and the legacy security-record read
// validator (ValidateBootstrapSecurityRecords). Owner question: whether those
// keep a cap, take the pack's profile, or go with the legacy create (Q93).
// The native create path no longer calls it.
// Update 2026-11-14 (owner Q141 = 1): the remaining callers (legacy create,
// legacy security-record validation) keep it until the legacy create cut
// (Q93).
bool IsSafeBootstrapPrincipalName(std::string_view value) {
  if (value.empty() || value.size() > 128) {
    return false;
  }
  const auto first = static_cast<unsigned char>(value.front());
  if (!std::isalpha(first) && value.front() != '_') {
    return false;
  }
  for (const char ch : value) {
    const auto uch = static_cast<unsigned char>(ch);
    if (!std::isalnum(uch) && ch != '_' && ch != '-' && ch != '.') {
      return false;
    }
  }
  return true;
}

// SEARCH_KEY: SB_POLICY_PACK_AGENT_TYPE_ID_KEY_RULE (owner Q141 = 1,
// 2026-11-14). The policy-pack loader's agent_type_id values are pack KEYS
// (one per agent type, unique in the pack), not principal names a caller
// chooses, so they get their own named rule and length constant here instead
// of borrowing IsSafeBootstrapPrincipalName. The rule is deliberately the same
// one (same characters, same 128-byte cap), because the key is coupled to a
// principal name: the agent's principal is named by its agent_type_id
// (NativeAgentPrincipalDefinition, "principal_name"; legacy create matches it
// against spec.principal_name and checks that with
// IsSafeBootstrapPrincipalName), and CatalogAgentTypeForTag maps it to the
// agent-type constant. A divergence would let a pack load and then fail at a
// legacy principal check. Until the legacy create cut (Q93) the two stay equal.
// (Was: IsSafeBootstrapPrincipalName(agent_type_id) at both loader sites.)
inline constexpr std::size_t kPolicyPackAgentTypeIdKeyMaximumOctets = 128;
bool IsValidPolicyPackAgentTypeIdKey(std::string_view value) {
  if (value.empty() || value.size() > kPolicyPackAgentTypeIdKeyMaximumOctets) {
    return false;
  }
  return IsSafeBootstrapPrincipalNameCharacters(value);
}

struct BootstrapCredentialFingerprintFields {
  u64 iterations = 0;
  std::string salt_hex;
  // 3a-2 (additive): the verifier's 64 lowercase hex digits, for the native
  // create's typed credential (NativeTypedSecurityPayload). Legacy callers
  // never read it.
  std::string verifier_hex;
};

bool ParseBootstrapCredentialFingerprint(
    std::string_view value,
    BootstrapCredentialFingerprintFields* parsed_fields = nullptr) {
  static constexpr const char* kPrefix =
      "local-password-pbkdf2-sha256:v1:iterations=";
  static constexpr const char* kSaltMarker = ":salt=";
  static constexpr const char* kVerifierMarker = ":verifier=";
  constexpr std::string_view prefix(kPrefix);
  if (value.compare(0, prefix.size(), prefix) != 0) {
    return false;
  }
  const std::size_t salt_marker = value.find(kSaltMarker, prefix.size());
  if (salt_marker == std::string::npos) {
    return false;
  }
  const std::string_view iterations_text =
      value.substr(prefix.size(), salt_marker - prefix.size());
  if (iterations_text.empty() || iterations_text.size() > 8 ||
      (iterations_text.size() > 1 && iterations_text.front() == '0')) {
    return false;
  }
  u64 iterations = 0;
  for (const char ch : iterations_text) {
    if (ch < '0' || ch > '9') {
      return false;
    }
    iterations = iterations * 10 + static_cast<u64>(ch - '0');
  }
  if (iterations < 600000 || iterations > 10000000) {
    return false;
  }
  const std::size_t salt_begin = salt_marker + std::strlen(kSaltMarker);
  const std::size_t verifier_marker = value.find(kVerifierMarker, salt_begin);
  if (verifier_marker == std::string::npos ||
      verifier_marker - salt_begin != 32) {
    return false;
  }
  const std::size_t verifier_begin =
      verifier_marker + std::strlen(kVerifierMarker);
  if (value.size() - verifier_begin != 64) {
    return false;
  }
  auto lowercase_hex = [&](std::size_t begin, std::size_t end) {
    for (std::size_t i = begin; i < end; ++i) {
      const char ch = value[i];
      if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
        return false;
      }
    }
    return true;
  };
  if (!lowercase_hex(salt_begin, verifier_marker) ||
      !lowercase_hex(verifier_begin, value.size())) {
    return false;
  }
  const std::string_view salt = value.substr(salt_begin, 32);
  if (std::all_of(salt.begin(),salt.end(),[](char c){return c=='0';})) {
    return false;
  }
  bool verifier_nonzero = false;
  for (std::size_t i = verifier_begin; i < value.size(); ++i) {
    const char ch = value[i];
    if (ch != '0') {
      verifier_nonzero = true;
      break;
    }
  }
  if (!verifier_nonzero) {
    return false;
  }
  if (parsed_fields != nullptr) {
    parsed_fields->iterations = iterations;
    parsed_fields->salt_hex = salt;
    parsed_fields->verifier_hex = value.substr(verifier_begin);
  }
  return true;
}

bool IsBootstrapCredentialFingerprint(const std::string& value) {
  return ParseBootstrapCredentialFingerprint(value, nullptr);
}

// 3b (SB_CATALOG_NO_TEXT_STEP3B): the 14 required areas are exactly the
// BootstrapPolicyArea constants; coverage is every constant exactly once.
bool PolicyProfileAreasExactlyCovered(const std::vector<scratchbird::core::catalog::BootstrapPolicyArea>& areas) {
  std::set<scratchbird::core::catalog::BootstrapPolicyArea> seen;
  for(const auto area:areas) {
    const auto n=static_cast<u64>(area);
    if(n<1||n>scratchbird::core::catalog::kBootstrapPolicyAreaCount||!seen.insert(area).second)return false;
  }
  return seen.size()==scratchbird::core::catalog::kBootstrapPolicyAreaCount;
}

const std::set<std::string>& RequiredDefaultPolicyKeys() {
  static const std::set<std::string> keys = {
      "admin.management_command_authorization",
      "backup.archive_restore_snapshot_shadow",
      "cache.checkpoint_preload_flush",
      "capability.feature_gate",
      "cluster.boundary_fail_closed",
      "concurrency.lock_wait_deadlock",
      "configuration.override_reload",
      "configuration.source_precedence",
      "database.bootstrap.tx1",
      "database.create.failure_cleanup",
      "database.first_open.tx2_activation",
      "database.identity",
      "diagnostics.message_vector",
      "event.queue_notification",
      "evidence.retention",
      "executable.side_effect",
      "ipc.frame_auth_backpressure",
      "job.scheduler",
      "lifecycle.maintenance_restricted",
      "lifecycle.ownership_stale_owner",
      "lifecycle.recovery_dirty_open",
      "lifecycle.shutdown_force",
      "lifecycle.shutdown_graceful_drain",
      "listener.bind_tls_pool",
      "observability.metrics_log",
      "parser.package_admission",
      "policy.catalog.bootstrap",
      "reference.emulation_profile",
      "replication.cdc_changefeed_boundary",
      "resource.seed_i18n",
      "resource.signature_provenance",
      "schema.bootstrap.roots",
      "security.audit",
      "security.authentication_provider",
      "security.authorization_default",
      "security.authority_selection",
      "security.bootstrap_password",
      "security.encryption_key_admission",
      "security.principal_role_group_seed",
      "security.protected_material",
      "security.redaction",
      "security.user_home_schema",
      "sequence.generator_cache",
      "server.route_listener_startup",
      "session.disconnect_timeout",
      "storage.allocation_freespace_pagemap",
      "storage.filespace_lifecycle",
      "storage.filespace_profile",
      "support.bundle",
      "temp.spill_workspace",
      "transaction.admission",
      "transaction.commit_durability",
      "transaction.default_isolation_snapshot",
      "transaction.mga_gc_retention",
      "transaction.rollback_savepoint_limbo",
      "udr.extension_trust_resource",
      "upgrade.migration_refusal",
      "workload.resource_quota",
  };
  return keys;
}

bool DefaultPolicyKeysExactlyCovered(const std::set<std::string>& keys) {
  return keys == RequiredDefaultPolicyKeys();
}

bool SafePolicySettingKey(const std::string& value) {
  if (value.empty() || value.size() > 160) {
    return false;
  }
  for (const char ch : value) {
    const auto uch = static_cast<unsigned char>(ch);
    if (!std::isalnum(uch) && ch != '-' && ch != '_' && ch != '.' && ch != '=') {
      return false;
    }
  }
  return value.find("..") == std::string::npos;
}

PolicyPackLoadResult ValidatePolicyDefaultsResource(
    const std::string& policy_defaults_json,
    u32 expected_policy_generation,
    const std::map<std::string, std::set<std::string>>& catalog_required_properties) {
  u32 schema_version = 0;
  u32 policy_generation = 0;
  u32 declared_policy_count = 0;
  bool create_time_only = false;
  bool post_create_authority = true;
  std::string policy_pack_id;
  std::string source_catalog;
  std::string identity_authority;
  std::string catalog_authority;
  if (!ExtractU32Field(policy_defaults_json, "schema_version", &schema_version) ||
      !ExtractU32Field(policy_defaults_json, "policy_generation", &policy_generation) ||
      !ExtractU32Field(policy_defaults_json, "default_policy_count", &declared_policy_count) ||
      !ExtractBoolField(policy_defaults_json, "create_time_only", &create_time_only) ||
      !ExtractBoolField(policy_defaults_json, "post_create_filesystem_authority",
                        &post_create_authority) ||
      !ExtractStringField(policy_defaults_json, "policy_pack_id", &policy_pack_id) ||
      !ExtractStringField(policy_defaults_json, "source_catalog", &source_catalog) ||
      !ExtractStringField(policy_defaults_json, "identity_authority", &identity_authority) ||
      !ExtractStringField(policy_defaults_json, "catalog_authority", &catalog_authority) ||
      schema_version != 1 ||
      policy_generation != expected_policy_generation ||
      declared_policy_count != RequiredDefaultPolicyKeys().size() ||
      !create_time_only ||
      post_create_authority ||
      policy_pack_id != "default-local-password" ||
      source_catalog != "policies/default_policy_catalog.json" ||
      identity_authority != "uuid" ||
      catalog_authority != "durable_catalog_after_create") {
    return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-INVALID",
                               "policy_defaults header");
  }

  std::string array_body;
  if (!ExtractArrayBody(policy_defaults_json, "policies", &array_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-INVALID",
                               "policies");
  }
  std::set<std::string> defaults_keys;
  for (const std::string& object : SplitTopLevelObjects(array_body)) {
    std::string policy_key;
    std::string default_profile;
    std::string state;
    std::string override_class;
    if (!ExtractStringField(object, "policy_key", &policy_key) ||
        !ExtractStringField(object, "default_profile", &default_profile) ||
        !ExtractStringField(object, "state", &state) ||
        !ExtractStringField(object, "override_class", &override_class) ||
        !IsSafePolicyPackId(policy_key) ||
        default_profile.empty() ||
        (state != "enabled" && state != "fail_closed") ||
        (override_class != "no_override" &&
         override_class != "create_database_only" &&
         override_class != "security_admin" &&
         override_class != "sysarch" &&
         override_class != "policy_defined" &&
         override_class != "cluster_only") ||
        catalog_required_properties.count(policy_key) == 0 ||
        !defaults_keys.insert(policy_key).second ||
        object.find("\"default_values\"") == std::string::npos ||
        object.find("\"tx1_seed_required\": true") == std::string::npos ||
        object.find("\"created_txn\": \"tx1\"") == std::string::npos ||
        object.find("\"uuid_source\": \"fresh_uuidv7\"") == std::string::npos ||
        object.find("\"post_create_filesystem_authority\": false") == std::string::npos ||
        object.find("\"catalog_authority\": \"durable_catalog_after_create\"") ==
            std::string::npos) {
      return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-INVALID",
                                 policy_key.empty() ? "policy" : policy_key);
    }

    std::string settings_body;
    if (!ExtractArrayBody(object, "settings", &settings_body)) {
      return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-INVALID",
                                 policy_key + ":settings");
    }
    std::set<std::string> setting_keys;
    for (const std::string& setting_object : SplitTopLevelObjects(settings_body)) {
      std::string setting_key;
      std::string meaning;
      std::string used_by_body;
      if (!ExtractStringField(setting_object, "setting_key", &setting_key) ||
          !ExtractStringField(setting_object, "meaning", &meaning) ||
          !SafePolicySettingKey(setting_key) ||
          meaning.empty() ||
          setting_object.find("\"default_value\"") == std::string::npos ||
          !ExtractArrayBody(setting_object, "used_by", &used_by_body) ||
          used_by_body.find('"') == std::string::npos ||
          !setting_keys.insert(setting_key).second) {
        return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-INVALID",
                                   policy_key + ":setting");
      }
    }
    if (setting_keys != catalog_required_properties.at(policy_key)) {
      return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-MISMATCH",
                                 policy_key);
    }
    const std::vector<std::string> invariants =
        ExtractStringArrayField(object, "authority_invariants");
    const std::set<std::string> invariant_set(invariants.begin(), invariants.end());
    if (invariant_set.count("policy_catalog_is_authority") == 0 ||
        invariant_set.count("mga_visibility_required") == 0 ||
        invariant_set.count("wal_not_authority") == 0 ||
        invariant_set.count("parser_not_authority") == 0 ||
        invariant_set.count("reference_not_authority") == 0 ||
        invariant_set.count("uuid_order_not_finality") == 0) {
      return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-INVALID",
                                 policy_key + ":authority");
    }
  }
  if (!DefaultPolicyKeysExactlyCovered(defaults_keys)) {
    return PolicyPackLoadError("SB-POLICY-PACK-POLICY-DEFAULTS-UNKNOWN",
                               "default policy key coverage");
  }
  return PolicyPackLoadOk({});
}

// SEARCH_KEY: SB_NATIVE_POLICY_FAMILY_SEEDS (owner direction 2026-11-04). The
// five native policy families, read from the pack's native_*.json files. Every
// enum is spelled by its enumerator name (generated tables) and every cross
// reference must name a declared key of the right family; keys are one
// namespace across the four files.
template<class E> struct NativePolicyEnumName {const char* name;E value;};
#include "native_policy_family_names.inc"
template<class E,std::size_t N>
bool NativePolicyEnum(const NativePolicyEnumName<E> (&table)[N],const std::string& name,E* out) {
  for(const auto& entry:table)if(name==entry.name){*out=entry.value;return true;}
  return false;
}
constexpr std::array<const char*,4> kNativePolicyFamilyFiles{
    "policies/native_verification_policies.json","policies/native_transaction_policies.json",
    "policies/native_management_definitions.json","policies/native_naming_profiles.json"};

std::optional<PolicyPackLoadResult> ParseNativePolicyFamilies(
    const std::map<std::string,std::string>& admitted,LoadedPolicySeedPack* loaded) {
  namespace c=scratchbird::core::catalog;
  std::size_t present=0;
  for(const auto* path:kNativePolicyFamilyFiles)present+=admitted.count(path);
  if(present==0)return std::nullopt;
  const auto fail=[](std::string detail){
    return std::optional<PolicyPackLoadResult>(
        PolicyPackLoadError("SB-POLICY-PACK-NATIVE-FAMILIES-INVALID",std::move(detail)));};
  if(present!=kNativePolicyFamilyFiles.size())return fail("partial native policy family set");
  NativePolicyFamilySeeds seeds;
  std::set<std::string> keys;
  const auto key=[&](const std::string& object,std::string* out){
    return ExtractStringField(object,"key",out)&&!out->empty()&&keys.insert(*out).second;};
  const auto u64_field=[](const std::string& object,const char* name,u64* out){return ExtractU64Field(object,name,out);};
  const auto descriptors=[&](const std::string& file,std::vector<NativePolicyDescriptorSeed>* out)->bool{
    std::string body;if(!ExtractArrayBody(file,"descriptors",&body))return false;
    for(const auto& object:SplitTopLevelObjects(body)){
      NativePolicyDescriptorSeed d;std::string name;
      if(!key(object,&d.key)||!ExtractStringField(object,"body",&d.body)||
          !ExtractStringField(object,"policy_class",&name)||!NativePolicyEnum(kCatalogPolicyClassNames,name,&d.policy_class)||
          !ExtractStringField(object,"scope",&name)||!NativePolicyEnum(kCatalogPolicyScopeNames,name,&d.scope)||
          !u64_field(object,"precedence_rank",&d.precedence_rank)||!ExtractBitListField(object,"enforcement_points",&d.enforcement_points)||
          !ExtractOptionalStringField(object,"evidence_profile",&d.evidence_profile))return false;
      std::string decision;if(!ExtractOptionalStringField(object,"default_decision",&decision))return false;
      if(!decision.empty()){c::CatalogPolicyDefault value{};if(!NativePolicyEnum(kCatalogPolicyDefaultNames,decision,&value))return false;d.default_decision=value;}
      if(object.find("\"cache_invalidation_mask\"")!=std::string::npos&&!u64_field(object,"cache_invalidation_mask",&d.cache_invalidation_mask))return false;
      out->push_back(std::move(d));
    }
    return !out->empty();
  };
  // Verification family.
  {const auto& file=admitted.at(kNativePolicyFamilyFiles[0]);
    if(!descriptors(file,&seeds.verification_descriptors))return fail("verification descriptors");
    std::string body;
    if(!ExtractArrayBody(file,"verification_bodies",&body))return fail("verification bodies");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeVerificationBodySeed b;std::string role;
      if(!key(object,&b.key)||!ExtractStringField(object,"role",&role)||!NativePolicyEnum(kVerificationPolicyRoleNames,role,&b.role)||
          !u64_field(object,"verification_class_mask",&b.verification_class_mask)||!u64_field(object,"authority_class_mask",&b.authority_class_mask)||
          !u64_field(object,"verification_level_mask",&b.verification_level_mask)||!u64_field(object,"maximum_scan_pages",&b.maximum_scan_pages)||
          !u64_field(object,"maximum_work_bytes",&b.maximum_work_bytes)||!u64_field(object,"maximum_findings",&b.maximum_findings)||
          !ExtractStringField(object,"evidence_policy",&b.evidence_policy)||!ExtractOptionalStringField(object,"access_policy",&b.access_policy))
        return fail("verification body "+b.key);
      for(const auto& flag:ExtractStringArrayField(object,"flags")){
        if(flag!="mark_salvaged_output")return fail("verification body flag "+flag);
        b.mark_salvaged_output=true;}
      seeds.verification_bodies.push_back(std::move(b));
    }
    if(!ExtractArrayBody(file,"evidence_bodies",&body))return fail("evidence bodies");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeEvidenceBodySeed b;
      if(!key(object,&b.key)||!ExtractStringField(object,"storage_filespace",&b.storage_filespace)||b.storage_filespace!="primary"||
          !u64_field(object,"maximum_record_bytes",&b.maximum_record_bytes)||!u64_field(object,"maximum_batch_bytes",&b.maximum_batch_bytes))
        return fail("evidence body "+b.key);
      // 3b (SB_CATALOG_NO_TEXT_STEP3B): each class name maps once, here, to
      // its constant; an unknown or repeated name refuses, an empty list too.
      // The pack's required_search_keys are implementation trace keys and are
      // not imported (as the envelope's trace_search_key, owner Q57).
      for(const auto& name:ExtractStringArrayField(object,"required_evidence_classes")) {
        std::optional<c::EvidenceClass> mapped;
        if(name=="verification")mapped=c::EvidenceClass::verification;
        if(!mapped||(b.required_evidence_classes&c::CatalogEvidenceClassBit(*mapped)))return fail("evidence body class "+b.key);
        b.required_evidence_classes|=c::CatalogEvidenceClassBit(*mapped);
      }
      if(!b.required_evidence_classes)return fail("evidence body classes "+b.key);
      seeds.evidence_bodies.push_back(std::move(b));
    }
    if(!ExtractArrayBody(file,"authorization_bodies",&body))return fail("authorization bodies");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeAuthorizationBodySeed b;
      if(!key(object,&b.key)||!ExtractStringField(object,"schema",&b.schema)||b.schema.empty()||
          !u64_field(object,"maximum_records",&b.maximum_records)||!u64_field(object,"maximum_membership_depth",&b.maximum_membership_depth)||
          !u64_field(object,"maximum_work",&b.maximum_work))return fail("authorization body "+b.key);
      seeds.authorization_bodies.push_back(std::move(b));
    }
  }
  // Transaction, lock and isolation family.
  {const auto& file=admitted.at(kNativePolicyFamilyFiles[1]);
    if(!descriptors(file,&seeds.transaction_descriptors))return fail("transaction descriptors");
    std::string body;
    if(!ExtractArrayBody(file,"transaction_bodies",&body))return fail("transaction bodies");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeTransactionBodySeed b;
      if(!key(object,&b.key)||!ExtractStringField(object,"default_isolation_profile",&b.default_isolation_profile)||
          !ExtractStringField(object,"startup_isolation_profile",&b.startup_isolation_profile)||
          !ExtractStringField(object,"lock_policy",&b.lock_policy)||!ExtractStringField(object,"evidence_policy",&b.evidence_policy)||
          !u64_field(object,"read_mode_mask",&b.read_mode_mask)||!u64_field(object,"maximum_transaction_microseconds",&b.maximum_transaction_microseconds)||
          !u64_field(object,"maximum_snapshot_microseconds",&b.maximum_snapshot_microseconds)||
          !u64_field(object,"maximum_active_transactions",&b.maximum_active_transactions))return fail("transaction body "+b.key);
      b.allowed_isolation_profiles=ExtractStringArrayField(object,"allowed_isolation_profiles");
      if(b.allowed_isolation_profiles.empty())return fail("transaction body "+b.key+" allowed isolation");
      seeds.transaction_bodies.push_back(std::move(b));
    }
    if(!ExtractArrayBody(file,"lock_bodies",&body))return fail("lock bodies");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeLockBodySeed b;
      if(!key(object,&b.key)||!ExtractStringField(object,"evidence_policy",&b.evidence_policy)||
          !u64_field(object,"fairness_threshold_microseconds",&b.fairness_threshold_microseconds)||
          !u64_field(object,"maximum_locks",&b.maximum_locks)||!u64_field(object,"maximum_lock_memory_bytes",&b.maximum_lock_memory_bytes)||
          !u64_field(object,"maximum_graph_nodes",&b.maximum_graph_nodes)||!u64_field(object,"maximum_graph_edges",&b.maximum_graph_edges)||
          !u64_field(object,"maximum_deadlock_work",&b.maximum_deadlock_work)||
          !u64_field(object,"deadlock_detection_interval_microseconds",&b.deadlock_detection_interval_microseconds))return fail("lock body "+b.key);
      seeds.lock_bodies.push_back(std::move(b));
    }
    if(!ExtractArrayBody(file,"isolation_profiles",&body))return fail("isolation profiles");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeIsolationProfileSeed b;std::string name;
      if(!key(object,&b.key)||!ExtractStringField(object,"profile_kind",&name)||!NativePolicyEnum(kIsolationProfileKindNames,name,&b.profile_kind)||
          !ExtractStringField(object,"snapshot_construction_point",&name)||!NativePolicyEnum(kIsolationSnapshotPointNames,name,&b.snapshot_construction_point)||
          !ExtractStringField(object,"metadata_visibility",&name)||!NativePolicyEnum(kIsolationMetadataVisibilityNames,name,&b.metadata_visibility)||
          !u64_field(object,"snapshot_refresh_mask",&b.snapshot_refresh_mask)||!u64_field(object,"write_conflict_detection_mask",&b.write_conflict_detection_mask)||
          !ExtractStringField(object,"wait_policy",&b.wait_policy)||!ExtractStringField(object,"deadlock_policy",&b.deadlock_policy))
        return fail("isolation profile "+b.key);
      seeds.isolation_profiles.push_back(std::move(b));
    }
    if(!ExtractArrayBody(file,"profile_bindings",&body))return fail("profile bindings");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeProfileBindingSeed b;std::string area;
      if(!ExtractStringField(object,"policy_profile_area",&area)||
          !ExtractStringField(object,"resource_definition",&b.resource_definition))return fail("profile binding");
      // 3b: the area text maps to its constant here; unknown refuses.
      const auto mapped=c::BootstrapPolicyAreaFromImportText(area);
      if(!mapped)return fail("profile binding area "+area);
      b.policy_profile_area=*mapped;
      seeds.profile_bindings.push_back(std::move(b));
    }
  }
  // Management family.
  {const auto& file=admitted.at(kNativePolicyFamilyFiles[2]);
    std::set<c::CatalogManagementProfileCode> declared;
    // The file's own profile list, not a descriptor's: read it with the
    // descriptor array cut out, whatever order the keys come in.
    std::string descriptors_body,top=file;
    if(!ExtractArrayBody(file,"operation_descriptors",&descriptors_body))return fail("management definitions");
    top.erase(top.find(descriptors_body),descriptors_body.size());
    for(const auto& name:ExtractStringArrayField(top,"profiles")){
      c::CatalogManagementProfileCode code{};
      if(!NativePolicyEnum(kCatalogManagementProfileCodeNames,name,&code)||!declared.insert(code).second)return fail("management profile "+name);
      seeds.management_profiles.push_back(code);
    }
    std::string body;
    if(seeds.management_profiles.empty()||!ExtractArrayBody(file,"operation_descriptors",&body))return fail("management definitions");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeManagementDescriptorSeed d;std::string name;
      if(!key(object,&d.key)||!ExtractStringField(object,"code",&name)||!NativePolicyEnum(kCatalogManagementOperationCodeNames,name,&d.code)||
          !u64_field(object,"flags",&d.flags))return fail("management descriptor "+d.key);
      for(const auto& profile:ExtractStringArrayField(object,"profiles")){
        c::CatalogManagementProfileCode code{};
        if(!NativePolicyEnum(kCatalogManagementProfileCodeNames,profile,&code)||!declared.count(code))return fail("management descriptor profile "+profile);
        d.profiles.push_back(code);
      }
      seeds.management_descriptors.push_back(std::move(d));
    }
  }
  // Naming and collision family.
  {const auto& file=admitted.at(kNativePolicyFamilyFiles[3]);
    std::string body;
    if(!ExtractArrayBody(file,"identifier_profiles",&body))return fail("identifier profiles");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeIdentifierProfileSeed p;std::string name;
      if(!key(object,&p.key)||!ExtractStringField(object,"profile_name",&p.profile_name)||p.profile_name.empty()||
          !ExtractStringField(object,"escape_rule",&name)||!NativePolicyEnum(kIdentifierEscapeRuleNames,name,&p.escape_rule)||
          !ExtractStringField(object,"comparison_mode",&name)||!NativePolicyEnum(kIdentifierComparisonModeNames,name,&p.comparison_mode)||
          !ExtractStringField(object,"storage_display_mode",&name)||!NativePolicyEnum(kIdentifierDisplayModeNames,name,&p.storage_display_mode)||
          !ExtractStringField(object,"reserved_word_behavior",&name)||!NativePolicyEnum(kIdentifierReservedWordModeNames,name,&p.reserved_word_behavior)||
          !ExtractStringField(object,"length_unit",&name)||!NativePolicyEnum(kIdentifierLengthUnitNames,name,&p.length_unit)||
          // Q127 = 3 (SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE): required.
          !u64_field(object,"maximum_identifier_length",&p.maximum_identifier_length)||
          !u64_field(object,"dialect_mode_flags",&p.dialect_mode_flags))return fail("identifier profile "+p.key);
      // SEARCH_KEY: SB_CATALOG_IDENTIFIER_CASE_FOLD (owner Q177, Q180-Q183,
      // 2026-11-14). quote_styles, unquoted_fold_mode and
      // quoted_preserves_case are required (a missing field refuses the
      // pack, never a default). quote_styles is a list of quote style names
      // (an empty list admits no quotes); a repeated or unknown name refuses.
      // The combinations the profile record refuses are refused here, at
      // load, by name: a quote mask with escape_rule not_applicable, no
      // quote mask with any other escape rule, and a folded comparison with
      // no fold. (Was: none of the three fields was read; the profile the
      // create wrote admitted no quotes and folded nothing.)
      {
        std::string quotes;
        if(!ExtractArrayBody(object,"quote_styles",&quotes))return fail("identifier profile quote_styles "+p.key);
        for(const auto& style:ExtractStringArrayField(object,"quote_styles")){
          u64 bit=0;
          if(!NativePolicyEnum(kIdentifierQuoteStyleBitNames,style,&bit)||(p.quote_styles&bit))
            return fail("identifier profile quote style "+style);
          p.quote_styles|=bit;
        }
        if(!ExtractStringField(object,"unquoted_fold_mode",&name)||!NativePolicyEnum(kIdentifierFoldModeNames,name,&p.unquoted_fold_mode)||
            !ExtractBoolField(object,"quoted_preserves_case",&p.quoted_preserves_case))
          return fail("identifier profile case "+p.key);
        if((p.quote_styles!=0)==(p.escape_rule==c::IdentifierEscapeRule::not_applicable))
          return fail("identifier profile quote_styles and escape_rule "+p.key);
        if(p.comparison_mode==c::IdentifierComparisonMode::folded&&p.unquoted_fold_mode==c::IdentifierFoldMode::none)
          return fail("identifier profile folded comparison without a fold "+p.key);
      }
      seeds.identifier_profiles.push_back(std::move(p));
    }
    if(!ExtractArrayBody(file,"dialect_profiles",&body))return fail("dialect profiles");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeDialectProfileSeed p;
      if(!key(object,&p.key)||!ExtractStringField(object,"identifier_profile",&p.identifier_profile))return fail("dialect profile "+p.key);
      seeds.dialect_profiles.push_back(std::move(p));
    }
    if(!ExtractArrayBody(file,"collision_groups",&body))return fail("collision groups");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeCollisionGroupSeed g;std::string name;
      if(!key(object,&g.key)||!ExtractStringField(object,"language_lane",&name)||!NativePolicyEnum(kCatalogCollisionLanguageLaneNames,name,&g.language_lane)||
          !ExtractStringField(object,"key_lane",&name)||!NativePolicyEnum(kCatalogCollisionKeyLaneNames,name,&g.key_lane))return fail("collision group "+g.key);
      seeds.collision_groups.push_back(std::move(g));
    }
    if(!ExtractArrayBody(file,"collision_policies",&body))return fail("collision policies");
    for(const auto& object:SplitTopLevelObjects(body)){
      NativeCollisionPolicySeed p;std::string name,kinds;
      if(!key(object,&p.key)||!ExtractStringField(object,"scope",&name)||!NativePolicyEnum(kCatalogPolicyScopeNames,name,&p.scope)||
          !u64_field(object,"precedence_rank",&p.precedence_rank)||!ExtractBitListField(object,"enforcement_points",&p.enforcement_points)||
          !ExtractStringField(object,"record_kinds",&kinds)||kinds!="all_built_in"||
          !ExtractStringField(object,"record_kind_group",&p.record_kind_group))return fail("collision policy "+p.key);
      p.all_built_in_record_kinds=true;
      seeds.collision_policies.push_back(std::move(p));
    }
  }
  // Cross references: each must name a declared key of the right family.
  const auto in=[](const auto& items,const std::string& want){
    return std::any_of(items.begin(),items.end(),[&](const auto& item){return item.key==want;});};
  const auto evidence_descriptor=[&](const std::string& want){
    return std::any_of(seeds.verification_descriptors.begin(),seeds.verification_descriptors.end(),
        [&](const auto& d){return d.key==want&&d.policy_class==c::CatalogPolicyClass::evidence;});};
  for(const auto& d:seeds.verification_descriptors)
    if(!(in(seeds.verification_bodies,d.body)||in(seeds.evidence_bodies,d.body)||in(seeds.authorization_bodies,d.body))||
        (!d.evidence_profile.empty()&&!evidence_descriptor(d.evidence_profile)))return fail("verification descriptor reference "+d.key);
  for(const auto& b:seeds.verification_bodies)
    if(!evidence_descriptor(b.evidence_policy)||(!b.access_policy.empty()&&!in(seeds.verification_descriptors,b.access_policy)))
      return fail("verification body reference "+b.key);
  for(const auto& d:seeds.transaction_descriptors)
    if(!(in(seeds.transaction_bodies,d.body)||in(seeds.lock_bodies,d.body))||
        (!d.evidence_profile.empty()&&!evidence_descriptor(d.evidence_profile)))return fail("transaction descriptor reference "+d.key);
  for(const auto& b:seeds.transaction_bodies){
    if(!in(seeds.isolation_profiles,b.default_isolation_profile)||!in(seeds.isolation_profiles,b.startup_isolation_profile)||
        !in(seeds.transaction_descriptors,b.lock_policy)||!evidence_descriptor(b.evidence_policy))return fail("transaction body reference "+b.key);
    for(const auto& allowed:b.allowed_isolation_profiles)if(!in(seeds.isolation_profiles,allowed))return fail("transaction body isolation "+allowed);
  }
  for(const auto& b:seeds.lock_bodies)if(!evidence_descriptor(b.evidence_policy))return fail("lock body reference "+b.key);
  for(const auto& p:seeds.isolation_profiles)
    if(!in(seeds.transaction_descriptors,p.wait_policy)||!in(seeds.transaction_descriptors,p.deadlock_policy))
      return fail("isolation profile reference "+p.key);
  for(const auto& b:seeds.profile_bindings)
    if(!in(seeds.transaction_descriptors,b.resource_definition)||
        std::none_of(loaded->profiles.begin(),loaded->profiles.end(),[&](const auto& p){return p.area==b.policy_profile_area;}))
      return fail("profile binding "+b.resource_definition);
  for(const auto& p:seeds.dialect_profiles)if(!in(seeds.identifier_profiles,p.identifier_profile))return fail("dialect profile reference "+p.key);
  for(const auto& p:seeds.collision_policies)if(!in(seeds.collision_groups,p.record_kind_group))return fail("collision policy reference "+p.key);
  if(seeds.identifier_profiles.empty()||seeds.dialect_profiles.empty()||seeds.collision_policies.empty()||
      seeds.management_descriptors.empty()||seeds.transaction_bodies.empty())return fail("required native policy family missing");
  loaded->native_families=std::move(seeds);
  return std::nullopt;
}

PolicyPackLoadResult LoadSelectedPolicySeedPack(const std::string& pack_root_text) {
  if (pack_root_text.empty()) {
    return PolicyPackLoadError("SB-POLICY-PACK-ROOT-REQUIRED",
                               "policy seed pack root is required");
  }
  const std::filesystem::path pack_root(pack_root_text);
  bool read_ok = false;
  const std::string manifest =
      ReadTextFileOrEmpty(pack_root / "POLICY_PACK_MANIFEST.json", &read_ok);
  if (!read_ok) {
    return PolicyPackLoadError("SB-POLICY-PACK-MANIFEST-MISSING",
                               pack_root_text + "/POLICY_PACK_MANIFEST.json");
  }

  LoadedPolicySeedPack loaded;
  PolicySeedPackCatalogImage& image = loaded.image;
  image.active = true;
  if (!ExtractU32Field(manifest, "schema_version", &image.schema_version) ||
      image.schema_version != 1) {
    return PolicyPackLoadError("SB-POLICY-PACK-SCHEMA-UNSUPPORTED",
                               "schema_version");
  }
  u32 min_schema = 0;
  u32 max_schema = 0;
  if (!ExtractU32Field(manifest, "min_supported_schema_version", &min_schema) ||
      !ExtractU32Field(manifest, "max_supported_schema_version", &max_schema) ||
      min_schema != 1 || max_schema != 1) {
    return PolicyPackLoadError("SB-POLICY-PACK-SCHEMA-UNSUPPORTED",
                               "supported_schema_range");
  }
  std::string content_hash_algorithm;
  if (!ExtractStringField(manifest, "policy_pack_id", &image.policy_pack_id) ||
      !ExtractPolicyIdentity(manifest, "policy_pack_uuid", &image.policy_pack_uuid) ||
      !ExtractStringField(manifest, "policy_pack_version", &image.policy_pack_version) ||
      !ExtractStringField(manifest, "content_hash_algorithm", &content_hash_algorithm) ||
      !ExtractStringField(manifest, "content_sha256", &image.content_sha256) ||
      !ExtractStringField(manifest, "signature_status", &image.signature_status)) {
    return PolicyPackLoadError("SB-POLICY-PACK-MANIFEST-FIELD-MISSING",
                               "manifest identity/hash/signature fields");
  }
  if (!IsSafePolicyPackId(image.policy_pack_id) ||
      !IsEngineIdentityUuid(image.policy_pack_uuid) ||
      image.policy_pack_version.empty() ||
      content_hash_algorithm != "sha256" ||
      !IsSha256Hex(image.content_sha256) ||
      image.signature_status != "signature-ready-unsigned") {
    return PolicyPackLoadError("SB-POLICY-PACK-MANIFEST-FIELD-INVALID",
                               "identity/hash/signature policy");
  }
  std::string provenance_source;
  bool private_inputs_required = true;
  bool external_provider_runtime_required = true;
  if (!ExtractStringField(manifest, "source", &provenance_source) ||
      !ExtractBoolField(manifest, "private_inputs_required", &private_inputs_required) ||
      !ExtractBoolField(manifest,
                        "external_provider_runtime_required",
                        &external_provider_runtime_required) ||
      provenance_source != "public-project-tree" ||
      private_inputs_required ||
      external_provider_runtime_required) {
    return PolicyPackLoadError("SB-POLICY-PACK-PROVENANCE-INVALID",
                               "public-project-tree provenance required");
  }
  if (!ExtractBoolField(manifest, "create_time_only", &image.create_time_only) ||
      !ExtractBoolField(manifest, "post_create_filesystem_authority",
                        &image.post_create_filesystem_authority) ||
      !image.create_time_only ||
      image.post_create_filesystem_authority) {
    return PolicyPackLoadError("SB-POLICY-PACK-AUTHORITY-POLICY-INVALID",
                               "create_time_only/post_create_filesystem_authority");
  }
  std::string provider_mode;
  if (!ExtractStringField(manifest, "mode", &provider_mode) ||
      provider_mode != "local-password-only" ||
      !ArrayContainsString(manifest, "enabled_provider_families", "local_password")) {
    return PolicyPackLoadError("SB-POLICY-PACK-PROVIDER-POLICY-INVALID",
                               "local-password-only");
  }
  image.local_password_only = true;

  std::string content_manifest_body;
  if (!ExtractArrayBody(manifest, "content_manifest", &content_manifest_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-CONTENT-MANIFEST-MISSING",
                               "content_manifest");
  }
  std::string aggregate_payload;
  std::set<std::string> seen_content_paths;
  std::map<std::string,std::string> admitted_content;
  for (const std::string& object : SplitTopLevelObjects(content_manifest_body)) {
    std::string rel_path;
    std::string expected_sha256;
    if (!ExtractStringField(object, "path", &rel_path) ||
        !ExtractStringField(object, "sha256", &expected_sha256) ||
        !IsSafePackRelativePath(rel_path) ||
        !seen_content_paths.insert(rel_path).second) {
      return PolicyPackLoadError("SB-POLICY-PACK-CONTENT-MANIFEST-INVALID",
                                 rel_path);
    }
    std::string content = ReadTextFileOrEmpty(pack_root / rel_path, &read_ok);
    if (!read_ok) {
      return PolicyPackLoadError("SB-POLICY-PACK-CONTENT-FILE-MISSING",
                                 rel_path);
    }
    const std::string actual_sha256 =
        Sha256Hex(CanonicalPolicyPackHashPayload(content));
    if (actual_sha256 != expected_sha256) {
      return PolicyPackLoadError("SB-POLICY-PACK-CONTENT-HASH-MISMATCH",
                                 rel_path);
    }
    aggregate_payload += rel_path;
    aggregate_payload.push_back('\0');
    aggregate_payload += actual_sha256;
    aggregate_payload.push_back('\n');
    admitted_content.emplace(rel_path,std::move(content));
  }
  if (seen_content_paths.empty() || Sha256Hex(aggregate_payload) != image.content_sha256) {
    return PolicyPackLoadError("SB-POLICY-PACK-CONTENT-HASH-MISMATCH",
                               "aggregate content_sha256");
  }
  for (const char* required_path : {
           "policies/security_providers.json",
           "policies/roles.json",
           "policies/groups.json",
           "policies/grants.json",
           "policies/policy_profiles.json",
           "policies/server_memory_cache_policy.json",
           "policies/default_policy_catalog.json",
           "policies/policy_defaults.json",
           "catalog_materialization.json",
       }) {
    if (seen_content_paths.count(required_path) == 0) {
      return PolicyPackLoadError("SB-POLICY-PACK-CONTENT-MANIFEST-INCOMPLETE",
                                 required_path);
    }
  }

  std::string materialization_path;
  if (!ExtractStringField(manifest, "catalog_materialization_metadata", &materialization_path) ||
      !IsSafePackRelativePath(materialization_path)) {
    return PolicyPackLoadError("SB-POLICY-PACK-MATERIALIZATION-MISSING",
                               "catalog_materialization_metadata");
  }
  const auto admitted_materialization=admitted_content.find(materialization_path);
  if (admitted_materialization==admitted_content.end()) {
    return PolicyPackLoadError("SB-POLICY-PACK-MATERIALIZATION-MISSING",
                               materialization_path);
  }
  const std::string& materialization=admitted_materialization->second;
  if (!ExtractU32Field(materialization, "policy_generation", &image.policy_generation) ||
      !ExtractBoolField(materialization, "materialize_inside_create_transaction",
                        &image.materialized_inside_create_transaction) ||
      !ExtractBoolField(materialization, "requires_mga_catalog_commit",
                        &image.requires_mga_catalog_commit) ||
      !image.materialized_inside_create_transaction ||
      !image.requires_mga_catalog_commit ||
      !ArrayContainsString(materialization, "catalog_row_families", "PolicyPackRecord") ||
      !ArrayContainsString(materialization, "catalog_row_families", "SecurityProviderRecord") ||
      !ArrayContainsString(materialization, "catalog_row_families", "SecurityRoleRecord") ||
      !ArrayContainsString(materialization, "catalog_row_families", "SecurityGroupRecord") ||
      !ArrayContainsString(materialization, "catalog_row_families", "SecurityGrantRecord") ||
      !ArrayContainsString(materialization, "catalog_row_families", "PolicyProfileRecord") ||
      !ArrayContainsString(materialization, "catalog_row_families", "DefaultPolicyRecord")) {
    return PolicyPackLoadError("SB-POLICY-PACK-MATERIALIZATION-INVALID",
                               materialization_path);
  }

  // Parse the exact buffers whose hashes were admitted. Reopening a pathname
  // here would permit post-verification substitution and duplicate all reads.
  const auto& providers_json=admitted_content.at("policies/security_providers.json");
  const auto& roles_json=admitted_content.at("policies/roles.json");
  const auto& groups_json=admitted_content.at("policies/groups.json");
  const auto& grants_json=admitted_content.at("policies/grants.json");
  const auto& profiles_json=admitted_content.at("policies/policy_profiles.json");
  const auto& default_policies_json=admitted_content.at("policies/default_policy_catalog.json");
  const auto& policy_defaults_json=admitted_content.at("policies/policy_defaults.json");

  std::string array_body;
  if (!ExtractArrayBody(providers_json, "providers", &array_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-PROVIDERS-INVALID", "providers");
  }
  std::set<Uuid> definition_identities{image.policy_pack_uuid};
  for (const std::string& object : SplitTopLevelObjects(array_body)) {
    PolicyProviderSeed provider;
    std::string provider_family,authority,verifier_policy;
    if (!ExtractPolicyIdentity(object, "provider_uuid", &provider.provider_uuid) ||
        !definition_identities.insert(provider.provider_uuid).second||
        !ExtractStringField(object, "provider_family", &provider_family) ||
        !ExtractStringField(object, "authority", &authority) ||
        !ExtractBoolField(object, "enabled_by_default", &provider.enabled_by_default) ||
        !ExtractBoolField(object, "external_provider", &provider.external_provider)) {
      return PolicyPackLoadError("SB-POLICY-PACK-PROVIDERS-INVALID", "provider");
    }
    if (!ExtractOptionalStringField(object, "credential_verifier_policy", &verifier_policy))
      return PolicyPackLoadError("SB-POLICY-PACK-PROVIDERS-INVALID", "credential verifier type or duplicate key");
    namespace c=scratchbird::core::catalog;
    static constexpr std::string_view families[]{"local_password","ldap_ad","oidc_jwt","saml",
        "kerberos_pac","pam","radius","webauthn","certificate_mtls","workload_identity",
        "managed_identity","custom_cpp_plugin"};
    const auto family=std::find(std::begin(families),std::end(families),provider_family);
    if(family==std::end(families))return PolicyPackLoadError("SB-POLICY-PACK-PROVIDERS-INVALID","provider family");
    provider.family=static_cast<c::BootstrapProviderFamily>(1+std::distance(std::begin(families),family));
    if (provider.family == c::BootstrapProviderFamily::local_password) {
      if (!provider.enabled_by_default || provider.external_provider ||
          authority != "durable_catalog_row"||verifier_policy!="local_password_verifier_required") {
        return PolicyPackLoadError("SB-POLICY-PACK-PROVIDERS-INVALID",
                                   "local_password");
      }
      provider.authority=c::BootstrapProviderAuthority::durable_catalog;
      provider.verifier_policy=c::BootstrapVerifierPolicy::local_password_verifier_required;
      ++image.enabled_local_password_provider_records;
    } else if (provider.enabled_by_default || !provider.external_provider ||
               (authority != "unsupported_by_default"&&authority!="external_provider_admission")||!verifier_policy.empty()) {
      return PolicyPackLoadError("SB-POLICY-PACK-PROVIDERS-INVALID",
                                 provider_family);
    } else {
      provider.authority=c::BootstrapProviderAuthority::external_provider_admission;
      ++image.external_provider_disabled_records;
    }
    loaded.providers.push_back(std::move(provider));
  }
  image.security_provider_records = static_cast<u32>(loaded.providers.size());
  if (image.enabled_local_password_provider_records != 1 ||
      image.external_provider_disabled_records == 0) {
    return PolicyPackLoadError("SB-POLICY-PACK-PROVIDERS-INVALID",
                               "default provider counts");
  }

  if (!ExtractArrayBody(roles_json, "roles", &array_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-ROLES-INVALID", "roles");
  }
  std::set<Uuid> role_uuids;
  for (const std::string& object : SplitTopLevelObjects(array_body)) {
    PolicyRoleSeed role;
    if (!ExtractPolicyIdentity(object, "role_uuid", &role.role_uuid) ||
        !ExtractStringField(object, "role_code", &role.role_code)||!role_uuids.insert(role.role_uuid).second||
        !definition_identities.insert(role.role_uuid).second) {
      return PolicyPackLoadError("SB-POLICY-PACK-ROLES-INVALID", "role");
    }
    ExtractStringField(object, "description", &role.description);
    ExtractStringField(object, "default_assignment", &role.default_assignment);
    loaded.roles.push_back(std::move(role));
  }
  image.role_records = static_cast<u32>(loaded.roles.size());

  if (!ExtractArrayBody(groups_json, "groups", &array_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-GROUPS-INVALID", "groups");
  }
  std::set<Uuid> group_uuids;
  for (const std::string& object : SplitTopLevelObjects(array_body)) {
    PolicyGroupSeed group;
    if (!ExtractPolicyIdentity(object, "group_uuid", &group.group_uuid) ||
        !ExtractStringField(object, "group_code", &group.group_code)||!group_uuids.insert(group.group_uuid).second||
        !definition_identities.insert(group.group_uuid).second) {
      return PolicyPackLoadError("SB-POLICY-PACK-GROUPS-INVALID", "group");
    }
    ExtractStringField(object, "description", &group.description);
    loaded.groups.push_back(std::move(group));
  }
  image.group_records = static_cast<u32>(loaded.groups.size());

  std::set<std::pair<Uuid,Uuid>> membership_pairs;
  if (ExtractArrayBody(groups_json, "memberships", &array_body)) {
    for (const std::string& object : SplitTopLevelObjects(array_body)) {
      PolicyGroupMembershipSeed membership;
      if (!ExtractPolicyIdentity(object, "member_uuid", &membership.member_uuid) ||
          !ExtractStringField(object, "member_kind", &membership.member_kind) ||
          !ExtractPolicyIdentity(object, "parent_uuid", &membership.parent_uuid) ||
          !ExtractStringField(object, "parent_kind", &membership.parent_kind) ||
          membership.member_kind != "group" ||
          membership.parent_kind != "role" ||
          group_uuids.count(membership.member_uuid) == 0 ||
          role_uuids.count(membership.parent_uuid) == 0 ||
          !membership_pairs.emplace(membership.member_uuid,membership.parent_uuid).second) {
        return PolicyPackLoadError("SB-POLICY-PACK-GROUPS-INVALID", "membership");
      }
      loaded.memberships.push_back(std::move(membership));
    }
  }
  image.group_membership_records = static_cast<u32>(loaded.memberships.size());

  if (!ExtractArrayBody(grants_json, "grants", &array_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-GRANTS-INVALID", "grants");
  }
  for (const std::string& object : SplitTopLevelObjects(array_body)) {
    PolicyGrantSeed grant;
    if (!ExtractPolicyIdentity(object, "grant_uuid", &grant.grant_uuid) ||
        !definition_identities.insert(grant.grant_uuid).second||
        !ExtractPolicyIdentity(object, "subject_uuid", &grant.subject_uuid) ||
        !ExtractStringField(object, "subject_kind", &grant.subject_kind) ||
        !ExtractStringField(object, "right", &grant.right) ||
        !ExtractStringField(object, "effect", &grant.effect) ||
        (grant.subject_kind != "role" && grant.subject_kind != "group") ||
        (grant.effect != "allow" && grant.effect != "deny")) {
      return PolicyPackLoadError("SB-POLICY-PACK-GRANTS-INVALID", "grant");
    }
    std::string target_text;
    if(!ExtractOptionalStringField(object,"target_uuid",&target_text))
      return PolicyPackLoadError("SB-POLICY-PACK-GRANTS-INVALID","target identity type or duplicate key");
    if(!target_text.empty()) {
      const auto parsed=ParseTypedUuid(UuidKind::object,target_text);
      if(!parsed.ok())return PolicyPackLoadError("SB-POLICY-PACK-GRANTS-INVALID","target identity");
      grant.target_uuid=parsed.value.value;
    }
    const bool subject_known =
        (grant.subject_kind == "role" && role_uuids.count(grant.subject_uuid) != 0) ||
        (grant.subject_kind == "group" && group_uuids.count(grant.subject_uuid) != 0);
    if (!subject_known) {
      return PolicyPackLoadError("SB-POLICY-PACK-GRANTS-INVALID",
                                 "unknown binary grant subject");
    }
    loaded.grants.push_back(std::move(grant));
  }
  image.grant_records = static_cast<u32>(loaded.grants.size());

  if (!ExtractArrayBody(profiles_json, "profiles", &array_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-INVALID", "profiles");
  }
  std::set<scratchbird::core::catalog::BootstrapPolicyArea> profile_areas;
  for (const std::string& object : SplitTopLevelObjects(array_body)) {
    PolicyProfileSeed profile;
    std::array<char,768> profile_labels;
    namespace c=scratchbird::core::catalog;
    const auto imported=c::ImportBootstrapPolicyProfileInto(object,profile_labels);
    if(!imported.ok()) {
      // 3b: an area or mode with no constant is refused at import now; it keeps
      // the class the coverage check gave it before (PROFILES-UNKNOWN).
      std::string area,mode;
      if((ExtractStringField(object,"area",&area)&&!c::BootstrapPolicyAreaFromImportText(area))||
          (ExtractStringField(object,"mode",&mode)&&!c::BootstrapPolicyModeFromImportText(mode)))
        return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-UNKNOWN","policy profile area or mode");
      return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-INVALID","profile schema");
    }
    profile.profile_uuid=imported.profile->profile_uuid;
    profile.area=imported.profile->area;profile.mode=imported.profile->mode;
    if (
        !definition_identities.insert(profile.profile_uuid).second||
        !profile_areas.insert(profile.area).second) {
      return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-INVALID", "profile");
    }
    if(profile.area==c::BootstrapPolicyArea::memory_resource_governance) {
      if(!imported.profile->resource_file||profile.mode!=c::BootstrapPolicyMode::configured_policy_required||
          !IsSafePackRelativePath(std::string(*imported.profile->resource_file)))
        return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-INVALID","memory configuration source required");
      const auto content=admitted_content.find(std::string(*imported.profile->resource_file));
      if(content==admitted_content.end())return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-INVALID","memory configuration is not in admitted manifest");
      PolicyMemoryConfigurationSeed memory;
      const auto parsed=c::ImportMemoryConfigurationInto(content->second,memory.labels);
      if(!parsed.ok()||parsed.settings->generation!=image.policy_generation)
        return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-INVALID","memory configuration schema, values or generation invalid");
      memory.values=*parsed.settings;
      memory.lengths={parsed.labels->policy_key.size(),parsed.labels->policy_name.size(),parsed.labels->provenance.size()};
      memory.values.profile_uuid=profile.profile_uuid;memory.values.policy_pack_uuid=image.policy_pack_uuid;
      memory.values.policy_pack_generation=image.policy_generation;
      loaded.memory_configuration=std::move(memory);
    }else if(imported.profile->resource_file)
      return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-INVALID","resource requires its owning typed configuration family");
    loaded.profiles.push_back(std::move(profile));
  }
  image.policy_profile_records = static_cast<u32>(loaded.profiles.size());
  image.policy_profile_areas.assign(profile_areas.begin(), profile_areas.end());
  if (!PolicyProfileAreasExactlyCovered(image.policy_profile_areas)) {
    return PolicyPackLoadError("SB-POLICY-PACK-PROFILES-UNKNOWN",
                               "policy profile area coverage");
  }

  u32 default_policy_schema_version = 0;
  u32 default_policy_generation = 0;
  u32 declared_default_policy_count = 0;
  bool default_policy_create_time_only = false;
  bool default_policy_post_create_authority = true;
  std::string default_policy_identity_authority;
  std::string default_policy_catalog_authority;
  if (!ExtractU32Field(default_policies_json, "schema_version", &default_policy_schema_version) ||
      !ExtractU32Field(default_policies_json, "policy_generation", &default_policy_generation) ||
      !ExtractU32Field(default_policies_json, "default_policy_count", &declared_default_policy_count) ||
      !ExtractBoolField(default_policies_json, "create_time_only", &default_policy_create_time_only) ||
      !ExtractBoolField(default_policies_json, "post_create_filesystem_authority", &default_policy_post_create_authority) ||
      !ExtractStringField(default_policies_json, "identity_authority", &default_policy_identity_authority) ||
      !ExtractStringField(default_policies_json, "catalog_authority", &default_policy_catalog_authority) ||
      default_policy_schema_version != 1 ||
      default_policy_generation != image.policy_generation ||
      declared_default_policy_count != RequiredDefaultPolicyKeys().size() ||
      !default_policy_create_time_only ||
      default_policy_post_create_authority ||
      default_policy_identity_authority != "uuid" ||
      default_policy_catalog_authority != "durable_catalog_after_create") {
    return PolicyPackLoadError("SB-POLICY-PACK-DEFAULT-POLICIES-INVALID",
                               "default_policy_catalog header");
  }
  if (!ExtractArrayBody(default_policies_json, "policies", &array_body)) {
    return PolicyPackLoadError("SB-POLICY-PACK-DEFAULT-POLICIES-INVALID",
                               "policies");
  }
  std::set<std::string> default_policy_keys;
  std::map<std::string, std::set<std::string>> default_policy_required_properties;
  for (const std::string& object : SplitTopLevelObjects(array_body)) {
    PolicyDefaultSeed policy;
    std::vector<std::string> required_properties = ExtractStringArrayField(object, "required_properties");
    const std::vector<std::string> authority_invariants = ExtractStringArrayField(object, "authority_invariants");
    const std::set<std::string> authority_set(authority_invariants.begin(), authority_invariants.end());
    if (!ExtractStringField(object, "policy_key", &policy.policy_key) ||
        !ExtractStringField(object, "default_profile", &policy.default_profile) ||
        !ExtractStringField(object, "state", &policy.state) ||
        !ExtractStringField(object, "override_class", &policy.override_class) ||
        !IsSafePolicyPackId(policy.policy_key) ||
        policy.default_profile.empty() ||
        (policy.state != "enabled" && policy.state != "fail_closed") ||
        (policy.override_class != "no_override" &&
         policy.override_class != "create_database_only" &&
         policy.override_class != "security_admin" &&
         policy.override_class != "sysarch" &&
         policy.override_class != "policy_defined" &&
         policy.override_class != "cluster_only") ||
        required_properties.empty() ||
        object.find("\"required\": true") == std::string::npos ||
        object.find("\"policy_generation\": 1") == std::string::npos ||
        object.find("\"created_txn\": \"tx1\"") == std::string::npos ||
        object.find("\"uuid_source\": \"fresh_uuidv7\"") == std::string::npos ||
        authority_set.count("policy_catalog_is_authority") == 0 ||
        authority_set.count("mga_visibility_required") == 0 ||
        authority_set.count("wal_not_authority") == 0 ||
        authority_set.count("parser_not_authority") == 0 ||
        authority_set.count("reference_not_authority") == 0 ||
        authority_set.count("uuid_order_not_finality") == 0 ||
        !default_policy_keys.insert(policy.policy_key).second) {
      return PolicyPackLoadError("SB-POLICY-PACK-DEFAULT-POLICIES-INVALID",
                                 policy.policy_key.empty() ? "policy" : policy.policy_key);
    }
    policy.required_properties = JoinComma(required_properties);
    default_policy_required_properties[policy.policy_key] =
        std::set<std::string>(required_properties.begin(), required_properties.end());
    loaded.default_policies.push_back(std::move(policy));
  }
  image.default_policy_records = static_cast<u32>(loaded.default_policies.size());
  if (!DefaultPolicyKeysExactlyCovered(default_policy_keys)) {
    return PolicyPackLoadError("SB-POLICY-PACK-DEFAULT-POLICIES-UNKNOWN",
                               "default policy key coverage");
  }
  if (image.role_records < 5 || image.group_records < 6 ||
      image.grant_records == 0 || image.policy_profile_records == 0 ||
      image.default_policy_records != RequiredDefaultPolicyKeys().size()) {
    return PolicyPackLoadError("SB-POLICY-PACK-MATERIALIZATION-INCOMPLETE",
                               "role/group/grant/profile/default-policy counts");
  }
  const auto policy_defaults_valid =
      ValidatePolicyDefaultsResource(policy_defaults_json,
                                     image.policy_generation,
                                     default_policy_required_properties);
  if (!policy_defaults_valid.ok()) {
    return policy_defaults_valid;
  }

  // Agent authority is OPTIONAL by design. It is not in the required-path list
  // above, so a pack predating it still loads and simply declares no agent
  // authority. When present it is validated strictly: a declared-but-malformed
  // file is a refusal, because silently dropping agent rights would provision
  // agents that cannot act and report success.
  const auto admitted_agent_authority =
      admitted_content.find("policies/agent_authority.json");
  if (admitted_agent_authority != admitted_content.end()) {
    const auto& agent_authority_json = admitted_agent_authority->second;
    std::string subject_resolution;
    std::string subject_kind;
    std::string effect;
    if (!ExtractStringField(agent_authority_json, "subject_resolution", &subject_resolution) ||
        !ExtractStringField(agent_authority_json, "subject_kind", &subject_kind) ||
        !ExtractStringField(agent_authority_json, "effect", &effect) ||
        subject_resolution != "agent_type_id" || subject_kind != "principal" ||
        effect != "allow") {
      return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                 "subject_resolution/subject_kind/effect");
    }
    std::string agent_array_body;
    if (!ExtractArrayBody(agent_authority_json, "agent_authority", &agent_array_body)) {
      return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                 "agent_authority");
    }
    std::set<std::string> seen_agent_types;
    for (const std::string& object : SplitTopLevelObjects(agent_array_body)) {
      PolicyAgentAuthoritySeed seed;
      if (!ExtractStringField(object, "agent_type_id", &seed.agent_type_id) ||
          !ExtractStringField(object, "authority_class", &seed.authority_class) ||
          seed.agent_type_id.empty() || seed.authority_class.empty() ||
          !IsValidPolicyPackAgentTypeIdKey(seed.agent_type_id) ||
          !seen_agent_types.insert(seed.agent_type_id).second) {
        return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                   seed.agent_type_id);
      }
      ExtractStringField(object, "deployment", &seed.deployment);
      seed.rights = ExtractStringArrayField(object, "rights");
      // An agent with no rights could not even authenticate, so an empty list
      // is a malformed declaration rather than a meaningful "no authority".
      if (seed.rights.empty()) {
        return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                   seed.agent_type_id + "/rights");
      }
      std::set<std::string> seen_rights;
      for (const auto& right : seed.rights) {
        // Shape only, deliberately: whether a right EXISTS is the engine's
        // authorization registry to answer, and this is the storage layer,
        // which carries no dependency on engine/internal_api and must not
        // acquire one for a validation. A right token is upper-case ASCII,
        // digits and underscores; anything else is a malformed pack.
        const bool well_formed =
            !right.empty() && right.size() <= 64 &&
            std::all_of(right.begin(), right.end(), [](unsigned char c) {
              return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            });
        if (!well_formed || !seen_rights.insert(right).second) {
          return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                     seed.agent_type_id + "/" + right);
        }
      }
      loaded.agent_authority.push_back(std::move(seed));
    }
    if (loaded.agent_authority.empty()) {
      return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                 "agent_authority declared no agents");
    }

    // Agent types and their task-group roles. Required alongside agent
    // authority: create provisions an agent's role membership from here, and
    // an agent with no role is a failed create, not a quieter one.
    std::string agent_types_body;
    if (!ExtractArrayBody(agent_authority_json, "agent_types", &agent_types_body)) {
      return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                 "agent_types");
    }
    std::map<Uuid, std::string> role_codes;
    for (const auto& role : loaded.roles) role_codes.emplace(role.role_uuid, role.role_code);
    std::set<std::string> seen_type_ids;
    for (const std::string& object : SplitTopLevelObjects(agent_types_body)) {
      PolicyAgentTypeSeed type;
      if (!ExtractStringField(object, "agent_type_id", &type.agent_type_id) ||
          !ExtractStringField(object, "runtime_layer", &type.runtime_layer) ||
          !ExtractStringField(object, "task_group", &type.task_group) ||
          !ExtractPolicyIdentity(object, "role_uuid", &type.role_uuid) ||
          type.task_group.empty() ||
          !IsValidPolicyPackAgentTypeIdKey(type.agent_type_id) ||
          !seen_type_ids.insert(type.agent_type_id).second) {
        return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                   "agent_types/" + type.agent_type_id);
      }
      const auto role = role_codes.find(type.role_uuid);
      if (role == role_codes.end()) {
        return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                   type.agent_type_id + "/role_uuid");
      }
      // A below-transaction reader never writes (owner direction 2026-10-29),
      // so an L1 type may only hold a READ role and nothing else may.
      auto ends_with = [](const std::string& v, std::string_view suffix) {
        return v.size() >= suffix.size() &&
               v.compare(v.size() - suffix.size(), suffix.size(), suffix) == 0;
      };
      const bool reader = type.runtime_layer == "L1";
      const bool layer_known = reader || type.runtime_layer == "L2" ||
                               type.runtime_layer == "L3" || type.runtime_layer == "L4";
      if (!layer_known || (reader ? !ends_with(role->second, "_READ")
                                  : !ends_with(role->second, "_WRITE"))) {
        return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                   type.agent_type_id + "/layer_role");
      }
      loaded.agent_types.push_back(std::move(type));
    }
    // Every non-cluster agent with declared authority must have a role.
    for (const auto& agent : loaded.agent_authority) {
      if (agent.deployment == "cluster") continue;
      if (seen_type_ids.count(agent.agent_type_id) == 0) {
        return PolicyPackLoadError("SB-POLICY-PACK-AGENT-AUTHORITY-INVALID",
                                   agent.agent_type_id + "/no_task_group_role");
      }
    }
  }
  if (auto refused = ParseNativePolicyFamilies(admitted_content, &loaded)) {
    return std::move(*refused);
  }

  return PolicyPackLoadOk(std::move(loaded));
}

CatalogRowsBuildResult AddTypedCatalogRecord(std::vector<CatalogPageRow>* rows,
                                             CatalogRecordKind kind,
                                             u32* ordinal,
                                             u64 identity_seed,
                                             std::string payload,
                                             TypedUuid parent_object_uuid = {},
                                             TypedUuid explicit_object_uuid = {}) {
  const auto descriptor = LookupCatalogRecordDescriptor(kind);
  if (!descriptor.ok()) {
    return CatalogRowsBuildError(descriptor.status, descriptor.diagnostic);
  }

  const auto row_uuid = GenerateEngineIdentityV7(UuidKind::row, identity_seed);
  if (!row_uuid.ok()) {
    return CatalogRowsBuildError(row_uuid.status, row_uuid.diagnostic);
  }

  CatalogTypedRecord record;
  record.header.kind = kind;
  record.header.row_uuid = row_uuid.value;
  if (descriptor.descriptor.requires_object_uuid) {
    if (explicit_object_uuid.valid()) {
      record.header.object_uuid = explicit_object_uuid;
    } else {
      const auto object_uuid = GenerateEngineIdentityV7(UuidKind::object, identity_seed + 1);
      if (!object_uuid.ok()) {
        return CatalogRowsBuildError(object_uuid.status, object_uuid.diagnostic);
      }
      record.header.object_uuid = object_uuid.value;
    }
  }
  record.header.parent_uuid = parent_object_uuid;
  if (kind == CatalogRecordKind::database) {
    // Its complete binary schema includes creator ordering metadata; never
    // prepend text to the value block or parse its UUID into a text field map.
    if (!scratchbird::core::catalog::DecodeCatalogDatabaseRecord(payload).ok()) {
      const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing", {}, "database_binary_payload_invalid");
      return CatalogRowsBuildError(refused.status, refused.diagnostic);
    }
  } else if (kind == CatalogRecordKind::filespace) {
    if (!scratchbird::core::catalog::DecodeCatalogFilespaceRecord(payload).ok()) {
      const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing", {}, "filespace_binary_payload_invalid");
      return CatalogRowsBuildError(refused.status, refused.diagnostic);
    }
  } else if (!scratchbird::core::catalog::IsCatalogSecurityRecordKind(kind) &&
             !scratchbird::core::catalog::IsCatalogBootstrapPolicyPayload(payload) &&
             !scratchbird::core::catalog::IsCatalogAgentBootstrapPayload(payload) &&
             !scratchbird::core::catalog::IsCatalogMemoryConfigurationPayload(payload) &&
             // Binary SBCV block. Prefixing it with creator_tx= text corrupts
             // the payload: the magic no longer leads, so the row decodes as
             // neither a binding nor anything else. Commitment for this record
             // travels in its own origin_transaction_uuid field, not a text
             // prefix, so it needs no creator_tx= line.
             !scratchbird::core::catalog::IsCatalogRuntimeAuthorityBindingPayload(payload) &&
             !scratchbird::core::catalog::IsCatalogMetricRetentionPolicyPayload(payload) &&
             !scratchbird::core::catalog::IsCatalogMetricVisibilityPolicyPayload(payload) &&
             kind != CatalogRecordKind::metric_label_schema &&
             kind != CatalogRecordKind::metric_current_value &&
             kind != CatalogRecordKind::metric_descriptor &&
             kind != CatalogRecordKind::storage_descriptor &&
             kind != CatalogRecordKind::schema &&
             kind != CatalogRecordKind::localized_name &&
             kind != CatalogRecordKind::localized_comment &&
             kind != CatalogRecordKind::charset &&
             kind != CatalogRecordKind::charset_alias &&
             kind != CatalogRecordKind::collation &&
             kind != CatalogRecordKind::timezone &&
             payload.find("creator_tx=") == std::string::npos) {
    payload = std::string("creator_tx=") + std::to_string(kBootstrapCatalogTransactionId) + "\n" + payload;
  }
  record.payload = std::move(payload);
  if ((kind == CatalogRecordKind::charset || kind == CatalogRecordKind::charset_alias ||
       kind == CatalogRecordKind::collation || kind == CatalogRecordKind::timezone) &&
      !scratchbird::core::catalog::CatalogResourcePayloadMatchesHeader(record)) {
    const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", {}, "resource_binary_payload_or_header_invalid");
    return CatalogRowsBuildError(refused.status, refused.diagnostic);
  }
  if (kind == CatalogRecordKind::schema &&
      !scratchbird::core::catalog::CatalogSchemaPayloadMatchesHeader(record)) {
    const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", {}, "schema_binary_payload_or_header_invalid");
    return CatalogRowsBuildError(refused.status, refused.diagnostic);
  }
  if ((kind == CatalogRecordKind::localized_name || kind == CatalogRecordKind::localized_comment) &&
      !LocalizedPayloadMatchesParent(record)) {
    const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", {}, "localized_binary_payload_or_parent_invalid");
    return CatalogRowsBuildError(refused.status, refused.diagnostic);
  }

  const auto encoded = EncodeCatalogTypedRecord(record, (*ordinal)++);
  if (!encoded.ok()) {
    return CatalogRowsBuildError(encoded.status, encoded.diagnostic);
  }
  rows->push_back(encoded.row);

  CatalogRowsBuildResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

CatalogRowsBuildResult AddSecurityCatalogRecord(
    std::vector<CatalogPageRow>* rows, u32* ordinal, u64 identity_seed,
    scratchbird::core::catalog::CatalogSecurityRecord record,
    TypedUuid parent_object_uuid,
    const TypedUuid& construction_transaction_uuid,
    scratchbird::core::platform::Uuid* created_object = nullptr) {
  namespace catalog = scratchbird::core::catalog;
  const auto primary_name = std::string(catalog::CatalogSecurityPrimaryIdentityName(record.kind));
  if (primary_name.empty()) {
    const auto error = LifecycleError("CATALOG.INVALID_INPUT",
        "catalog.security_record.invalid", {}, "security_record_kind_invalid");
    return CatalogRowsBuildError(error.status, error.diagnostic);
  }
  // Allocate at creation only. A supplied nil/malformed identity is never
  // replaced by a newly generated owner to make an invalid record succeed.
  if (!record.identities.contains(primary_name)) {
    const auto issued = GenerateEngineIdentityV7(UuidKind::object, identity_seed + 1);
    if (!issued.ok()) return CatalogRowsBuildError(issued.status, issued.diagnostic);
    record.identities.emplace(primary_name, issued.value.value);
  }
  if (construction_transaction_uuid.kind != UuidKind::transaction)
    return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),"CATALOG.INVALID_INPUT",
          "catalog.security_record.invalid",{},"construction_transaction_kind"));
  const auto [origin,inserted]=record.identities.emplace("origin_transaction_uuid", construction_transaction_uuid.value);
  if (!inserted && origin->second!=construction_transaction_uuid.value)
    return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),"CATALOG.INVALID_INPUT",
          "catalog.security_record.invalid",{},"construction_transaction_mismatch"));
  record.attributes.try_emplace("creator_tx", u64{kBootstrapCatalogTransactionId});
  const auto encoded = catalog::EncodeCatalogSecurityRecord(record);
  if (!encoded.ok()) {
    const auto error = LifecycleError("CATALOG.INVALID_INPUT",
        "catalog.security_record.invalid", {}, "security_binary_payload_invalid");
    return CatalogRowsBuildError(error.status, error.diagnostic);
  }
  TypedUuid object;
  object.kind = UuidKind::object;
  object.value = record.Identity(primary_name);
  const auto result = AddTypedCatalogRecord(rows, record.kind, ordinal, identity_seed,
      std::string(encoded.bytes.begin(), encoded.bytes.end()), parent_object_uuid, object);
  if (result.ok() && created_object) *created_object = object.value;
  return result;
}

CatalogRowsBuildResult AssignResourceSeedCatalogIdentities(
    ResourceSeedCatalogImage* image,
    u64 identity_seed) {
  CatalogRowsBuildResult result;
  result.status = DatabaseLifecycleOkStatus();
  if (image == nullptr) {
    return result;
  }

  u64 artifact_seed = identity_seed + 70000;
  for (auto& artifact : image->artifacts) {
    if (artifact.artifact_uuid.is_nil()) {
      const auto generated = GenerateEngineIdentityV7(UuidKind::object, artifact_seed++);
      if (!generated.ok()) return CatalogRowsBuildError(generated.status, generated.diagnostic);
      artifact.artifact_uuid = generated.value.value;
    }
  }
  if (image->minimal_bootstrap) return result;
  u64 charset_seed = identity_seed + 80000;
  for (auto& charset : image->charsets) {
    if (charset.resource_uuid.is_nil()) {
      const auto generated = GenerateEngineIdentityV7(UuidKind::object, charset_seed);
      if (!generated.ok()) {
        return CatalogRowsBuildError(generated.status, generated.diagnostic);
      }
      charset.resource_uuid = generated.value.value;
    } else {
      if (!scratchbird::core::uuid::IsEngineIdentityUuid(charset.resource_uuid))
        return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
            MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(), "RESOURCE.VALIDATION.FAILED",
                "resource.seed_pack.charset_descriptor_invalid"));
    }
    charset.resource_epoch = image->resource_epoch;
    charset.family_epoch = image->charset_epoch;
    charset.family_version = image->charset_version;
    charset.default_collation_uuid = {};
    charset_seed += 4;
  }

  u64 collation_seed = identity_seed + 90000;
  for (auto& collation : image->collations) {
    if (collation.resource_uuid.is_nil()) {
      const auto generated = GenerateEngineIdentityV7(UuidKind::object, collation_seed);
      if (!generated.ok()) {
        return CatalogRowsBuildError(generated.status, generated.diagnostic);
      }
      collation.resource_uuid = generated.value.value;
    } else {
      if (!scratchbird::core::uuid::IsEngineIdentityUuid(collation.resource_uuid))
        return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
            MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(), "RESOURCE.VALIDATION.FAILED",
                "resource.seed_pack.collation_descriptor_invalid"));
    }
    collation.resource_epoch = image->resource_epoch;
    collation.family_epoch = image->collation_epoch;
    collation.family_version = image->collation_version;
    ResourceSeedCharsetDescriptor* parent = nullptr;
    for (auto& charset : image->charsets) {
      if (charset.canonical_name == collation.charset_name) {
        parent = &charset;
        break;
      }
    }
    if (parent == nullptr || parent->resource_uuid.is_nil()) {
      return CatalogRowsBuildError(
          DatabaseLifecycleErrorStatus(),
          MakeDatabaseLifecycleDiagnostic(
              DatabaseLifecycleErrorStatus(),
              "RESOURCE.RELATIONSHIP.INVALID",
              "resource.seed_pack.collation_charset_missing",
              {},
              collation.canonical_name + ":" + collation.charset_name));
    }
    collation.charset_uuid = parent->resource_uuid;
    if (collation.default_for_charset) {
      if (!parent->default_collation_uuid.is_nil() &&
          parent->default_collation_uuid != collation.resource_uuid) {
        return CatalogRowsBuildError(
            DatabaseLifecycleErrorStatus(),
            MakeDatabaseLifecycleDiagnostic(
                DatabaseLifecycleErrorStatus(),
                "RESOURCE.RELATIONSHIP.AMBIGUOUS",
                "resource.seed_pack.default_collation_ambiguous",
                {},
                parent->canonical_name));
      }
      parent->default_collation_name = collation.canonical_name;
      parent->default_collation_uuid = collation.resource_uuid;
    }
    collation_seed += 4;
  }

  u64 timezone_seed=identity_seed+100000;
  for (auto& timezone:image->timezones) {
    if (timezone.resource_uuid.is_nil()) {
      const auto generated=GenerateEngineIdentityV7(UuidKind::object,timezone_seed++);
      if (!generated.ok()) return CatalogRowsBuildError(generated.status,generated.diagnostic);
      timezone.resource_uuid=generated.value.value;
    }
  }
  for (auto& alias : image->aliases) {
    alias.canonical_resource_uuid = {};
    if (alias.family == ResourceSeedFamily::charset) {
      for (const auto& charset : image->charsets) {
        if (charset.canonical_name == alias.canonical_name) {
          alias.canonical_resource_uuid = charset.resource_uuid;
          break;
        }
      }
    } else if (alias.family == ResourceSeedFamily::collation) {
      for (const auto& collation : image->collations) {
        if (collation.canonical_name == alias.canonical_name) {
          alias.canonical_resource_uuid = collation.resource_uuid;
          break;
        }
      }
    } else if (alias.family == ResourceSeedFamily::timezone_source || alias.family == ResourceSeedFamily::timezone_tables) {
      for (const auto& timezone:image->timezones) {
        if (timezone.canonical_name==alias.canonical_name) {alias.canonical_resource_uuid=timezone.resource_uuid;break;}
      }
    }
  }

  const auto validation = ValidateResourceSeedCatalogImage(*image, false);
  if (!validation.ok()) {
    return CatalogRowsBuildError(validation.status, validation.diagnostic);
  }
  return result;
}

CatalogRowsBuildResult AddLocalizedRecordPair(std::vector<CatalogPageRow>* rows,
                                              u32* ordinal,
                                              u64 identity_seed,
                                              TypedUuid target_object_uuid,
                                              std::string language_tag,
                                              std::string path,
                                              std::string name,
                                              std::string comment) {
  scratchbird::core::catalog::CatalogLocalizedNameRecord name_record;
  name_record.target_object_uuid = target_object_uuid;
  name_record.language = language_tag;
  name_record.path = std::move(path);
  name_record.name = std::move(name);
  name_record.name_class = 1;
  name_record.creator_transaction_number = kBootstrapCatalogTransactionId;
  scratchbird::core::catalog::CatalogLocalizedCommentRecord comment_record;
  comment_record.target_object_uuid = target_object_uuid;
  comment_record.language = std::move(language_tag);
  comment_record.comment = std::move(comment);
  comment_record.creator_transaction_number = kBootstrapCatalogTransactionId;
  // Encode both complete values before adding either catalog row.
  const auto name_binary = scratchbird::core::catalog::EncodeCatalogLocalizedName(name_record);
  const auto comment_binary = scratchbird::core::catalog::EncodeCatalogLocalizedComment(comment_record);
  if (!name_binary.ok() || !comment_binary.ok()) {
    const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", {}, "localized_binary_payload_invalid");
    return CatalogRowsBuildError(refused.status, refused.diagnostic);
  }
  const auto added = AddTypedCatalogRecord(rows, CatalogRecordKind::localized_name,
      ordinal, identity_seed, std::string(name_binary.bytes.begin(), name_binary.bytes.end()),
      target_object_uuid);
  if (!added.ok()) return added;
  return AddTypedCatalogRecord(rows, CatalogRecordKind::localized_comment,
      ordinal, identity_seed + 2, std::string(comment_binary.bytes.begin(), comment_binary.bytes.end()),
      target_object_uuid);
}

// SB_CREATE_REGISTERS_ALL_OBJECT_NAMES: a name entry alone, for objects create
// registers by lookup. No comment row is invented for them.
CatalogRowsBuildResult AddLocalizedName(std::vector<CatalogPageRow>* rows,
                                        u32* ordinal,
                                        u64 identity_seed,
                                        TypedUuid target_object_uuid,
                                        std::string language_tag,
                                        std::string path,
                                        std::string name) {
  scratchbird::core::catalog::CatalogLocalizedNameRecord name_record;
  name_record.target_object_uuid = target_object_uuid;
  name_record.language = std::move(language_tag);
  name_record.path = std::move(path);
  name_record.name = std::move(name);
  name_record.name_class = 1;
  name_record.creator_transaction_number = kBootstrapCatalogTransactionId;
  const auto name_binary = scratchbird::core::catalog::EncodeCatalogLocalizedName(name_record);
  if (!name_binary.ok()) {
    const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", {}, "localized_binary_payload_invalid");
    return CatalogRowsBuildError(refused.status, refused.diagnostic);
  }
  return AddTypedCatalogRecord(rows, CatalogRecordKind::localized_name,
      ordinal, identity_seed, std::string(name_binary.bytes.begin(), name_binary.bytes.end()),
      target_object_uuid);
}

std::optional<scratchbird::core::catalog::CatalogBootstrapPolicyPack> NativePolicyPackDefinition(
    const LoadedPolicySeedPack& pack,const TypedUuid& creator_transaction_uuid) {
  scratchbird::core::catalog::CatalogBootstrapPolicyPack native;
  native.policy_pack_uuid=pack.image.policy_pack_uuid;native.generation=pack.image.policy_generation;
  native.imported_schema_version=pack.image.schema_version;
  // 3b: the text id becomes the pack's reference name (native create) and the
  // version string is not carried; the status maps to its constant, once.
  const auto status=scratchbird::core::catalog::BootstrapSignatureStatusFromImportText(pack.image.signature_status);
  if(!status)return {};
  native.declared_signature_status=*status;
  native.create_time_only=pack.image.create_time_only;native.post_create_filesystem_authority=pack.image.post_create_filesystem_authority;
  native.local_password_only=pack.image.local_password_only;native.origin_transaction_uuid=creator_transaction_uuid;
  native.origin_local_transaction_id=kBootstrapCatalogTransactionId;
  native.declared_counts={pack.image.security_provider_records,pack.image.enabled_local_password_provider_records,
      pack.image.external_provider_disabled_records,pack.image.role_records,pack.image.group_records,
      pack.image.group_membership_records,pack.image.grant_records,pack.image.policy_profile_records,pack.image.default_policy_records};
  if(!IsSha256Hex(pack.image.content_sha256))return {};
  const auto nibble=[](char v)->unsigned{return v<='9'?v-'0':v<='F'?v-'A'+10:v-'a'+10;};
  for(std::size_t n=0;n<native.content_sha256.size();++n)
    native.content_sha256[n]=static_cast<scratchbird::core::platform::byte>(
        (nibble(pack.image.content_sha256[2*n])<<4)|nibble(pack.image.content_sha256[2*n+1]));
  return native;
}
scratchbird::core::catalog::CatalogBootstrapSecurityProvider NativePolicyProviderDefinition(
    const LoadedPolicySeedPack& pack,const PolicyProviderSeed& provider,const TypedUuid& tx) {
  scratchbird::core::catalog::CatalogBootstrapSecurityProvider native;
  native.provider_uuid=provider.provider_uuid;native.policy_pack_uuid=pack.image.policy_pack_uuid;
  native.generation=native.policy_pack_generation=pack.image.policy_generation;
  native.family=provider.family;native.enabled_by_default=provider.enabled_by_default;
  native.external_provider=provider.external_provider;native.authority=provider.authority;
  native.verifier_policy=provider.verifier_policy;native.origin_transaction_uuid=tx;
  native.origin_local_transaction_id=kBootstrapCatalogTransactionId;return native;
}
scratchbird::core::catalog::CatalogBootstrapPolicyProfile NativePolicyProfileDefinition(
    const LoadedPolicySeedPack& pack,const PolicyProfileSeed& profile,const TypedUuid& tx,
    std::optional<Uuid> memory_identity) {
  scratchbird::core::catalog::CatalogBootstrapPolicyProfile native;
  native.profile_uuid=profile.profile_uuid;native.policy_pack_uuid=pack.image.policy_pack_uuid;
  native.generation=native.policy_pack_generation=pack.image.policy_generation;
  native.area=profile.area;native.mode=profile.mode;
  if(pack.memory_configuration&&profile.profile_uuid==pack.memory_configuration->values.profile_uuid) {
    native.resource_definition_uuid=memory_identity;
    native.resource_definition_generation=pack.memory_configuration->values.generation;
  }
  native.origin_transaction_uuid=tx;native.origin_local_transaction_id=kBootstrapCatalogTransactionId;return native;
}
scratchbird::core::catalog::CatalogMemoryConfiguration NativeMemoryConfigurationDefinition(
    const LoadedPolicySeedPack& pack,const Uuid& identity,const TypedUuid& tx) {
  auto memory=pack.memory_configuration->Borrow();memory.configuration_uuid=identity;
  memory.origin_transaction_uuid=tx;memory.origin_local_transaction_id=kBootstrapCatalogTransactionId;return memory;
}

scratchbird::core::catalog::CatalogSecurityRecord NativeImportedSecurityDefinition(
    CatalogRecordKind kind,const Uuid& identity,const LoadedPolicySeedPack& pack,
    const TypedUuid& origin) {
  namespace c=scratchbird::core::catalog;
  c::CatalogSecurityRecord record;
  record.kind=kind;
  record.identities={{std::string(c::CatalogSecurityPrimaryIdentityName(kind)),identity},
      {"policy_pack_uuid",pack.image.policy_pack_uuid},{"origin_transaction_uuid",origin.value}};
  record.attributes={{"creator_tx",u64{kBootstrapCatalogTransactionId}},
      {"created_txn",u64{kBootstrapCatalogTransactionId}},
      {"policy_generation",u64{pack.image.policy_generation}},
      {"loaded_at_database_create",true},{"identity_authority","uuid"},{"engine_owned",true}};
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeImportedRoleDefinition(
    const LoadedPolicySeedPack& pack,const PolicyRoleSeed& role,const TypedUuid& origin) {
  auto record=NativeImportedSecurityDefinition(CatalogRecordKind::role_account,role.role_uuid,pack,origin);
  record.attributes.emplace("role_code",role.role_code);
  record.attributes.emplace("description",role.description);
  record.attributes.emplace("default_assignment",role.default_assignment);
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeImportedGroupDefinition(
    const LoadedPolicySeedPack& pack,const PolicyGroupSeed& group,const TypedUuid& origin) {
  auto record=NativeImportedSecurityDefinition(CatalogRecordKind::group_account,group.group_uuid,pack,origin);
  record.attributes.emplace("group_code",group.group_code);
  record.attributes.emplace("description",group.description);
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeImportedMembershipDefinition(
    const LoadedPolicySeedPack& pack,const PolicyGroupMembershipSeed& membership,
    const Uuid& identity,const TypedUuid& origin) {
  auto record=NativeImportedSecurityDefinition(CatalogRecordKind::grant_record,identity,pack,origin);
  record.identities.emplace("membership_uuid",identity);
  record.identities.emplace("member_uuid",membership.member_uuid);
  record.identities.emplace("parent_uuid",membership.parent_uuid);
  record.attributes.emplace("grant_class","group_membership");
  record.attributes.emplace("member_kind",membership.member_kind);
  record.attributes.emplace("parent_kind",membership.parent_kind);
  record.attributes.emplace("effect","allow");
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeImportedGrantDefinition(
    const LoadedPolicySeedPack& pack,const PolicyGrantSeed& grant,const TypedUuid& origin) {
  auto record=NativeImportedSecurityDefinition(CatalogRecordKind::grant_record,grant.grant_uuid,pack,origin);
  record.identities.emplace("subject_uuid",grant.subject_uuid);
  if(grant.target_uuid)record.identities.emplace("target_uuid",*grant.target_uuid);
  record.attributes.emplace("grant_class","privilege");
  record.attributes.emplace("subject_kind",grant.subject_kind);
  record.attributes.emplace("right",grant.right);
  record.attributes.emplace("effect",grant.effect);
  return record;
}

CatalogRowsBuildResult MaterializePolicySeedPackRows(std::vector<CatalogPageRow>* rows,
                                                     u32* ordinal,
                                                     u64 identity_seed,
                                                     TypedUuid database_object_uuid,
                                                     TypedUuid security_parent_uuid,
                                                     const LoadedPolicySeedPack& pack,
                                                     const TypedUuid& creator_transaction_uuid) {
  if (!pack.image.active) {
    CatalogRowsBuildResult result;
    result.status = DatabaseLifecycleOkStatus();
    return result;
  }

  namespace c=scratchbird::core::catalog;
  const auto native_pack=NativePolicyPackDefinition(pack,creator_transaction_uuid);
  if(!native_pack)return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
      MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),"SB-POLICY-PACK-MANIFEST-FIELD-INVALID",
          "storage.database_lifecycle.policy_pack_invalid",{},"native pack content digest"));
  std::array<scratchbird::core::platform::byte,2048> pack_backing;
  const auto encoded_pack=c::EncodeCatalogBootstrapPolicyPackInto(*native_pack,pack_backing);
  if(!encoded_pack.ok())return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
      MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),"SB-POLICY-PACK-MANIFEST-FIELD-INVALID",
          "storage.database_lifecycle.policy_pack_invalid",{},"native pack declaration"));
  const std::string pack_payload(encoded_pack.bytes.begin(),encoded_pack.bytes.end());
  rows->push_back(Row(CatalogPageRowKind::policy_seed_pack, (*ordinal)++, pack_payload));

  const TypedUuid policy_pack_uuid{UuidKind::object,pack.image.policy_pack_uuid};
  auto typed = AddTypedCatalogRecord(rows,
                                     CatalogRecordKind::policy,
                                     ordinal,
                                     identity_seed,
                                     pack_payload,
                                     database_object_uuid,
                                     policy_pack_uuid);
  if (!typed.ok()) { return typed; }

  u64 seed = identity_seed + 100;
  for (const auto& provider : pack.providers) {
    namespace c=scratchbird::core::catalog;
    const auto native=NativePolicyProviderDefinition(pack,provider,creator_transaction_uuid);
    std::array<scratchbird::core::platform::byte,2048> backing;
    const auto encoded=c::EncodeCatalogBootstrapSecurityProviderInto(native,backing);
    if(!encoded.ok())return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
          "SB-POLICY-PACK-PROVIDERS-INVALID","storage.database_lifecycle.policy_pack_invalid",{},"native provider definition"));
    typed=AddTypedCatalogRecord(rows,CatalogRecordKind::policy,ordinal,seed,
        std::string(encoded.bytes.begin(),encoded.bytes.end()),security_parent_uuid,
        TypedUuid{UuidKind::object,provider.provider_uuid});
    if(!typed.ok())return typed;
    seed+=4;
  }
  for (const auto& role : pack.roles) {
    auto record=NativeImportedRoleDefinition(pack,role,creator_transaction_uuid);
    typed = AddSecurityCatalogRecord(rows, ordinal, seed, std::move(record),
                                     security_parent_uuid, creator_transaction_uuid);
    if (!typed.ok()) { return typed; }
    seed += 4;
  }

  for (const auto& group : pack.groups) {
    auto record=NativeImportedGroupDefinition(pack,group,creator_transaction_uuid);
    typed = AddSecurityCatalogRecord(rows, ordinal, seed, std::move(record),
                                     security_parent_uuid, creator_transaction_uuid);
    if (!typed.ok()) { return typed; }
    seed += 4;
  }

  for (const auto& membership : pack.memberships) {
    const auto issued=GenerateEngineIdentityV7(UuidKind::object,seed+1);
    if(!issued.ok())return CatalogRowsBuildError(issued.status,issued.diagnostic);
    auto record=NativeImportedMembershipDefinition(pack,membership,issued.value.value,creator_transaction_uuid);
    typed = AddSecurityCatalogRecord(rows, ordinal, seed, std::move(record),
                                     security_parent_uuid, creator_transaction_uuid);
    if (!typed.ok()) { return typed; }
    seed += 4;
  }

  for (const auto& grant : pack.grants) {
    auto record=NativeImportedGrantDefinition(pack,grant,creator_transaction_uuid);
    typed = AddSecurityCatalogRecord(rows, ordinal, seed, std::move(record),
                                     security_parent_uuid, creator_transaction_uuid);
    if (!typed.ok()) { return typed; }
    seed += 4;
  }

  std::optional<Uuid> memory_configuration_uuid;
  if(pack.memory_configuration) {
    const auto identity=GenerateEngineIdentityV7(UuidKind::object,seed);
    if(!identity.ok())return CatalogRowsBuildError(identity.status,identity.diagnostic);
    const auto memory=NativeMemoryConfigurationDefinition(pack,identity.value.value,creator_transaction_uuid);
    std::array<scratchbird::core::platform::byte,2048> backing;
    const auto encoded=c::EncodeCatalogMemoryConfigurationInto(memory,backing);
    if(!encoded.ok())return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),"SB-POLICY-PACK-PROFILES-INVALID",
          "storage.database_lifecycle.policy_pack_invalid",{},"native memory configuration"));
    typed=AddTypedCatalogRecord(rows,CatalogRecordKind::config_profile,ordinal,seed,
        std::string(encoded.bytes.begin(),encoded.bytes.end()),database_object_uuid,identity.value);
    if(!typed.ok())return typed;
    memory_configuration_uuid=memory.configuration_uuid;seed+=4;
  }
  for (const auto& profile : pack.profiles) {
    namespace c=scratchbird::core::catalog;
    const auto native=NativePolicyProfileDefinition(pack,profile,creator_transaction_uuid,memory_configuration_uuid);
    std::array<scratchbird::core::platform::byte,2048> backing;
    const auto encoded=c::EncodeCatalogBootstrapPolicyProfileInto(native,backing);
    if(!encoded.ok())return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
          "SB-POLICY-PACK-PROFILES-INVALID","storage.database_lifecycle.policy_pack_invalid",{},"native profile declaration"));
    typed=AddTypedCatalogRecord(rows,CatalogRecordKind::policy,ordinal,seed,
        std::string(encoded.bytes.begin(),encoded.bytes.end()),database_object_uuid,
        TypedUuid{UuidKind::object,profile.profile_uuid});
    if(!typed.ok())return typed;
    seed+=4;
  }
  CatalogRowsBuildResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

struct BootstrapRecordSeed {
  CatalogRecordKind kind = CatalogRecordKind::unknown;
  std::string payload;
};

struct DefaultPolicySeed {
  const char* policy_key;
  const char* default_profile;
  const char* state;
  const char* override_class;
  const char* required_properties;
};

std::string PolicyClassFromKey(const char* policy_key) {
  const std::string key(policy_key == nullptr ? "" : policy_key);
  const std::size_t split = key.find('.');
  return split == std::string::npos ? key : key.substr(0, split);
}

std::string PolicyClassFromKey(const std::string& policy_key) {
  const std::size_t split = policy_key.find('.');
  return split == std::string::npos ? policy_key : policy_key.substr(0, split);
}

std::vector<BootstrapRecordSeed> FallbackDefaultRegistryPolicyRecords() {
  static constexpr std::array<DefaultPolicySeed, 58> kPolicies = {{
      {"policy.catalog.bootstrap", "strict_v1", "enabled", "no_override", "generation_start,missing_policy,unknown_policy,mutation_requires_audit,policy_rows_uuidv7"},
      {"database.identity", "uuidv7_local_v1", "enabled", "no_override", "database_uuid,row_uuid,name_uuid_registry,uuid_order_not_finality"},
      {"database.create.failure_cleanup", "remove_or_quarantine_v1", "enabled", "no_override", "on_tx1_failure,preserve_evidence,guess_identity=false"},
      {"database.bootstrap.tx1", "system_structure_seed_v1", "enabled", "no_override", "tx_number,sys_schema,users_schema,users_public,remote_schema,emulated_schema,cluster_schema"},
      {"database.first_open.tx2_activation", "runtime_activation_v1", "enabled", "no_override", "tx_number,start_agents_after_tx2,start_ipc_after_policy_load,ordinary_work_before_tx2"},
      {"schema.bootstrap.roots", "local_roots_v1", "enabled", "no_override", "roots,cluster_roots,all_objects_uuidv7,common_name_uuid_tables"},
      {"security.authority_selection", "database_local_internal_v1", "enabled", "create_database_only", "authority_class,fallback_security_database,no_security_database_policy,embedded_bootstrap_allowed"},
      {"security.authentication_provider", "engine_hash_provider_v1", "enabled", "security_admin", "plugin_required,cleartext_password_storage,compare_password_hash,provider_failure"},
      {"security.bootstrap_password", "must_change_or_replace_v1", "enabled", "security_admin", "initial_sysarch_equivalent,password_policy,default_password_allowed,hash_only"},
      {"security.authorization_default", "default_deny_explicit_allow_v1", "enabled", "security_admin", "default_action,grant_sources,deny_rules_supported,hidden_object_disclosure"},
      {"security.principal_role_group_seed", "sysarch_public_user_home_v1", "enabled", "no_override", "bootstrap_sysarch_equivalent,public_group,users_public_schema,new_user_home_schema"},
      {"security.user_home_schema", "users_tree_default_v1", "enabled", "create_database_only", "home_root,default_home_path,allow_alternate_home_root,cluster_users"},
      {"security.audit", "security_activity_audit_v1", "enabled", "security_admin", "audit_security_events,audit_policy_mutation,audit_create_database,tamper_evidence,failure_behavior"},
      {"security.redaction", "least_disclosure_v1", "enabled", "security_admin", "client_default,operator_requires_right,protected_material,parser_sql_text"},
      {"security.protected_material", "reference_only_v1", "enabled", "sysarch", "store_secret_material,secret_refs_allowed,key_release_requires_authority,diagnostic_redaction"},
      {"security.encryption_key_admission", "unencrypted_default_key_required_if_encrypted_v1", "enabled", "create_database_only", "database_encryption_default,filespace_key_from_database,encrypted_open_without_key,key_cache_purge_on_shutdown"},
      {"configuration.source_precedence", "compiled_then_durable_v1", "enabled", "no_override", "pre_mount_order,post_mount_durable_wins,silent_fallback_on_invalid,unknown_key"},
      {"configuration.override_reload", "safe_reload_v1", "enabled", "sysarch", "bootstrap_override_after_mount,reload_requires_generation,stale_policy,unsafe_reload"},
      {"resource.seed_i18n", "required_seed_v1", "enabled", "create_database_only", "timezone,charset,collation,locale,missing_resource_blocks_ordinary_open"},
      {"resource.signature_provenance", "unsigned_local_seed_allowed_v1", "enabled", "create_database_only", "pack_signature_required,source_hash_required,version_required,unsupported_version"},
      {"storage.filespace_profile", "single_active_primary_v1", "enabled", "create_database_only", "first_filespace_uuid,active_primary_required,secondary_filespaces,path_not_identity"},
      {"storage.filespace_lifecycle", "strict_identity_v1", "enabled", "sysarch", "stale_missing_duplicate,verify_no_repair_without_authority,drop_active_pins,quarantine_on_ambiguous"},
      {"storage.allocation_freespace_pagemap", "durable_map_v1", "enabled", "no_override", "free_space_map,page_ownership,reusable_space_after_mga_cleanup,physical_order_not_authority"},
      {"lifecycle.ownership_stale_owner", "exclusive_owner_v1", "enabled", "no_override", "single_owner,heartbeat_required,ambiguous_owner,stale_proof_required"},
      {"lifecycle.recovery_dirty_open", "mga_recovery_first_v1", "enabled", "sysarch", "clean_open,dirty_open,ambiguous,corrupt,wal_not_authority"},
      {"lifecycle.maintenance_restricted", "authorized_fence_v1", "enabled", "sysarch", "enter_requires_authority,ordinary_attach_blocked,verify_allowed,repair_requires_explicit_authority"},
      {"lifecycle.shutdown_graceful_drain", "drain_then_close_v1", "enabled", "sysarch", "default_drain_ms,fence_new_work,notify_associated_components,close_after_commit_or_rollback,timeout_without_force"},
      {"lifecycle.shutdown_force", "explicit_force_only_v1", "enabled", "sysarch", "implicit_escalation,terminate_target_database_scope_only,preserve_mga_recovery_evidence,unrelated_database_protected"},
      {"transaction.admission", "engine_mga_admission_v1", "enabled", "no_override", "requires_ownership,requires_security,requires_policy_generation,requires_catalog_snapshot,requires_filespace_valid"},
      {"transaction.default_isolation_snapshot", "read_committed_mga_snapshot_v1", "enabled", "create_database_only", "default_isolation,snapshot_source,security_epoch_captured,catalog_epoch_captured"},
      {"transaction.commit_durability", "inventory_sync_v1", "enabled", "no_override", "commit_authority,success_after_sync_policy,wal_finality,cache_flush_not_finality"},
      {"transaction.rollback_savepoint_limbo", "mga_owned_v1", "enabled", "no_override", "rollback_engine_owned,savepoints_transaction_local,disconnect_unknown_outcome,limbo_requires_recovery_policy"},
      {"transaction.mga_gc_retention", "safe_bounded_cleanup_v1", "enabled", "sysarch", "cleanup_requires_horizon,backup_hold_respected,archive_hold_respected,unknown_outcome_protected,bounded_memory"},
      {"concurrency.lock_wait_deadlock", "bounded_wait_v1", "enabled", "policy_defined", "default_lock_wait_ms,deadlock_detection,disconnect_cleanup,victim_policy"},
      {"cache.checkpoint_preload_flush", "evidence_not_finality_v1", "enabled", "no_override", "preload_after_tx2,flush_on_shutdown,checkpoint_is_clean_close_evidence_only,cache_not_finality"},
      {"backup.archive_restore_snapshot_shadow", "engine_owned_no_live_shortcut_v1", "enabled", "sysarch", "backup_requires_engine_path,live_file_shortcut,restore_inspection_mode,legal_hold_respected"},
      {"workload.resource_quota", "safe_local_default_v1", "enabled", "policy_defined", "max_connections,max_active_requests,max_open_cursors_per_session,memory_pressure"},
      {"temp.spill_workspace", "bounded_cleanup_v1", "enabled", "policy_defined", "temp_catalog_durable,cleanup_on_commit,cleanup_on_rollback,cleanup_on_disconnect,spill_encryption"},
      {"session.disconnect_timeout", "explicit_unknown_outcome_v1", "enabled", "policy_defined", "idle_timeout_ms,statement_timeout_ms,disconnect_does_not_commit,unknown_outcome_message_vector"},
      {"server.route_listener_startup", "local_disabled_until_configured_v1", "enabled", "create_database_only", "network_listener_default,loopback_default,native_port,start_after_security_policy"},
      {"listener.bind_tls_pool", "secure_bind_v1", "enabled", "policy_defined", "tls_required_for_inet,unix_socket_allowed_local,parser_pool_min,parser_pool_max,reuseaddr_policy"},
      {"parser.package_admission", "registered_packages_only_v1", "enabled", "policy_defined", "unregistered_parser,sbsql_profile,reference_profile,parser_auth_authority"},
      {"ipc.frame_auth_backpressure", "authenticated_framed_v1", "enabled", "policy_defined", "max_frame_bytes,malformed_frame,backpressure,endpoint_descriptor_required"},
      {"udr.extension_trust_resource", "cxx_registered_only_v1", "enabled", "policy_defined", "trusted_udr_language,dynamic_load_requires_policy,resource_limits,unload_or_quiesce_required"},
      {"executable.side_effect", "side_effects_disabled_by_default_v1", "enabled", "policy_defined", "routine_side_effects,trigger_side_effects,external_outbox_requires_policy,definer_rights"},
      {"sequence.generator_cache", "bounded_nonfinality_cache_v1", "enabled", "policy_defined", "default_cache_size,cache_not_transaction_finality,crash_gaps_allowed,reference_mapping_requires_profile"},
      {"event.queue_notification", "bounded_volatile_default_v1", "enabled", "policy_defined", "max_payload_bytes,max_queued_events,retention_seconds,overflow_behavior,security_filtering"},
      {"diagnostics.message_vector", "canonical_redacted_v1", "enabled", "no_override", "raw_strings_forbidden,redaction_required,reference_mapping_generic_on_failure,correlation_id_required"},
      {"observability.metrics_log", "local_metrics_enabled_v1", "enabled", "policy_defined", "metrics_enabled,flush_interval_ms,local_root,cluster_metrics_absent_without_cluster,private_paths_redacted"},
      {"support.bundle", "disabled_until_authorized_v1", "enabled", "sysarch", "default_enabled,requires_operator_right,redaction_required,retention_days,protected_material_excluded"},
      {"evidence.retention", "audit_minimum_v1", "enabled", "security_admin", "lifecycle_evidence_days,security_audit_days,diagnostic_evidence_days,legal_hold_overrides_cleanup"},
      {"job.scheduler", "start_after_tx2_v1", "enabled", "policy_defined", "normal_jobs_after_tx2,startup_recovery_jobs_first,maintenance_participation,failure_policy,retry_backoff_ms"},
      {"capability.feature_gate", "installed_enabled_else_fail_closed_v1", "enabled", "sysarch", "unknown_capability,edition_gate_required,parser_profile_requires_package,downgrade_refusal"},
      {"upgrade.migration_refusal", "explicit_supported_only_v1", "enabled", "sysarch", "unknown_format,ambiguous_identity,supported_migration_requires_plan,guess_identity=false"},
      {"admin.management_command_authorization", "sysarch_or_delegated_v1", "enabled", "sysarch", "lifecycle_commands_require_authority,force_shutdown_requires_explicit_right,inspect_redacted_by_default,audit_required"},
      {"reference.emulation_profile", "strict_not_authority_v1", "enabled", "no_override", "reference_sql_exec_inside_engine,unsupported_reference_feature,reference_catalog_overlay_not_authority,cross_dialect_dependency"},
      {"replication.cdc_changefeed_boundary", "disabled_fail_closed_v1", "fail_closed", "cluster_only", "replication_enabled,cdc_enabled,changefeed_enabled,live_ingest_enabled,slot_create,publication_create"},
      {"cluster.boundary_fail_closed", "standalone_fail_closed_v1", "enabled", "cluster_only", "cluster_schema_created,cluster_metrics_created,cluster_routes,cluster_transactions,cluster_agents"},
  }};

  std::vector<BootstrapRecordSeed> records;
  records.reserve(kPolicies.size());
  for (const auto& policy : kPolicies) {
    records.push_back({CatalogRecordKind::policy,
                       KeyValuePayload({{"policy_key", policy.policy_key},
                                        {"policy_name", policy.policy_key},
                                        {"policy_class", PolicyClassFromKey(policy.policy_key)},
                                        {"default_profile", policy.default_profile},
                                        {"state", policy.state},
                                        {"override_class", policy.override_class},
                                        {"required_properties", policy.required_properties},
                                        {"policy_generation", "1"},
                                        {"created_txn", std::to_string(kBootstrapCatalogTransactionId)},
                                        {"tx1_seed_required", "1"},
                                        {"uuid_source", "fresh_uuidv7"},
                                        {"mga_visibility_required", "1"},
                                        {"engine_owned", "1"}})});
  }
  return records;
}

std::vector<BootstrapRecordSeed> PackDefaultRegistryPolicyRecords(const LoadedPolicySeedPack& pack) {
  std::vector<BootstrapRecordSeed> records;
  if (!pack.image.active) {
    return FallbackDefaultRegistryPolicyRecords();
  }
  records.reserve(pack.default_policies.size());
  for (const auto& policy : pack.default_policies) {
    records.push_back({CatalogRecordKind::policy,
                       KeyValuePayload({{"policy_key", policy.policy_key},
                                        {"policy_name", policy.policy_key},
                                        {"policy_class", PolicyClassFromKey(policy.policy_key)},
                                        {"default_profile", policy.default_profile},
                                        {"state", policy.state},
                                        {"override_class", policy.override_class},
                                        {"required_properties", policy.required_properties},
                                        {"policy_generation", std::to_string(pack.image.policy_generation)},
                                        {"created_txn", std::to_string(kBootstrapCatalogTransactionId)},
                                        {"tx1_seed_required", "1"},
                                        {"uuid_source", "fresh_uuidv7"},
                                        {"mga_visibility_required", "1"},
                                        {"engine_owned", "1"},
                                        {"policy_pack_uuid", scratchbird::core::uuid::UuidToString(pack.image.policy_pack_uuid)},
                                        {"policy_pack_version", pack.image.policy_pack_version},
                                        {"loaded_at_database_create", "1"},
                                        {"catalog_authority", "durable_catalog_after_create"}})});
  }
  return records;
}

std::vector<BootstrapRecordSeed> DefaultBootstrapCatalogRecords(const LoadedPolicySeedPack& policy_seed_pack) {
  std::vector<BootstrapRecordSeed> records = PackDefaultRegistryPolicyRecords(policy_seed_pack);
  const std::array<BootstrapRecordSeed, 9> additional_records = {{
      {CatalogRecordKind::config_profile, KeyValuePayload({{"profile_name", "default_local_node_profile"}, {"scope", "local_database"}, {"unsafe_combinations_fail_closed", "1"}})},
      {CatalogRecordKind::masking_policy, KeyValuePayload({{"policy_name", "default_no_unmask_without_grant"}, {"unmask_requires_explicit_right", "1"}})},
      {CatalogRecordKind::rls_policy, KeyValuePayload({{"policy_name", "default_rls_engine_authority"}, {"parser_authority", "0"}, {"fail_closed", "1"}})},
      {CatalogRecordKind::udr_package, KeyValuePayload({{"package_name", "system_builtin_udr_registry"}, {"trusted_engine_side", "1"}, {"registered", "1"}})},
      {CatalogRecordKind::parser_package, KeyValuePayload({{"package_name", "sbsql_parser_package"}, {"legacy_alias", "native_v3_parser_package"}, {"trusted", "0"}, {"one_instance_per_connection", "1"}})},
      {CatalogRecordKind::sblr_module, KeyValuePayload({{"module_name", "system_bootstrap_sblr"}, {"contains_sql_text", "0"}, {"engine_validated", "1"}})},
      {CatalogRecordKind::table_descriptor, KeyValuePayload({{"table_name", "sys.catalog.bootstrap_objects"}, {"system_table", "1"}, {"typed_catalog_records", "1"}})},
      {CatalogRecordKind::index_descriptor, KeyValuePayload({{"index_name", "sys.catalog.bootstrap_object_uuid_idx"}, {"system_index", "1"}, {"key", "object_uuid"}})},
      {CatalogRecordKind::toast_reference, KeyValuePayload({{"reference_name", "resource_seed_large_value_policy"}, {"page_type", "blob"}, {"content_addressed", "1"}})},
  }};
  records.insert(records.end(), additional_records.begin(), additional_records.end());
  return records;
}

scratchbird::core::catalog::CatalogSecurityRecord NativeBootstrapDefinition(
    CatalogRecordKind kind,const Uuid& identity,const TypedUuid& origin,u64 policy_generation) {
  namespace c=scratchbird::core::catalog;
  c::CatalogSecurityRecord record;
  record.kind=kind;
  record.identities={{std::string(c::CatalogSecurityPrimaryIdentityName(kind)),identity},
      {"origin_transaction_uuid",origin.value}};
  record.attributes={{"creator_tx",u64{kBootstrapCatalogTransactionId}},
      {"policy_generation",policy_generation},{"security_context_authority_version",u64{1}},
      {"security_context_generation",u64{1}},{"identity_authority","uuid"},
      {"create_time_only",true},{"active",true}};
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeBootstrapRoleDefinition(
    const TypedUuid& origin,u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::role_account,kCanonicalSysarchRoleIdentity,origin,policy_generation);
  record.attributes.emplace("role_code","ROLE_SYSARCH");
  record.attributes.emplace("authority_class","engine_owned_sysarch");
  record.attributes.emplace("engine_owned",true);record.attributes.emplace("immutable",true);
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeBootstrapPrincipalDefinition(
    const Uuid& identity,std::string_view name,std::string_view fingerprint,const TypedUuid& origin,u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::user_account,identity,origin,policy_generation);
  record.attributes.emplace("principal_name",std::string(name));
  record.attributes.emplace("credential_fingerprint",std::string(fingerprint));
  record.attributes.emplace("kind","user");record.attributes.emplace("principal_kind","user");
  record.attributes.emplace("security_generation",u64{1});record.attributes.emplace("bootstrap_principal",true);
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeBootstrapMembershipDefinition(
    const Uuid& identity,const Uuid& principal,const TypedUuid& origin,u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::grant_record,identity,origin,policy_generation);
  record.identities.emplace("membership_uuid",identity);record.identities.emplace("member_uuid",principal);
  record.identities.emplace("principal_uuid",principal);record.identities.emplace("parent_uuid",kCanonicalSysarchRoleIdentity);
  record.identities.emplace("role_uuid",kCanonicalSysarchRoleIdentity);
  record.attributes.emplace("grant_class","role_membership");record.attributes.emplace("member_kind","principal");
  record.attributes.emplace("parent_kind","role");record.attributes.emplace("security_generation",u64{1});
  return record;
}
// The L5 principal: the database identity, a member of SYSARCH
// (appendix-agent-security-roles.md, D5/D14). Marked by this authority class so
// the bootstrap validator can tell its SYSARCH membership from the owner's.
constexpr std::string_view kL5AuthorityClass = "l5_database";
// Used when the caller names no internal service principal. Owner may rename.
constexpr std::string_view kDefaultL5PrincipalName = "sb_internal_service";
scratchbird::core::catalog::CatalogSecurityRecord NativeLocalServicePrincipalDefinition(
    const NativeInitialLocalServiceIdentity& service,const TypedUuid& origin,u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::user_account,service.principal_uuid,origin,policy_generation);
  record.attributes["create_time_only"]=false;
  record.attributes.emplace("principal_name",std::string(service.principal_name));
  // SEARCH_KEY: SB_L5_PRINCIPAL_ALWAYS_PROVISIONED. A credential is kept only
  // when the caller supplied one; otherwise L5 has none, like the agents (D18
  // option 3): it is admitted only by the engine binding its session at open.
  if(!service.credential_fingerprint.empty())
    record.attributes.emplace("credential_fingerprint",std::string(service.credential_fingerprint));
  // SB_AGENT_PASSWORD_SEED (owner Q274, 2026-11-19): the seed the derived
  // password's verifier above belongs to, 32 hex digits in the bag (the typed
  // row stores the 16 bytes, field 19). Absent when none was supplied.
  if(std::any_of(service.password_seed.begin(),service.password_seed.end(),[](auto b){return b!=0;})) {
    static constexpr char kHex[]="0123456789abcdef";
    std::string hex;hex.reserve(32);
    for(const auto b:service.password_seed){hex.push_back(kHex[static_cast<unsigned>(b)>>4]);hex.push_back(kHex[static_cast<unsigned>(b)&15]);}
    record.attributes.emplace("password_seed",hex);
  }
  record.attributes.emplace("kind","service");record.attributes.emplace("principal_kind","service");
  record.attributes.emplace("security_generation",u64{1});record.attributes.emplace("bootstrap_principal",false);
  return record;
}
scratchbird::core::catalog::CatalogSecurityRecord NativeLocalServiceGrantDefinition(
    const NativeInitialLocalServiceIdentity& service,unsigned slot,const TypedUuid& origin,u64 policy_generation) {
  static constexpr std::array<std::string_view,5> rights{
      "CONNECT","CATALOG_MUTATE","OBS_AGENT_STATE_READ","OBS_AGENT_EVIDENCE_READ","OBS_AGENT_CONTROL"};
  auto record=NativeBootstrapDefinition(CatalogRecordKind::grant_record,service.grant_uuids[slot],origin,policy_generation);
  record.attributes["create_time_only"]=false;
  record.identities.emplace("subject_uuid",service.principal_uuid);
  record.attributes.emplace("security_generation",u64{1});record.attributes.emplace("grant_class","privilege");
  record.attributes.emplace("subject_kind","principal");record.attributes.emplace("effect","allow");
  record.attributes.emplace("right",std::string(rights[slot]));return record;
}

// A grant row for a provisioned AGENT principal.
//
// DEPRECATED AS INSUFFICIENT 2026-10-25 -- register section O, item O-4.
// Owner direction: the master agent starts with FULL RIGHTS, then starts the
// other agents per policy, each following its own policy rights.
//
// This writes GRANT ROWS ONLY. No agent principal receives a role membership:
// `NativeBootstrapMembershipDefinition` is called exactly once in this file
// (`:3368`), for the bootstrap administrator. But full rights comes from
// `engine_owned_bootstrap_role_uuid` being non-nil in the materialized
// authorization context, and that comes from MEMBERSHIP in the engine-owned
// sysarch role -- never from enumerated grants
// (`agent_authorization_context.hpp:143-147`).
//
// Measured consequence: the agent catalog work is authorized through SQL object
// privileges (`SELECT`, `INSERT`), which share the single `KnownRights()`
// vocabulary with the OBS_* rights (`security_model.cpp:155`). So a master
// agent provisioned the way the other 29 are would get an enumerated right
// list that cannot reach them, silently substituting "whatever was enumerated"
// for "full rights". The sysarch bundle does reach them.
//
// What is owed: the create path must be able to write a role MEMBERSHIP for an
// agent principal, not only grants, so the master agent can be provisioned
// with sysarch. The per-agent grant sets written here stay correct for the
// other agents and are NOT deprecated -- only their sufficiency for the master
// agent is.
//
// Separate from NativeLocalServiceGrantDefinition above rather than a widening
// of it, for a measured reason: that template's five rights and five grant
// identities are pinned by test (native_local_service_enrollment_test.cpp
// asserts "five direct grants"), and the MGA catalog-version path writes one
// grant per slot in NativeInitialLocalServiceIdentity::grant_uuids. Widening
// that fixed array would therefore change the local-service principal's
// committed row set as a side effect of adding agent support.
//
// An agent's rights come from the configuration policy files, so they are
// neither a fixed length nor a fixed order; this takes the right by name and
// the grant identity directly.
scratchbird::core::catalog::CatalogSecurityRecord NativeAgentPrincipalGrantDefinition(
    const core::platform::Uuid& principal_uuid,
    const core::platform::Uuid& grant_uuid,
    std::string_view right,
    const TypedUuid& origin,
    u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::grant_record,grant_uuid,origin,policy_generation);
  record.attributes["create_time_only"]=false;
  record.identities.emplace("subject_uuid",principal_uuid);
  record.attributes.emplace("security_generation",u64{1});
  record.attributes.emplace("grant_class","privilege");
  record.attributes.emplace("subject_kind","principal");
  record.attributes.emplace("effect","allow");
  record.attributes.emplace("right",std::string(right));
  return record;
}

// SEARCH_KEY: SB_AGENT_PRINCIPAL_BINDING_BY_UUID (owner direction 2026-10-30:
// "the engine ONLY uses UUID's ... for all identification"). Links an agent
// type's committed primary policy definition to the principal create made for
// it. Not a grant: it confers nothing. L5 reads it to bind a session to the
// principal by UUID, so no name is ever matched after create. A grant record
// carries it because that record already admits subject and target UUIDs, so
// the durable format does not change.
constexpr std::string_view kAgentPrincipalBindingClass = "agent_principal_binding";
scratchbird::core::catalog::CatalogSecurityRecord NativeAgentPrincipalBindingDefinition(
    const core::platform::Uuid& link_uuid, const core::platform::Uuid& principal_uuid,
    const core::platform::Uuid& policy_uuid, const TypedUuid& origin, u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::grant_record,link_uuid,origin,policy_generation);
  record.attributes["create_time_only"]=false;
  record.identities.emplace("subject_uuid",principal_uuid);
  record.identities.emplace("target_uuid",policy_uuid);
  record.attributes.emplace("security_generation",u64{1});
  record.attributes.emplace("grant_class",std::string(kAgentPrincipalBindingClass));
  record.attributes.emplace("subject_kind","principal");
  return record;
}

// A role membership for a provisioned AGENT principal in its task-group role
// (appendix-agent-security-roles.md §4b, accepted 2026-10-29). The bootstrap
// membership above is fixed to sysarch; this one names the pack role the agent
// type maps to. Authorization follows the edge principal -> role and applies
// the role's grants (security_model.cpp, effective subjects).
scratchbird::core::catalog::CatalogSecurityRecord NativeAgentRoleMembershipDefinition(
    const Uuid& identity,const Uuid& principal,const Uuid& role,const TypedUuid& origin,
    u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::grant_record,identity,origin,policy_generation);
  record.attributes["create_time_only"]=false;
  record.identities.emplace("membership_uuid",identity);record.identities.emplace("member_uuid",principal);
  record.identities.emplace("principal_uuid",principal);record.identities.emplace("parent_uuid",role);
  record.identities.emplace("role_uuid",role);
  record.attributes.emplace("grant_class","role_membership");record.attributes.emplace("member_kind","principal");
  record.attributes.emplace("parent_kind","role");record.attributes.emplace("security_generation",u64{1});
  return record;
}

// The principal row for a create-provisioned AGENT type (owner direction
// 2026-10-29, appendix-agent-security-roles.md D18 option 3). An agent is a
// thread the database starts, not an opener: it carries no password verifier,
// so password authentication refuses it (durable_credential_fingerprint_required)
// and the only way to act as it is L5 binding a session to this principal UUID.
scratchbird::core::catalog::CatalogSecurityRecord NativeAgentPrincipalDefinition(
    const Uuid& principal,std::string_view agent_type_id,std::string_view authority_class,
    const TypedUuid& origin,u64 policy_generation) {
  auto record=NativeBootstrapDefinition(CatalogRecordKind::user_account,principal,origin,policy_generation);
  record.attributes["create_time_only"]=false;
  record.attributes.emplace("principal_name",std::string(agent_type_id));
  record.attributes.emplace("kind","service");record.attributes.emplace("principal_kind","service");
  record.attributes.emplace("security_generation",u64{1});record.attributes.emplace("bootstrap_principal",false);
  if(!authority_class.empty())record.attributes.emplace("authority_class",std::string(authority_class));
  return record;
}

// Single derivation of the internal service identity.
//
// Step 1 of wiring the creation-workspace chain needs these identities in two
// places: the bootstrap security rows written here, and
// NativeInitialPolicySecurityRequest::local_service, which feeds the MGA
// catalog-version representation. Two independent derivations of the same ten
// UUIDs would diverge silently, and a divergence means the two representations
// describe different principals while both look well formed. There is one
// derivation, and both callers use it.
//
// The offsets are load-bearing: ten identities on the same even-offset scheme
// the surrounding bootstrap records use, continuing past the membership record
// at +8. They set each identity's timestamp component and keep the ten from
// colliding with each other or with the records around them. They do not make
// the identities reproducible — GenerateEngineIdentityV7 fills the remainder of
// a UUIDv7 from RandomBytes16 — so no caller may treat a seed plus an offset as
// a way to recompute a committed identity. Read it from the catalog.
struct InitialLocalServiceIdentityResult {
  Status status;
  DiagnosticRecord diagnostic;
  std::array<TypedUuid, 10> ids{};
  bool ok() const { return status.ok(); }
};

InitialLocalServiceIdentityResult MakeInitialLocalServiceIdentity(u64 identity_seed) {
  InitialLocalServiceIdentityResult out;
  out.status = DatabaseLifecycleOkStatus();
  static constexpr std::array<UuidKind, 10> kService{
      UuidKind::principal, UuidKind::object, UuidKind::object,
      UuidKind::object,    UuidKind::object, UuidKind::object,
      UuidKind::object,    UuidKind::object, UuidKind::object,
      UuidKind::object};
  for (std::size_t i = 0; i < out.ids.size(); ++i) {
    const auto generated = GenerateEngineIdentityV7(
        kService[i], identity_seed + 10 + static_cast<u64>(i) * 2);
    if (!generated.ok()) {
      out.status = generated.status;
      out.diagnostic = generated.diagnostic;
      return out;
    }
    out.ids[i] = generated.value;
  }
  return out;
}

// Binds the derived identities to the configured name and credential envelope.
// Views reference the config, which outlives every use here.
NativeInitialLocalServiceIdentity BindInitialLocalServiceIdentity(
    const std::array<TypedUuid, 10>& ids, const DatabaseCreateConfig& config) {
  return NativeInitialLocalServiceIdentity{
      ids[0].value, ids[1].value, ids[2].value, ids[3].value, ids[4].value,
      {ids[5].value, ids[6].value, ids[7].value, ids[8].value, ids[9].value},
      config.internal_service_principal_name.empty()
          ? kDefaultL5PrincipalName
          : std::string_view(config.internal_service_principal_name),
      config.internal_service_credential_fingerprint};
}

CatalogRowsBuildResult MaterializeBootstrapSecurityRows(
    std::vector<CatalogPageRow>* rows,
    u32* ordinal,
    u64 identity_seed,
    const DatabaseCreateConfig& config,
    const LoadedPolicySeedPack& policy_seed_pack,
    TypedUuid security_parent_uuid,
    const TypedUuid& creator_transaction_uuid) {
  const auto parsed_sysarch =
      scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
          UuidKind::object, kCanonicalSysarchRoleIdentity);
  if (!parsed_sysarch.ok()) {
    return CatalogRowsBuildError(parsed_sysarch.status,
                                 parsed_sysarch.diagnostic);
  }
  for (const auto& role : policy_seed_pack.roles) {
    const TypedUuid role_uuid{UuidKind::object,role.role_uuid};
    if (role_uuid.value == parsed_sysarch.value.value ||
        role.role_code == "ROLE_SYSARCH") {
      const auto error = LifecycleError(
          "SB-DB-BOOTSTRAP-SECURITY-SYSARCH-DUPLICATE",
          "storage.database_lifecycle.bootstrap_security_sysarch_duplicate",
          config.path,
          role.role_code);
      return CatalogRowsBuildError(error.status, error.diagnostic);
    }
  }

  const u32 policy_generation = policy_seed_pack.image.active
                                    ? policy_seed_pack.image.policy_generation
                                    : 1;
  auto role_record=NativeBootstrapRoleDefinition(creator_transaction_uuid,policy_generation);
  auto typed = AddSecurityCatalogRecord(rows, ordinal, identity_seed,
      std::move(role_record), security_parent_uuid, creator_transaction_uuid);
  if (!typed.ok()) {
    return typed;
  }

  CatalogRowsBuildResult result;
  result.status = DatabaseLifecycleOkStatus();
  result.bootstrap_sysarch_role_uuid = parsed_sysarch.value;

  if (config.bootstrap_principal_name.empty()) {
    return result;
  }

  const auto principal = GenerateEngineIdentityV7(
      UuidKind::principal, identity_seed + 2);
  if (!principal.ok()) {
    return CatalogRowsBuildError(principal.status, principal.diagnostic);
  }
  auto principal_record=NativeBootstrapPrincipalDefinition(principal.value.value,config.bootstrap_principal_name,config.bootstrap_credential_fingerprint,creator_transaction_uuid,policy_generation);
  typed = AddSecurityCatalogRecord(rows, ordinal, identity_seed + 4,
      std::move(principal_record), security_parent_uuid, creator_transaction_uuid);
  if (!typed.ok()) {
    return typed;
  }

  const auto membership = GenerateEngineIdentityV7(
      UuidKind::object, identity_seed + 6);
  if (!membership.ok()) {
    return CatalogRowsBuildError(membership.status, membership.diagnostic);
  }
  auto membership_record=NativeBootstrapMembershipDefinition(membership.value.value,principal.value.value,creator_transaction_uuid,policy_generation);
  typed = AddSecurityCatalogRecord(rows, ordinal, identity_seed + 8,
      std::move(membership_record), security_parent_uuid, creator_transaction_uuid);
  if (!typed.ok()) {
    return typed;
  }

  result.bootstrap_principal_uuid = principal.value;
  result.bootstrap_membership_uuid = membership.value;

  // Internal service principal, per `SECURITY-INTERNAL-PRINCIPAL-PROVISIONING`
  // and DR-INTERNAL-PRINCIPAL-001. Engine-internal actors authenticate as this
  // committed principal rather than synthesizing one. Name and credential
  // fingerprint are caller inputs: nothing is defaulted or derived here, and an
  // unparseable or oversized fingerprint refuses create rather than provisioning
  // a principal nothing can authenticate as. Provisioned only alongside the
  // bootstrap principal, matching the record assembler's own precondition.
  // SEARCH_KEY: SB_L5_PRINCIPAL_ALWAYS_PROVISIONED (owner direction
  // 2026-10-30): every create writes L5 and its SYSARCH membership; a database
  // without them is corrupt. It is no longer opt-in by the caller.
  {
    if ((!config.internal_service_principal_name.empty() &&
         !IsSafeBootstrapPrincipalName(config.internal_service_principal_name)) ||
        (!config.internal_service_credential_fingerprint.empty() &&
         (config.internal_service_credential_fingerprint.size() > 256 ||
          !ParseBootstrapCredentialFingerprint(
              config.internal_service_credential_fingerprint)))) {
      return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
          MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
            "CATALOG.INVALID_INPUT",
            "catalog.security_record.internal_service_credential_required",
            {},"internal_service_principal_credential"));
    }
    // Shared derivation, so these rows and the MGA catalog-version
    // representation cannot describe different principals.
    const auto derived = MakeInitialLocalServiceIdentity(identity_seed);
    if (!derived.ok()) {
      return CatalogRowsBuildError(derived.status, derived.diagnostic);
    }
    const auto& service_ids = derived.ids;
    const NativeInitialLocalServiceIdentity service =
        BindInitialLocalServiceIdentity(service_ids, config);

    auto service_record = NativeLocalServicePrincipalDefinition(
        service, creator_transaction_uuid, policy_generation);
    service_record.attributes.emplace("authority_class", std::string(kL5AuthorityClass));
    typed = AddSecurityCatalogRecord(rows, ordinal, identity_seed + 30,
        std::move(service_record), security_parent_uuid,
        creator_transaction_uuid);
    if (!typed.ok()) {
      return typed;
    }
    // One grant row per right. The rights are fixed by
    // NativeLocalServiceGrantDefinition; create does not widen them.
    for (unsigned slot = 0; slot < 5; ++slot) {
      auto grant_record = NativeLocalServiceGrantDefinition(
          service, slot, creator_transaction_uuid, policy_generation);
      typed = AddSecurityCatalogRecord(rows, ordinal,
          identity_seed + 32 + static_cast<u64>(slot) * 2,
          std::move(grant_record), security_parent_uuid,
          creator_transaction_uuid);
      if (!typed.ok()) {
        return typed;
      }
    }
    // L5 is a member of SYSARCH (D5). Same record shape as the owner's
    // bootstrap membership, with its own generated identity.
    {
      const auto l5_membership = GenerateEngineIdentityV7(
          UuidKind::object, identity_seed + 46);
      if (!l5_membership.ok()) {
        return CatalogRowsBuildError(l5_membership.status, l5_membership.diagnostic);
      }
      auto l5_membership_record = NativeBootstrapMembershipDefinition(
          l5_membership.value.value, service.principal_uuid,
          creator_transaction_uuid, policy_generation);
      typed = AddSecurityCatalogRecord(rows, ordinal, identity_seed + 48,
          std::move(l5_membership_record), security_parent_uuid,
          creator_transaction_uuid);
      if (!typed.ok()) {
        return typed;
      }
    }
    // The runtime authority binding, naming the identities a startup credential
    // is framed against. It is written here, beside the rows it describes,
    // because the only other writer is unreachable:
    // AssembleNativeInitialPolicyRecordsImpl guards it on `request.local_service`,
    // which is declared `= std::nullopt` and assigned nowhere, and the sole
    // reachable caller passes std::nullopt explicitly. Writing it from the
    // policy path would mean reviving dead plumbing to carry an identity this
    // function already holds.
    //
    // Every field is an identity this create already generated or was given.
    // Nothing is derived from a name or a seed string.
    {
      namespace c = scratchbird::core::catalog;
      c::CatalogRuntimeAuthorityBinding binding;
      binding.binding_uuid = service.runtime_binding_uuid;
      binding.database_uuid = config.database_uuid.value;
      binding.service_principal_uuid = service.principal_uuid;
      binding.security_authority_uuid = config.database_uuid.value;
      binding.provider_uuid = service.provider_uuid;
      binding.policy_uuid = service.policy_uuid;
      // No credential, no reference: a startup credential cannot be framed
      // against a principal that has none, and the binding says so.
      if (!service.credential_fingerprint.empty())
        binding.credential_reference_uuid = service.credential_reference_uuid;
      binding.generation = 1;
      binding.security_epoch = 1;
      binding.catalog_generation = 1;
      binding.policy_epoch = policy_generation;
      binding.provider_generation = policy_generation;
      binding.authority_mode = c::RuntimeAuthorityMode::database_local;
      binding.origin_transaction_uuid = creator_transaction_uuid;
      binding.origin_local_transaction_id = 1;

      const auto encoded = c::EncodeCatalogRuntimeAuthorityBinding(binding);
      if (!encoded.ok()) {
        return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
            MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
              "CATALOG.INVALID_INPUT",
              "catalog.runtime_authority_binding.encode_failed",
              {},"internal_service_runtime_authority_binding"));
      }
      // Known limitation, deliberately not papered over here. This writes a
      // bare CatalogTypedRecord. The stricter recognizer
      // CatalogRuntimeAuthorityBindingMatchesMetadata, and the engine-side
      // SelectRuntimeAuthorityBinding that consumes NativeCatalogVisibleRow,
      // both require a CatalogMetadataVersion: a typed record PLUS
      // object_subtype "agent_runtime_authority", authority_scope local,
      // visibility internal_only, owning_schema/owner/audit/security_policy/
      // creator_transaction identities, and definition_version,
      // catalog_generation and security_epoch that cross-check against the
      // payload's own generation fields.
      //
      // The bootstrap row path cannot express that: AddTypedCatalogRecord emits
      // bare typed records, object_subtype appears nowhere in this file outside
      // the dead policy-definition validation, and no helper here emits a
      // metadata-version row. Giving this one row metadata means giving the
      // bootstrap path that capability, which is a change to how create writes
      // catalog rows rather than an extra argument.
      //
      // Consequence to respect: the closed-database bootstrap read uses
      // MatchesHeader and accepts this row. Anything adopting MatchesMetadata or
      // the engine selector will reject it, and the rejection will look like a
      // missing binding rather than a shape mismatch.
      typed = AddTypedCatalogRecord(rows, CatalogRecordKind::config_profile,
          ordinal, identity_seed + 44,
          std::string(encoded.bytes.begin(), encoded.bytes.end()),
          security_parent_uuid,
          TypedUuid{UuidKind::object, service.runtime_binding_uuid});
      if (!typed.ok()) {
        return typed;
      }
    }
    result.internal_service_principal_uuid = service_ids[0];
  }

  // Remaining internal principals, one committed principal row each. These are
  // provisioned so rights can be granted to them later; create issues no grants
  // for them, because granting a right the actor's authority class does not
  // carry would be worse than granting none. Every name and credential is a
  // caller input and is validated exactly as above.
  {
    u64 extra_seed = identity_seed + 64;
    for (const auto& spec : config.internal_principals) {
      if (spec.principal_name.empty()) {
        continue;
      }
      // Create provisions every non-cluster agent type itself, with no
      // caller credential (D18). A caller naming one is refused rather than
      // silently giving that agent a second origin for its credential.
      for (const auto& agent_type : policy_seed_pack.agent_types) {
        if (agent_type.agent_type_id == spec.principal_name) {
          return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
              MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
                "CATALOG.INVALID_INPUT",
                "catalog.security_record.agent_principal_caller_supplied_refused",
                {},spec.principal_name));
        }
      }
      if (!IsSafeBootstrapPrincipalName(spec.principal_name) ||
          spec.credential_fingerprint.empty() ||
          spec.credential_fingerprint.size() > 256 ||
          !ParseBootstrapCredentialFingerprint(spec.credential_fingerprint)) {
        return CatalogRowsBuildError(DatabaseLifecycleErrorStatus(),
            MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
              "CATALOG.INVALID_INPUT",
              "catalog.security_record.internal_principal_credential_required",
              {},spec.principal_name));
      }
      std::array<TypedUuid, 10> ids{};
      static constexpr std::array<UuidKind, 10> kKinds{
          UuidKind::principal, UuidKind::object, UuidKind::object,
          UuidKind::object,    UuidKind::object, UuidKind::object,
          UuidKind::object,    UuidKind::object, UuidKind::object,
          UuidKind::object};
      for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto generated = GenerateEngineIdentityV7(
            kKinds[i], extra_seed + static_cast<u64>(i) * 2);
        if (!generated.ok()) {
          return CatalogRowsBuildError(generated.status, generated.diagnostic);
        }
        ids[i] = generated.value;
      }
      const NativeInitialLocalServiceIdentity actor{
          ids[0].value, ids[1].value, ids[2].value, ids[3].value, ids[4].value,
          {ids[5].value, ids[6].value, ids[7].value, ids[8].value, ids[9].value},
          spec.principal_name, spec.credential_fingerprint};
      auto actor_record = NativeLocalServicePrincipalDefinition(
          actor, creator_transaction_uuid, policy_generation);
      typed = AddSecurityCatalogRecord(rows, ordinal, extra_seed + 20,
          std::move(actor_record), security_parent_uuid,
          creator_transaction_uuid);
      if (!typed.ok()) {
        return typed;
      }
      // Grants now mirror authority class when the configuration policy files
      // declare this principal as an agent type, which is what
      // `SECURITY-INTERNAL-PRINCIPAL-PROVISIONING` asks for and what the
      // CONNECT-only note here previously deferred.
      //
      // Resolution is by agent TYPE ID against the principal name, because the
      // principal uuid is generated just above and so cannot be referenced by
      // the pack. A principal that is not a declared agent type keeps the
      // previous minimal behaviour exactly: CONNECT alone.
      const PolicyAgentAuthoritySeed* agent_authority = nullptr;
      for (const auto& candidate : policy_seed_pack.agent_authority) {
        if (candidate.agent_type_id == spec.principal_name) {
          agent_authority = &candidate;
          break;
        }
      }
      if (agent_authority == nullptr) {
        // Minimal CONNECT only, which is slot 0 of the existing local-service
        // right set rather than a right invented here. Without it the principal
        // exists but can do nothing, which is a dead end rather than a usable
        // starting point.
        auto connect_record = NativeLocalServiceGrantDefinition(
            actor, 0, creator_transaction_uuid, policy_generation);
        typed = AddSecurityCatalogRecord(rows, ordinal, extra_seed + 22,
            std::move(connect_record), security_parent_uuid,
            creator_transaction_uuid);
        if (!typed.ok()) {
          return typed;
        }
        result.internal_principal_uuids.push_back(ids[0]);
        extra_seed += 24;
        continue;
      }
      // One grant row per declared right, each with its own generated
      // identity. The identities are NOT taken from actor.grant_uuids: that
      // array is five wide and its contents are consumed by the local-service
      // representation, so reusing it would both cap an agent at five rights
      // and collide with those rows.
      u64 agent_grant_seed = extra_seed + 22;
      for (const auto& right : agent_authority->rights) {
        const auto grant_identity =
            GenerateEngineIdentityV7(UuidKind::object, agent_grant_seed);
        if (!grant_identity.ok()) {
          return CatalogRowsBuildError(grant_identity.status,
                                       grant_identity.diagnostic);
        }
        auto grant_record = NativeAgentPrincipalGrantDefinition(
            ids[0].value, grant_identity.value.value, right,
            creator_transaction_uuid, policy_generation);
        typed = AddSecurityCatalogRecord(rows, ordinal, agent_grant_seed,
            std::move(grant_record), security_parent_uuid,
            creator_transaction_uuid);
        if (!typed.ok()) {
          return typed;
        }
        agent_grant_seed += 2;
      }
      // Only cluster agents reach here: non-cluster agent types were refused
      // above and are provisioned by create below, with their role membership.
      result.internal_principal_uuids.push_back(ids[0]);
      // Advance past every identity this principal consumed, so the next
      // principal's seeds cannot overlap and produce a duplicate identity.
      extra_seed = agent_grant_seed + 2;
    }

    // Every non-cluster agent type declared by the configuration policy files
    // is provisioned here: a principal with no password credential, its
    // declared per-agent grants, and its task-group role membership.
    for (const auto& agent_type : policy_seed_pack.agent_types) {
      const PolicyAgentAuthoritySeed* agent_authority = nullptr;
      for (const auto& candidate : policy_seed_pack.agent_authority) {
        if (candidate.agent_type_id == agent_type.agent_type_id) {
          agent_authority = &candidate;
          break;
        }
      }
      const auto principal =
          GenerateEngineIdentityV7(UuidKind::principal, extra_seed);
      if (!principal.ok()) {
        return CatalogRowsBuildError(principal.status, principal.diagnostic);
      }
      auto principal_record = NativeAgentPrincipalDefinition(
          principal.value.value, agent_type.agent_type_id,
          agent_authority == nullptr ? std::string_view{}
                                     : std::string_view(agent_authority->authority_class),
          creator_transaction_uuid, policy_generation);
      typed = AddSecurityCatalogRecord(rows, ordinal, extra_seed + 20,
          std::move(principal_record), security_parent_uuid,
          creator_transaction_uuid);
      if (!typed.ok()) {
        return typed;
      }
      u64 agent_seed = extra_seed + 22;
      if (agent_authority != nullptr) {
        for (const auto& right : agent_authority->rights) {
          const auto grant_identity =
              GenerateEngineIdentityV7(UuidKind::object, agent_seed);
          if (!grant_identity.ok()) {
            return CatalogRowsBuildError(grant_identity.status,
                                         grant_identity.diagnostic);
          }
          auto grant_record = NativeAgentPrincipalGrantDefinition(
              principal.value.value, grant_identity.value.value, right,
              creator_transaction_uuid, policy_generation);
          typed = AddSecurityCatalogRecord(rows, ordinal, agent_seed,
              std::move(grant_record), security_parent_uuid,
              creator_transaction_uuid);
          if (!typed.ok()) {
            return typed;
          }
          agent_seed += 2;
        }
      }
      const auto membership_identity =
          GenerateEngineIdentityV7(UuidKind::object, agent_seed);
      if (!membership_identity.ok()) {
        return CatalogRowsBuildError(membership_identity.status,
                                     membership_identity.diagnostic);
      }
      auto membership_record = NativeAgentRoleMembershipDefinition(
          membership_identity.value.value, principal.value.value,
          agent_type.role_uuid, creator_transaction_uuid, policy_generation);
      typed = AddSecurityCatalogRecord(rows, ordinal, agent_seed,
          std::move(membership_record), security_parent_uuid,
          creator_transaction_uuid);
      if (!typed.ok()) {
        return typed;
      }
      result.internal_principal_uuids.push_back(principal.value);
      result.agent_principals.push_back({agent_type.agent_type_id, principal.value});
      extra_seed = agent_seed + 4;
    }
  }
  return result;
}

// SEARCH_KEY: SB_CREATE_REGISTERS_ALL_OBJECT_NAMES (owner direction 2026-10-30:
// create must update the lookup structures for every SQL object it makes).
// Names are resolved through the name registry, not read from descriptors, so
// each named object gets a localized_name entry: English, primary, path and
// simple name. Returns
// the object's name source, or nothing for a kind that is not a named SQL
// object (configuration records, resources resolved through their own alias
// rows, sub-records). Filespaces are named by enumeration, filespace_<n> in
// creation order (owner direction 2026-10-30): the name says nothing about
// what the filespace does (shadow, shard, ...). Their name is assigned by the
// caller, so this returns the class with an empty name.
struct CreateObjectName {
  std::string path;
  std::string name;
  std::string object_class;
};
std::optional<CreateObjectName> CreateObjectNameFor(const CatalogTypedRecord& record) {
  const auto simple = [](const std::string& path) {
    const auto dot = path.rfind('.');
    return dot == std::string::npos ? path : path.substr(dot + 1);
  };
  const auto from_payload = [&](const char* key, const char* object_class)
      -> std::optional<CreateObjectName> {
    const auto fields = ParseKeyValuePayload(record.payload);
    const auto found = fields.find(key);
    if (found == fields.end() || found->second.empty()) return std::nullopt;
    std::string path = found->second;
    const auto schema = fields.find("schema_path");
    if (schema != fields.end() && !schema->second.empty() &&
        path.find('.') == std::string::npos)
      path = schema->second + "." + path;
    return CreateObjectName{path, simple(path), object_class};
  };
  // A security object's name, or its code when it carries no separate name
  // (the canonical SYSARCH role has role_code ROLE_SYSARCH and no role_name).
  const auto from_security = [&](const char* key, const char* object_class,
                                 const char* fallback_key = nullptr)
      -> std::optional<CreateObjectName> {
    const auto security = scratchbird::core::catalog::DecodeCatalogSecurityRecord(
        record.header.kind, record.payload);
    if (!security.ok()) return std::nullopt;
    auto value = security.record->Attribute(key);
    if ((!value || value->empty()) && fallback_key != nullptr)
      value = security.record->Attribute(fallback_key);
    if (!value || value->empty()) return std::nullopt;
    return CreateObjectName{std::string(*value), std::string(*value), object_class};
  };
  switch (record.header.kind) {
    case CatalogRecordKind::filespace: return CreateObjectName{{}, {}, "filespace"};
    case CatalogRecordKind::user_account: return from_security("principal_name", "user");
    case CatalogRecordKind::role_account: return from_security("role_name", "role", "role_code");
    case CatalogRecordKind::group_account: return from_security("group_name", "group", "group_code");
    case CatalogRecordKind::table_descriptor: return from_payload("table_name", "table");
    case CatalogRecordKind::index_descriptor: return from_payload("index_name", "index");
    case CatalogRecordKind::domain: return from_payload("domain_name", "domain");
    case CatalogRecordKind::datatype_descriptor: return from_payload("canonical_name", "datatype");
    case CatalogRecordKind::masking_policy: return from_payload("policy_name", "masking_policy");
    case CatalogRecordKind::rls_policy: return from_payload("policy_name", "rls_policy");
    case CatalogRecordKind::udr_package: return from_payload("package_name", "udr_package");
    case CatalogRecordKind::parser_package: return from_payload("package_name", "parser_package");
    case CatalogRecordKind::sblr_module: return from_payload("module_name", "sblr_module");
    default: return std::nullopt;
  }
}

CatalogRowsBuildResult BuildCreateCatalogRows(const DatabaseCreateConfig& config,
                                              const ResourceSeedCatalogImage& image,
                                              const LoadedPolicySeedPack& policy_seed_pack,
                                              const TypedUuid& bootstrap_transaction_uuid,
                                              const scratchbird::core::config::MetricPolicyConfig* metric_configuration) {
  CatalogRowsBuildResult result;
  result.status = DatabaseLifecycleOkStatus();
  u32 ordinal = 1;

  const auto database_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10000);
  const auto filespace_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10002);
  const auto sys_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10020);
  const auto sys_catalog_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10021);
  const auto sys_metrics_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10022);
  const auto sys_agents_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10023);
  const auto sys_security_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10024);
  const auto sys_configuration_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10025);
  const auto sys_management_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10026);
  const auto sys_fn_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10027);
  const auto sys_udr_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10028);
  const auto sys_parser_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10029);
  const auto sys_storage_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10030);
  const auto sys_mga_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10031);
  const auto sys_audit_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10032);
  const auto sys_compatibility_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10033);
  const auto sys_information_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10034);
  const auto sys_information_schema_synonym_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10035);
  const auto sys_catalog_readable_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10036);
  const auto sys_diagnostics_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10037);
  const auto cluster_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10040);
  const auto users_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10050);
  const auto users_public_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10051);
  const auto remote_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10060);
  const auto emulated_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10070);
  const auto app_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 10080);
  if (!database_object.ok()) { return CatalogRowsBuildError(database_object.status, database_object.diagnostic); }
  if (!filespace_object.ok()) { return CatalogRowsBuildError(filespace_object.status, filespace_object.diagnostic); }
  if (!sys_object.ok()) { return CatalogRowsBuildError(sys_object.status, sys_object.diagnostic); }
  if (!sys_catalog_object.ok()) { return CatalogRowsBuildError(sys_catalog_object.status, sys_catalog_object.diagnostic); }
  if (!sys_metrics_object.ok()) { return CatalogRowsBuildError(sys_metrics_object.status, sys_metrics_object.diagnostic); }
  if (!sys_agents_object.ok()) { return CatalogRowsBuildError(sys_agents_object.status, sys_agents_object.diagnostic); }
  if (!sys_security_object.ok()) { return CatalogRowsBuildError(sys_security_object.status, sys_security_object.diagnostic); }
  if (!sys_configuration_object.ok()) { return CatalogRowsBuildError(sys_configuration_object.status, sys_configuration_object.diagnostic); }
  if (!sys_management_object.ok()) { return CatalogRowsBuildError(sys_management_object.status, sys_management_object.diagnostic); }
  if (!sys_fn_object.ok()) { return CatalogRowsBuildError(sys_fn_object.status, sys_fn_object.diagnostic); }
  if (!sys_udr_object.ok()) { return CatalogRowsBuildError(sys_udr_object.status, sys_udr_object.diagnostic); }
  if (!sys_parser_object.ok()) { return CatalogRowsBuildError(sys_parser_object.status, sys_parser_object.diagnostic); }
  if (!sys_storage_object.ok()) { return CatalogRowsBuildError(sys_storage_object.status, sys_storage_object.diagnostic); }
  if (!sys_mga_object.ok()) { return CatalogRowsBuildError(sys_mga_object.status, sys_mga_object.diagnostic); }
  if (!sys_audit_object.ok()) { return CatalogRowsBuildError(sys_audit_object.status, sys_audit_object.diagnostic); }
  if (!sys_compatibility_object.ok()) { return CatalogRowsBuildError(sys_compatibility_object.status, sys_compatibility_object.diagnostic); }
  if (!sys_information_object.ok()) { return CatalogRowsBuildError(sys_information_object.status, sys_information_object.diagnostic); }
  if (!sys_information_schema_synonym_object.ok()) { return CatalogRowsBuildError(sys_information_schema_synonym_object.status, sys_information_schema_synonym_object.diagnostic); }
  if (!sys_catalog_readable_object.ok()) { return CatalogRowsBuildError(sys_catalog_readable_object.status, sys_catalog_readable_object.diagnostic); }
  if (!sys_diagnostics_object.ok()) { return CatalogRowsBuildError(sys_diagnostics_object.status, sys_diagnostics_object.diagnostic); }
  if (!cluster_object.ok()) { return CatalogRowsBuildError(cluster_object.status, cluster_object.diagnostic); }
  if (!users_object.ok()) { return CatalogRowsBuildError(users_object.status, users_object.diagnostic); }
  if (!users_public_object.ok()) { return CatalogRowsBuildError(users_public_object.status, users_public_object.diagnostic); }
  if (!remote_object.ok()) { return CatalogRowsBuildError(remote_object.status, remote_object.diagnostic); }
  if (!emulated_object.ok()) { return CatalogRowsBuildError(emulated_object.status, emulated_object.diagnostic); }
  if (!app_object.ok()) { return CatalogRowsBuildError(app_object.status, app_object.diagnostic); }

  // Persist all database identity fields under the admitted binary schema.
  scratchbird::core::catalog::CatalogDatabaseRecord database_record;
  database_record.database_uuid = config.database_uuid;
  database_record.database_header_format_major = scratchbird::storage::disk::kScratchBirdDatabaseFormatMajor;
  database_record.database_header_format_minor = scratchbird::storage::disk::kScratchBirdDatabaseFormatMinor;
  database_record.catalog_manifest_format_version = kDatabaseCatalogManifestFormatCurrent;
  database_record.page_size = config.page_size;
  database_record.creation_unix_epoch_millis = config.creation_unix_epoch_millis;
  database_record.feature_flags = config.feature_flags;
  database_record.compatibility_flags = config.compatibility_flags;
  database_record.creator_transaction_number = kBootstrapCatalogTransactionId;
  database_record.datatype_cohort = scratchbird::core::catalog::CatalogDatabaseDatatypeCohort{
      {UuidKind::object, scratchbird::core::datatypes::kDatatypeCohortV11}, 11, 11};
  const auto database_binary = scratchbird::core::catalog::EncodeCatalogDatabaseRecord(database_record);
  if (!database_binary.ok()) {
    const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", config.path, "database_binary_payload_invalid");
    return CatalogRowsBuildError(refused.status, refused.diagnostic);
  }
  const std::string database_payload(database_binary.bytes.begin(), database_binary.bytes.end());
  auto typed = AddTypedCatalogRecord(&result.rows,
                                     CatalogRecordKind::database,
                                     &ordinal,
                                     config.creation_unix_epoch_millis + 11000,
                                     database_payload,
                                     {},
                                     database_object.value);
  if (!typed.ok()) { return typed; }

  scratchbird::core::catalog::CatalogFilespaceRecord filespace_record;
  filespace_record.filespace_uuid = config.filespace_uuid;
  filespace_record.database_uuid = config.database_uuid;
  filespace_record.schema_version = 1;  // the legacy create path (source-only, owner 2026-12-01) keeps payload version 1; the native create writes version 2
  filespace_record.filespace_role = 1;
  filespace_record.first_filespace = true;
  filespace_record.startup_authority = true;
  filespace_record.catalog_persistence_owner = true;
  filespace_record.filespace_manifest_owner = true;
  filespace_record.recovery_evidence_owner = true;
  filespace_record.read_only = false;
  filespace_record.state = 1;
  filespace_record.physical_filespace_id = 0;
  filespace_record.lifecycle_generation = 1;
  filespace_record.filespace_manifest_generation = 1;
  filespace_record.catalog_manifest_format_version = kDatabaseCatalogManifestFormatCurrent;
  filespace_record.resource_seed_manifest_format_version = kResourceSeedManifestFormatCurrent;
  filespace_record.registered_txn = kBootstrapCatalogTransactionId;
  filespace_record.last_lifecycle_transaction = kBootstrapCatalogTransactionId;
  filespace_record.uuid_source = 1;
  filespace_record.header_database_uuid_match_required = true;
  filespace_record.header_filespace_uuid_match_required = true;
  filespace_record.startup_state_coupled = true;
  filespace_record.page_header_coupled = true;
  filespace_record.open_validate_header = true;
  filespace_record.attach_admission_validate_header = true;
  filespace_record.transaction_admission_validate_filespace = true;
  filespace_record.maintenance_validate_header = true;
  filespace_record.verify_repair_validate_header = true;
  filespace_record.shutdown_validate_header = true;
  filespace_record.recovery_validate_header = true;
  filespace_record.drop_requires_database_lifecycle = true;
  filespace_record.quarantine_on_ambiguous = true;
  filespace_record.state_change_evidence_before_success = true;
  filespace_record.mga_visibility_required = true;
  filespace_record.path_is_locator_not_identity = true;
  filespace_record.duplicate_identity_refusal = true;
  filespace_record.stale_identity_refusal = true;
  filespace_record.creator_transaction_number = kBootstrapCatalogTransactionId;
  const auto filespace_binary = scratchbird::core::catalog::EncodeCatalogFilespaceRecord(filespace_record);
  if (!filespace_binary.ok()) {
    const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing", config.path, "filespace_binary_payload_invalid");
    return CatalogRowsBuildError(refused.status, refused.diagnostic);
  }
  const std::string filespace_payload(filespace_binary.bytes.begin(), filespace_binary.bytes.end());
  typed = AddTypedCatalogRecord(&result.rows,
                                CatalogRecordKind::filespace,
                                &ordinal,
                                config.creation_unix_epoch_millis + 11010,
                                filespace_payload,
                                database_object.value,
                                filespace_object.value);
  if (!typed.ok()) { return typed; }

  struct BootstrapSchema {
    TypedUuid object_uuid;
    TypedUuid parent_uuid;
    const char* path;
    const char* name;
    bool root_schema = false;
  };
  const std::array<BootstrapSchema, 23> schemas = {{
      {sys_object.value, database_object.value, kLocalSysSchemaPath, "sys", true},
      {sys_catalog_object.value, sys_object.value, kLocalSysCatalogSchemaPath, "catalog", false},
      {sys_metrics_object.value, sys_object.value, kLocalSysMetricsSchemaPath, "metrics", false},
      {sys_agents_object.value, sys_object.value, kLocalSysAgentsSchemaPath, "agents", false},
      {sys_security_object.value, sys_object.value, kLocalSysSecuritySchemaPath, "security", false},
      {sys_configuration_object.value, sys_object.value, kLocalSysConfigurationSchemaPath, "configuration", false},
      {sys_management_object.value, sys_object.value, kLocalSysManagementSchemaPath, "management", false},
      {sys_fn_object.value, sys_object.value, kLocalSysFnSchemaPath, "fn", false},
      {sys_udr_object.value, sys_object.value, kLocalSysUdrSchemaPath, "udr", false},
      {sys_parser_object.value, sys_object.value, kLocalSysParserSchemaPath, "parser", false},
      {sys_storage_object.value, sys_object.value, kLocalSysStorageSchemaPath, "storage", false},
      {sys_mga_object.value, sys_object.value, kLocalSysMgaSchemaPath, "mga", false},
      {sys_audit_object.value, sys_object.value, kLocalSysAuditSchemaPath, "audit", false},
      {sys_compatibility_object.value, sys_object.value, kLocalSysCompatibilitySchemaPath, "compatibility", false},
      {sys_information_object.value, sys_object.value, kLocalSysInformationTrueSchemaPath, "information", false},
      {sys_catalog_readable_object.value, sys_object.value, kLocalSysCatalogReadableSchemaPath, "catalog_readable", false},
      {sys_diagnostics_object.value, sys_object.value, kLocalSysDiagnosticsSchemaPath, "diagnostics", false},
      {cluster_object.value, database_object.value, kLocalClusterSchemaPath, "cluster", true},
      {users_object.value, database_object.value, kLocalUsersSchemaPath, "users", true},
      {users_public_object.value, users_object.value, kLocalUsersPublicSchemaPath, "public", false},
      {emulated_object.value, database_object.value, kLocalEmulatedSchemaPath, "emulated", true},
      {remote_object.value, database_object.value, kLocalRemoteSchemaPath, "remote", true},
      {app_object.value, database_object.value, kLocalAppSchemaPath, "app", true},
  }};
  u64 schema_seed = config.creation_unix_epoch_millis + 11100;
  for (const auto& schema : schemas) {
    scratchbird::core::catalog::CatalogSchemaRecord schema_record;
    schema_record.schema_object_uuid = schema.object_uuid;
    schema_record.parent_object_uuid = schema.parent_uuid;
    schema_record.path_cache = schema.path;
    schema_record.name_cache = schema.name;
    schema_record.root_schema = schema.root_schema;
    const auto schema_binary = scratchbird::core::catalog::EncodeCatalogSchemaRecord(schema_record);
    if (!schema_binary.ok()) {
      const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing", config.path, "schema_binary_payload_invalid");
      return CatalogRowsBuildError(refused.status, refused.diagnostic);
    }
    const std::string schema_payload(schema_binary.bytes.begin(), schema_binary.bytes.end());
    typed = AddTypedCatalogRecord(&result.rows,
                                  CatalogRecordKind::schema,
                                  &ordinal,
                                  schema_seed,
                                  schema_payload,
                                  schema.parent_uuid,
                                  schema.object_uuid);
    if (!typed.ok()) { return typed; }

    const auto localized = AddLocalizedRecordPair(&result.rows,
                                                  &ordinal,
                                                  schema_seed + 1000,
                                                  schema.object_uuid,
                                                  "en",
                                                  schema.path,
                                                  schema.name,
                                                  std::string("ScratchBird bootstrap schema: ") + schema.path);
    if (!localized.ok()) { return localized; }
    schema_seed += 20;
  }

  const std::string information_schema_synonym_payload =
      KeyValuePayload({{"synonym_uuid", scratchbird::core::uuid::UuidToString(sys_information_schema_synonym_object.value.value)},
                       {"parent_object_uuid", scratchbird::core::uuid::UuidToString(sys_object.value.value)},
                       {"target_object_uuid", scratchbird::core::uuid::UuidToString(sys_information_object.value.value)},
                       {"target_object_class", "schema"},
                       {"dependency_kind", "synonym_hard:schema"},
                       {"path", kLocalSysInformationSchemaPath},
                       {"name", "information_schema"},
                       {"canonical_target_path", kLocalSysInformationTrueSchemaPath},
                       {"child_parent_remap_required", "1"},
                       {"second_schema_branch", "0"}});
  typed = AddTypedCatalogRecord(&result.rows,
                                CatalogRecordKind::synonym_descriptor,
                                &ordinal,
                                config.creation_unix_epoch_millis + 11190,
                                information_schema_synonym_payload,
                                sys_object.value,
                                sys_information_schema_synonym_object.value);
  if (!typed.ok()) { return typed; }
  const auto information_schema_synonym_localized =
      AddLocalizedRecordPair(&result.rows,
                             &ordinal,
                             config.creation_unix_epoch_millis + 11194,
                             sys_information_schema_synonym_object.value,
                             "en",
                             kLocalSysInformationSchemaPath,
                             "information_schema",
                             "Legacy SQL information schema synonym for sys.information");
  if (!information_schema_synonym_localized.ok()) { return information_schema_synonym_localized; }

  const auto database_localized = AddLocalizedRecordPair(&result.rows,
                                                        &ordinal,
                                                        config.creation_unix_epoch_millis + 11200,
                                                        database_object.value,
                                                        "en",
                                                        "database",
                                                        "database",
                                                        "ScratchBird bootstrap database object");
  if (!database_localized.ok()) { return database_localized; }

  u64 datatype_seed = config.creation_unix_epoch_millis + 12000;
  for (const auto& descriptor : BuiltinDatatypeDescriptors()) {
    const std::string datatype_payload = KeyValuePayload({{"type_id", std::to_string(static_cast<u32>(descriptor.type_id))},
                                                          {"stable_name", descriptor.stable_name},
                                                          {"canonical_name", CanonicalTypeName(descriptor.type_id)},
                                                          {"family", TypeFamilyName(descriptor.family)},
                                                          {"width_class", TypeWidthClassName(descriptor.width_class)},
                                                          {"bit_width", std::to_string(descriptor.bit_width)},
                                                          {"default_precision", std::to_string(descriptor.default_precision)},
                                                          {"default_scale", std::to_string(descriptor.default_scale)},
                                                          {"descriptor_authoritative", descriptor.descriptor_authoritative ? "1" : "0"},
                                                          {"reference_name_is_alias_only", descriptor.reference_name_is_alias_only ? "1" : "0"}});
    typed = AddTypedCatalogRecord(&result.rows,
                                  CatalogRecordKind::datatype_descriptor,
                                  &ordinal,
                                  datatype_seed,
                                  datatype_payload,
                                  sys_catalog_object.value);
    if (!typed.ok()) { return typed; }
    datatype_seed += 2;
  }

  u64 domain_seed = config.creation_unix_epoch_millis + 13000;
  for (const auto& descriptor : BuiltinDatatypeDescriptors()) {
    const std::string domain_payload = KeyValuePayload({{"domain_name", std::string("SYS_DOMAIN_") + CanonicalTypeName(descriptor.type_id)},
                                                        {"base_type_id", std::to_string(static_cast<u32>(descriptor.type_id))},
                                                        {"base_type_name", CanonicalTypeName(descriptor.type_id)},
                                                        {"system_domain", "1"},
                                                        {"descriptor_authoritative", "1"}});
    typed = AddTypedCatalogRecord(&result.rows,
                                  CatalogRecordKind::domain,
                                  &ordinal,
                                  domain_seed,
                                  domain_payload,
                                  sys_catalog_object.value);
    if (!typed.ok()) { return typed; }
    domain_seed += 2;
  }

  const auto storage_owner = GenerateEngineIdentityV7(UuidKind::object,
      config.creation_unix_epoch_millis + 13999);
  if (!storage_owner.ok()) return CatalogRowsBuildError(storage_owner.status, storage_owner.diagnostic);
  const auto storage_payload = scratchbird::core::catalog::EncodeCatalogStorageRecord({
      storage_owner.value, config.filespace_uuid, config.page_size,
      kBootstrapCatalogTransactionId, "default_storage_profile"});
  if (!storage_payload.ok()) {
    const auto error = LifecycleError("CATALOG.INVALID_INPUT", "catalog.storage_record.invalid",
        config.path, "storage_binary_payload_invalid");
    return CatalogRowsBuildError(error.status, error.diagnostic);
  }
  typed = AddTypedCatalogRecord(&result.rows, CatalogRecordKind::storage_descriptor,
      &ordinal, config.creation_unix_epoch_millis + 13998,
      {storage_payload.bytes.begin(), storage_payload.bytes.end()},
      database_object.value, storage_owner.value);
  if (!typed.ok()) return typed;

  const auto bootstrap_records = DefaultBootstrapCatalogRecords(policy_seed_pack);
  u64 bootstrap_seed = config.creation_unix_epoch_millis + 14000;
  // SEARCH_KEY: SB_PUBLIC_DBA_GROUPS_FROM_POLICY_PACK (owner direction
  // 2026-10-30): the policy pack's groups are the authority, and CONNECT is
  // granted to the pack's PUBLIC group, to which OS users and groups are
  // mapped. Create used to also write its own PUBLIC and DBA groups and a
  // subject-less PUBLIC_CONNECT_BASELINE grant targeting that PUBLIC group,
  // which gave the database two groups named PUBLIC and two named DBA.
  for (const auto& bootstrap_record : bootstrap_records) {
      typed = AddTypedCatalogRecord(&result.rows,
                                  bootstrap_record.kind,
                                  &ordinal,
                                  bootstrap_seed,
                                  bootstrap_record.payload,
                                  database_object.value);
    if (!typed.ok()) { return typed; }
    bootstrap_seed += 4;
  }

  const auto policy_seed_rows = MaterializePolicySeedPackRows(&result.rows,
                                                              &ordinal,
                                                              config.creation_unix_epoch_millis + 26000,
                                                              database_object.value,
                                                              sys_security_object.value,
                                                              policy_seed_pack,
                                                              bootstrap_transaction_uuid);
  if (!policy_seed_rows.ok()) {
    return policy_seed_rows;
  }

  const auto bootstrap_security_rows = MaterializeBootstrapSecurityRows(
      &result.rows,
      &ordinal,
      config.creation_unix_epoch_millis + 900000,
      config,
      policy_seed_pack,
      sys_security_object.value,
      bootstrap_transaction_uuid);
  if (!bootstrap_security_rows.ok()) {
    return bootstrap_security_rows;
  }
  result.bootstrap_principal_uuid =
      bootstrap_security_rows.bootstrap_principal_uuid;
  result.internal_service_principal_uuid =
      bootstrap_security_rows.internal_service_principal_uuid;
  result.bootstrap_sysarch_role_uuid =
      bootstrap_security_rows.bootstrap_sysarch_role_uuid;
  result.bootstrap_membership_uuid =
      bootstrap_security_rows.bootstrap_membership_uuid;

  // SEARCH_KEY: SB_METRICS_HISTORY_BOOTSTRAP_DATABASE_CREATE
  const std::array<std::string, 13> metric_history_surfaces = {{
      "sys.metrics.registry",
      "sys.metrics.descriptors",
      "sys.metrics.current",
      "sys.metrics.labels",
      "sys.metrics.producers",
      "sys.metrics.namespaces",
      "sys.metrics.series",
      "sys.metrics.history",
      "sys.metrics.rollups",
      "sys.metrics.retention_policies",
      "sys.metrics.retention_evidence",
      "sys.metrics.policy_bindings",
      "sys.metrics.bootstrap_seed",
  }};
  for (const auto& surface : metric_history_surfaces) {
    const std::string surface_payload = KeyValuePayload({{"table_name", surface},
                                                         {"system_table", "1"},
                                                         {"schema_path", "sys.metrics"},
                                                         {"metric_history_surface", "1"},
                                                         {"engine_owned", "1"}});
    typed = AddTypedCatalogRecord(&result.rows,
                                  CatalogRecordKind::table_descriptor,
                                  &ordinal,
                                  bootstrap_seed,
                                  surface_payload,
                                  sys_metrics_object.value);
    if (!typed.ok()) { return typed; }
    bootstrap_seed += 4;
  }

  if (metric_configuration) {
    namespace metrics = scratchbird::core::metrics;
    namespace catalog = scratchbird::core::catalog;
    const auto definitions = metrics::BuiltinMetricDescriptorDefinitions();
    std::vector<catalog::CatalogConfiguredMetricInput> inputs;
    for (const auto& [family, ignored] : metric_configuration->families) {
      const auto found = std::find_if(definitions.begin(), definitions.end(),
          [&](const auto& d) { return d.family == family; });
      if (found == definitions.end() || found->cluster_only) {
        const auto error = LifecycleError("CATALOG.INVALID_INPUT", "catalog.metric_config.invalid",
            config.path, "unknown_or_nonlocal_metric_family");
        return CatalogRowsBuildError(error.status, error.diagnostic);
      }
      metrics::MetricDescriptorBinding binding;
      std::optional<CatalogRowsBuildResult> identity_failure;
      const auto allocate = [&]() {
        if (identity_failure) return scratchbird::core::platform::Uuid{};
        const auto id = GenerateEngineIdentityV7(UuidKind::object, bootstrap_seed++);
        if (!id.ok()) {
          identity_failure = CatalogRowsBuildError(id.status, id.diagnostic);
          return scratchbird::core::platform::Uuid{};
        }
        return id.value.value;
      };
      binding.metric_uuid = allocate(); binding.descriptor_generation = 1;
      if (!found->labels.empty()) {
        binding.label_schema_uuid = allocate(); binding.label_schema_generation = 1;
      }
      binding.retention_policy_uuid = allocate(); binding.retention_policy_generation = 1;
      binding.visibility_policy_uuid = allocate(); binding.visibility_policy_generation = 1;
      if (identity_failure) return std::move(*identity_failure);
      inputs.push_back({&*found, binding});
    }
    const auto bundles = catalog::MaterializeConfiguredLocalMetricBatch(*metric_configuration,
        inputs, config.database_uuid.value, bootstrap_transaction_uuid, kBootstrapCatalogTransactionId);
    if (!bundles.ok()) {
      const auto error = LifecycleError("CATALOG.INVALID_INPUT", "catalog.metric_config.invalid",
          config.path, "native_metric_definition_batch_invalid");
      return CatalogRowsBuildError(error.status, error.diagnostic);
    }
    const auto publish = [&](CatalogRecordKind kind, const auto& encoded, const auto& id) {
      if (!encoded.ok()) {
        const auto error = LifecycleError("CATALOG.INVALID_INPUT", "catalog.metric_config.invalid",
            config.path, "native_metric_definition_encoding_invalid");
        return CatalogRowsBuildError(error.status, error.diagnostic);
      }
      auto appended = AddTypedCatalogRecord(&result.rows, kind, &ordinal, bootstrap_seed,
          {encoded.bytes.begin(), encoded.bytes.end()}, sys_metrics_object.value, {UuidKind::object, id});
      bootstrap_seed += 4;
      return appended;
    };
    for (const auto& bundle : *bundles.definitions) {
      typed = publish(CatalogRecordKind::policy,
          catalog::EncodeCatalogMetricRetentionPolicy(bundle.retention), bundle.retention.policy.policy_uuid);
      if (!typed.ok()) return typed;
      typed = publish(CatalogRecordKind::policy,
          catalog::EncodeCatalogMetricVisibilityPolicy(bundle.visibility), bundle.visibility.policy_uuid);
      if (!typed.ok()) return typed;
      if (bundle.labels) {
        typed = publish(CatalogRecordKind::metric_label_schema,
            catalog::EncodeCatalogMetricLabelSchema(*bundle.labels), bundle.labels->label_schema_uuid);
        if (!typed.ok()) return typed;
      }
      typed = publish(CatalogRecordKind::metric_descriptor,
          catalog::EncodeCatalogMetricDescriptor(bundle.descriptor), bundle.descriptor.binding.metric_uuid);
      if (!typed.ok()) return typed;
    }
  }

  // SEARCH_KEY: SB_AGENT_POLICY_BOOTSTRAP_BASELINE
  // Persist every family and its complete configuration at CREATE. Registration
  // is configuration only: embedded creation must not activate any agent.
  namespace agent_catalog = scratchbird::core::catalog;
  const auto append_agent_definition = [&](agent_catalog::AgentBootstrapDefinitionKind kind,
      const TypedUuid& identity, const TypedUuid& policy_identity, const std::string& agent_type,
      const std::string& properties) {
    agent_catalog::CatalogAgentBootstrapDefinition definition;
    definition.definition_uuid = identity.value;
    definition.database_uuid = config.database_uuid.value;
    definition.policy_uuid = policy_identity.value;
    definition.kind = kind;
    definition.agent_type = agent_type;
    definition.properties = properties;
    definition.origin_transaction_uuid = bootstrap_transaction_uuid;
    definition.origin_local_transaction_id = kBootstrapCatalogTransactionId;
    definition.generation = 1;
    const auto encoded = agent_catalog::EncodeCatalogAgentBootstrapDefinition(definition);
    if (!encoded.ok()) {
      const auto failure = LifecycleError("CATALOG.INVALID_INPUT", "catalog.agent_bootstrap.invalid",
          config.path, "agent_bootstrap_encoding_failed");
      return CatalogRowsBuildError(failure.status, failure.diagnostic);
    }
    return AddTypedCatalogRecord(&result.rows,
        kind == agent_catalog::AgentBootstrapDefinitionKind::policy
            ? CatalogRecordKind::policy : CatalogRecordKind::config_profile,
        &ordinal, bootstrap_seed, {encoded.bytes.begin(), encoded.bytes.end()},
        sys_agents_object.value, identity);
  };
  const auto declarations = scratchbird::core::agents::DefaultAgentBootstrapDeclarations();
  std::vector<TypedUuid> definition_identities;
  definition_identities.reserve(declarations.size());
  for (const auto& declaration : declarations) {
    const auto identity = GenerateEngineIdentityV7(UuidKind::object, bootstrap_seed);
    if (!identity.ok()) return CatalogRowsBuildError(identity.status, identity.diagnostic);
    definition_identities.push_back(identity.value);
    typed = append_agent_definition(declaration.kind, identity.value,
        definition_identities.at(declaration.primary_policy_index), declaration.agent_type,
        declaration.properties);
    if (!typed.ok()) return typed;
    bootstrap_seed += 4;
  }

  // SEARCH_KEY: SB_AGENT_PRINCIPAL_BINDING_BY_UUID. One link per agent type
  // that has both a committed primary policy and a provisioned principal. The
  // agent type id is matched here because create is where names arrive as
  // data; from here on only the two UUIDs are used.
  {
    const u32 link_policy_generation = policy_seed_pack.image.active
        ? policy_seed_pack.image.policy_generation : 1;
    for (std::size_t index = 0; index < declarations.size(); ++index) {
      const auto& declaration = declarations[index];
      if (declaration.kind != agent_catalog::AgentBootstrapDefinitionKind::policy ||
          declaration.primary_policy_index != index) continue;
      const auto principal = std::find_if(
          bootstrap_security_rows.agent_principals.begin(),
          bootstrap_security_rows.agent_principals.end(),
          [&](const auto& entry) { return entry.first == declaration.agent_type; });
      if (principal == bootstrap_security_rows.agent_principals.end()) continue;
      const auto link = GenerateEngineIdentityV7(UuidKind::object, bootstrap_seed);
      if (!link.ok()) return CatalogRowsBuildError(link.status, link.diagnostic);
      auto link_record = NativeAgentPrincipalBindingDefinition(
          link.value.value, principal->second.value, definition_identities.at(index).value,
          bootstrap_transaction_uuid, link_policy_generation);
      typed = AddSecurityCatalogRecord(&result.rows, &ordinal, bootstrap_seed + 2,
          std::move(link_record), sys_security_object.value, bootstrap_transaction_uuid);
      if (!typed.ok()) return typed;
      bootstrap_seed += 4;
    }
  }

  for (const auto& layout : AgentCatalogRecordLayouts()) {
    const std::string layout_payload =
        KeyValuePayload({{"table_name", layout},
                         {"system_table", "1"},
                         {"schema_path", "sys.agents"},
                         {"agent_catalog_layout", "1"},
                         {"engine_owned", "1"}});
    typed = AddTypedCatalogRecord(&result.rows,
                                  CatalogRecordKind::table_descriptor,
                                  &ordinal,
                                  bootstrap_seed,
                                  layout_payload,
                                  sys_agents_object.value);
    if (!typed.ok()) { return typed; }
    bootstrap_seed += 4;
  }

  const std::string seed_pack_payload =
      KeyValuePayload({{"seed_pack_name", image.seed_pack_name},
                       {"resource_seed_manifest_format_version", std::to_string(kResourceSeedManifestFormatCurrent)},
                       {"resource_seed_manifest_supported_min", std::to_string(kResourceSeedManifestFormatMinSupported)},
                       {"resource_seed_manifest_supported_max", std::to_string(kResourceSeedManifestFormatMaxSupported)},
                       {"seed_pack_version", image.seed_pack_version},
                       {"seed_pack_root", image.seed_pack_root},
                       {"manifest_path", image.manifest_path},
                       {"content_hash", image.content_hash},
                       {"i18n_version", image.i18n_version},
                       {"timezone_version", image.timezone_version},
                       {"charset_version", image.charset_version},
                       {"collation_version", image.collation_version},
                       {"locale_version", image.locale_version},
                       {"charset_content_hash", image.charset_content_hash},
                       {"collation_content_hash", image.collation_content_hash},
                       {"locale_content_hash", image.locale_content_hash},
                       {"timezone_content_hash", image.timezone_content_hash},
                       {"active", image.active ? "1" : "0"},
                       {"minimal_bootstrap", image.minimal_bootstrap ? "1" : "0"},
                       {"database_create_ready", image.database_create_ready ? "1" : "0"},
                       {"database_open_ready", image.database_open_ready ? "1" : "0"},
                       {"missing_seed_refusal_required", image.missing_seed_refusal_required ? "1" : "0"},
                       {"unsupported_upgrade_refusal_required", image.unsupported_upgrade_refusal_required ? "1" : "0"},
                       {"resource_bundle_records", std::to_string(image.resource_bundle_records)},
                       {"resource_artifact_records", std::to_string(image.resource_artifact_records)},
                       {"resource_activation_records", std::to_string(image.resource_activation_records)},
                       {"charset_records", std::to_string(image.charset_records)},
                       {"charset_alias_records", std::to_string(image.charset_alias_records)},
                       {"charset_mapping_artifacts", std::to_string(image.charset_mapping_artifacts)},
                       {"collation_records", std::to_string(image.collation_records)},
                       {"collation_tailoring_records", std::to_string(image.collation_tailoring_records)},
                       {"locale_records", std::to_string(image.locale_records)},
                       {"timezone_records", std::to_string(image.timezone_records)},
                       {"timezone_transition_records", std::to_string(image.timezone_transition_records)},
                       {"timezone_leap_second_records", std::to_string(image.timezone_leap_second_records)},
                       {"runtime_cache_invalidation_records", std::to_string(image.runtime_cache_invalidation_records)},
                       {"index_dependency_records", std::to_string(image.index_dependency_records)},
                       {"resource_epoch", std::to_string(image.resource_epoch)},
                       {"charset_epoch", std::to_string(image.charset_epoch)},
                       {"collation_epoch", std::to_string(image.collation_epoch)},
                       {"timezone_epoch", std::to_string(image.timezone_epoch)},
                       {"locale_epoch", std::to_string(image.locale_epoch)},
                       {"runtime_cache_epoch", std::to_string(image.runtime_cache_epoch)},
                       {"resource_alias_records", std::to_string(image.aliases.size())}});

  result.rows.push_back(Row(CatalogPageRowKind::resource_seed_pack, ordinal++, seed_pack_payload));

  const auto resource_bundle_object = GenerateEngineIdentityV7(UuidKind::object, config.creation_unix_epoch_millis + 50000);
  if (!resource_bundle_object.ok()) {
    return CatalogRowsBuildError(resource_bundle_object.status, resource_bundle_object.diagnostic);
  }

  const auto typed_bundle = AddTypedCatalogRecord(&result.rows,
                                                  CatalogRecordKind::resource_bundle,
                                                  &ordinal,
                                                  config.creation_unix_epoch_millis + 50001,
                                                  seed_pack_payload,
                                                  database_object.value,
                                                  resource_bundle_object.value);
  if (!typed_bundle.ok()) {
    return typed_bundle;
  }

  u64 resource_activation_seed = config.creation_unix_epoch_millis + 50020;
  for (const auto& family_version : image.family_versions) {
    const std::string family_payload =
        KeyValuePayload({{"family", ResourceSeedFamilyName(family_version.family)},
                         {"resource_version", family_version.version},
                         {"content_hash", family_version.content_hash},
                         {"activation_epoch", std::to_string(family_version.activation_epoch)},
                         {"resource_epoch", std::to_string(image.resource_epoch)},
                         {"runtime_cache_epoch", std::to_string(image.runtime_cache_epoch)},
                         {"active", family_version.active ? "1" : "0"},
                         {"resource_seed_pack", image.seed_pack_name},
                         {"activation_boundary", "database_create_tx1"},
                         {"cache_invalidation_publication_required", "1"},
                         {"audit_evidence", "resource_activation_record_v1"}});
    result.rows.push_back(Row(CatalogPageRowKind::resource_family_summary, ordinal++, family_payload));
    const auto activation_record = AddTypedCatalogRecord(&result.rows,
                                                         CatalogRecordKind::audit_evidence,
                                                         &ordinal,
                                                         resource_activation_seed,
                                                         family_payload,
                                                         resource_bundle_object.value);
    if (!activation_record.ok()) {
      return activation_record;
    }
    resource_activation_seed += 4;
  }

  for (const ResourceSeedArtifact& artifact : image.artifacts) {
    const std::string artifact_payload =
        KeyValuePayload({{"family", ResourceSeedFamilyName(artifact.family)},
                         {"canonical_path", artifact.canonical_path},
                         {"source_pattern", artifact.source_pattern},
                         {"content_hash", artifact.content_hash},
                         {"content_size_bytes", std::to_string(artifact.content_size_bytes)},
                         {"required_catalog_rows", artifact.required_catalog_rows},
                         {"create_time_action", artifact.create_time_action}});
    std::vector<std::string> artifact_fragments;
    if (!scratchbird::core::resources::EncodeResourceSeedArtifactContent(artifact, &artifact_fragments)) {
      const auto refused = LifecycleError("SB_RESOURCE_SEED_INVALID",
          "resource.seed_pack.artifact_content_invalid", config.path);
      return CatalogRowsBuildError(refused.status, refused.diagnostic);
    }
    for (auto& fragment : artifact_fragments)
      result.rows.push_back(Row(CatalogPageRowKind::resource_seed_artifact, ordinal++, std::move(fragment)));
    const auto typed_artifact = AddTypedCatalogRecord(&result.rows,
                                                      CatalogRecordKind::resource_artifact,
                                                      &ordinal,
                                                      config.creation_unix_epoch_millis + 50100 + ordinal * 2,
                                                      artifact_payload,
                                                      resource_bundle_object.value,
                                                      TypedUuid{UuidKind::object, artifact.artifact_uuid});
    if (!typed_artifact.ok()) {
      return typed_artifact;
    }
  }

  const auto encode_alias = [&](const ResourceSeedAlias& alias) {
    scratchbird::core::catalog::CatalogResourceAliasRecord record;
    record.family = static_cast<u64>(alias.family);
    record.alias = alias.alias; record.canonical_name = alias.canonical_name;
    if (!alias.canonical_resource_uuid.is_nil())
      record.target_uuid = TypedUuid{UuidKind::object, alias.canonical_resource_uuid};
    record.source_path = alias.source_path; record.resource_epoch = image.resource_epoch;
    if (alias.family == ResourceSeedFamily::charset) {
      record.family_epoch = image.charset_epoch; record.family_version = image.charset_version;
    } else if (alias.family == ResourceSeedFamily::collation) {
      record.family_epoch = image.collation_epoch; record.family_version = image.collation_version;
    } else if (alias.family == ResourceSeedFamily::timezone_source || alias.family == ResourceSeedFamily::timezone_tables) {
      record.family_epoch = image.timezone_epoch; record.family_version = image.timezone_version;
    }
    record.seed_pack_name = image.seed_pack_name; record.seed_pack_version = image.seed_pack_version;
    record.loaded_at_database_create = true; record.engine_owned = true;
    record.creator_transaction_number = kBootstrapCatalogTransactionId;
    return scratchbird::core::catalog::EncodeCatalogResourceAliasRecord(record);
  };
  for (const ResourceSeedAlias& alias : image.aliases) {
    CatalogPageRowKind row_kind = CatalogPageRowKind::resource_family_summary;
    if (alias.family == ResourceSeedFamily::charset) {
      row_kind = CatalogPageRowKind::charset_alias_record;
    } else if (alias.family == ResourceSeedFamily::collation) {
      row_kind = CatalogPageRowKind::collation_record;
    } else if (alias.family == ResourceSeedFamily::timezone_tables ||
               alias.family == ResourceSeedFamily::timezone_source) {
      row_kind = CatalogPageRowKind::timezone_record;
    }
    const auto encoded = encode_alias(alias);
    if (!encoded.ok()) {
      const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing", config.path, "resource_alias_binary_payload_invalid");
      return CatalogRowsBuildError(refused.status, refused.diagnostic);
    }
    result.rows.push_back(Row(row_kind, ordinal++, {encoded.bytes.begin(), encoded.bytes.end()}));
  }

  u64 resource_catalog_seed = config.creation_unix_epoch_millis + 70000;
  for (const auto& charset : image.charsets) {
    const TypedUuid object_uuid{UuidKind::object, charset.resource_uuid};
    scratchbird::core::catalog::CatalogCharsetRecord record;
    record.canonical_name=charset.canonical_name;
    record.resource_uuid=object_uuid;
    record.aliases=charset.aliases; record.description=charset.description;
    record.min_bytes=charset.min_bytes; record.max_bytes=charset.max_bytes;
    record.variable_width=charset.variable_width; record.encoding_type=charset.encoding_type;
    record.iana_name=charset.iana_name; record.supported_by=charset.supported_by;
    record.default_collation_name=charset.default_collation_name;
    if (!charset.default_collation_uuid.is_nil())
      record.default_collation_uuid=TypedUuid{UuidKind::object,charset.default_collation_uuid};
    record.source_path=charset.source_path; record.resource_epoch=charset.resource_epoch;
    record.family_epoch=charset.family_epoch; record.family_version=charset.family_version;
    record.resource_seed_pack=image.seed_pack_name; record.resource_seed_version=image.seed_pack_version;
    record.loaded_at_database_create=true; record.engine_owned=true;
    record.creator_transaction_number=kBootstrapCatalogTransactionId;
    const auto encoded_resource=scratchbird::core::catalog::EncodeCatalogCharsetRecord(record);
    if (!encoded_resource.ok()) {
      const auto refused=LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing",config.path,"charset_binary_payload_invalid");
      return CatalogRowsBuildError(refused.status,refused.diagnostic);
    }
    const std::string resource_payload(encoded_resource.bytes.begin(),encoded_resource.bytes.end());
    typed = AddTypedCatalogRecord(&result.rows,
                                  CatalogRecordKind::charset,
                                  &ordinal,
                                  resource_catalog_seed,
                                  resource_payload,
                                  resource_bundle_object.value,
                                  object_uuid);
    if (!typed.ok()) { return typed; }
    resource_catalog_seed += 4;
  }

  for (const auto& collation : image.collations) {
    const TypedUuid object_uuid{UuidKind::object, collation.resource_uuid};
    const TypedUuid parent_uuid{UuidKind::object, collation.charset_uuid};
    scratchbird::core::catalog::CatalogCollationRecord record;
    record.canonical_name=collation.canonical_name; record.resource_uuid=object_uuid;
    record.charset_name=collation.charset_name; record.charset_uuid=parent_uuid;
    record.default_for_charset=collation.default_for_charset;
    record.default_authority=collation.default_authority;
    record.case_insensitive=collation.case_insensitive; record.accent_insensitive=collation.accent_insensitive;
    record.comparison_profile=collation.comparison_profile;
    record.language=collation.language; record.description=collation.description;
    record.supported_by=collation.supported_by; record.source_path=collation.source_path;
    record.resource_epoch=collation.resource_epoch; record.family_epoch=collation.family_epoch;
    record.family_version=collation.family_version; record.resource_seed_pack=image.seed_pack_name;
    record.resource_seed_version=image.seed_pack_version; record.loaded_at_database_create=true;
    record.engine_owned=true; record.creator_transaction_number=kBootstrapCatalogTransactionId;
    const auto encoded_resource=scratchbird::core::catalog::EncodeCatalogCollationRecord(record);
    if (!encoded_resource.ok()) {
      const auto refused=LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing",config.path,"collation_binary_payload_invalid");
      return CatalogRowsBuildError(refused.status,refused.diagnostic);
    }
    const std::string resource_payload(encoded_resource.bytes.begin(),encoded_resource.bytes.end());
    typed = AddTypedCatalogRecord(&result.rows,
                                  CatalogRecordKind::collation,
                                  &ordinal,
                                  resource_catalog_seed,
                                  resource_payload,
                                  parent_uuid,
                                  object_uuid);
    if (!typed.ok()) { return typed; }
    resource_catalog_seed += 4;
  }

  std::set<std::tuple<u16,u16,std::string,scratchbird::core::platform::Uuid,std::string>> emitted_resource_alias_records;
  for (const ResourceSeedAlias& alias : image.aliases) {
    CatalogRecordKind resource_kind = CatalogRecordKind::unknown;
    if (alias.family == ResourceSeedFamily::charset) {
      if (alias.alias == alias.canonical_name) {
        continue;
      }
      resource_kind = CatalogRecordKind::charset_alias;
    } else if (alias.family == ResourceSeedFamily::collation) {
      continue;
    } else {
      continue;
    }

    const auto dedupe_key = std::make_tuple(static_cast<u16>(resource_kind), static_cast<u16>(alias.family),
        alias.alias, alias.canonical_resource_uuid,
        alias.canonical_resource_uuid.is_nil() ? alias.canonical_name : std::string{});
    if (!emitted_resource_alias_records.insert(dedupe_key).second) {
      continue;
    }

    TypedUuid parent_uuid = resource_bundle_object.value;
    if (resource_kind == CatalogRecordKind::charset_alias) {
      parent_uuid = TypedUuid{UuidKind::object, alias.canonical_resource_uuid};
    }
    std::string resource_payload =
        KeyValuePayload({{"family", ResourceSeedFamilyName(alias.family)},
                         {"alias", alias.alias},
                         {"canonical_name", alias.canonical_name},
                         {"source_path", alias.source_path},
                         {"resource_epoch", std::to_string(image.resource_epoch)},
                         {"family_epoch",
                          std::to_string(alias.family == ResourceSeedFamily::charset
                                             ? image.charset_epoch
                                             : 0)},
                         {"family_version",
                          alias.family == ResourceSeedFamily::charset
                              ? image.charset_version
                              : ""},
                         {"resource_seed_pack", image.seed_pack_name},
                         {"resource_seed_version", image.seed_pack_version},
                         {"loaded_at_database_create", "1"},
                         {"engine_owned", "1"}});
    if (resource_kind == CatalogRecordKind::charset_alias) {
      const auto encoded = encode_alias(alias);
      if (!encoded.ok()) {
        const auto refused = LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
            "catalog.record_codec.fields_missing", config.path, "resource_alias_binary_payload_invalid");
        return CatalogRowsBuildError(refused.status, refused.diagnostic);
      }
      resource_payload.assign(encoded.bytes.begin(), encoded.bytes.end());
    }
    typed = AddTypedCatalogRecord(&result.rows,
                                  resource_kind,
                                  &ordinal,
                                  resource_catalog_seed,
                                  resource_payload,
                                  parent_uuid);
    if (!typed.ok()) { return typed; }
    resource_catalog_seed += 4;
  }

  for (const auto& timezone:image.timezones) {
    ResourceSeedAlias canonical;
    canonical.family=ResourceSeedFamily::timezone_source; canonical.alias=timezone.canonical_name;
    canonical.canonical_name=timezone.canonical_name;canonical.canonical_resource_uuid=timezone.resource_uuid;
    canonical.source_path=timezone.source_path;
    const auto encoded=encode_alias(canonical);
    if (!encoded.ok()) {
      const auto refused=LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing",config.path,"timezone_binary_payload_invalid");
      return CatalogRowsBuildError(refused.status,refused.diagnostic);
    }
    const auto added=AddTypedCatalogRecord(&result.rows,CatalogRecordKind::timezone,&ordinal,
        resource_catalog_seed,{encoded.bytes.begin(),encoded.bytes.end()},resource_bundle_object.value,
        TypedUuid{UuidKind::object,timezone.resource_uuid});
    if (!added.ok())return added;
    resource_catalog_seed+=4;
  }
  for (const ResourceSeedArtifact& artifact : image.artifacts) {
    CatalogRecordKind resource_detail_kind = CatalogRecordKind::unknown;
    if (artifact.family == ResourceSeedFamily::timezone_source ||
        artifact.family == ResourceSeedFamily::timezone_tables) {
      resource_detail_kind = CatalogRecordKind::timezone_transition;
    } else if (artifact.family == ResourceSeedFamily::timezone_leaps) {
      resource_detail_kind = CatalogRecordKind::timezone_leap_second;
    } else if (artifact.family == ResourceSeedFamily::locale ||
               artifact.family == ResourceSeedFamily::uca ||
               artifact.family == ResourceSeedFamily::uca_manifest) {
      resource_detail_kind = CatalogRecordKind::collation_tailoring;
    } else {
      continue;
    }
    const std::string detail_payload =
        KeyValuePayload({{"family", ResourceSeedFamilyName(artifact.family)},
                         {"canonical_path", artifact.canonical_path},
                         {"content_hash", artifact.content_hash},
                         {"content_size_bytes", std::to_string(artifact.content_size_bytes)},
                         {"required_catalog_rows", artifact.required_catalog_rows},
                         {"create_time_action", artifact.create_time_action},
                         {"resource_seed_pack", image.seed_pack_name},
                         {"resource_seed_version", image.seed_pack_version},
                         {"loaded_at_database_create", "1"},
                         {"engine_owned", "1"}});
    typed = AddTypedCatalogRecord(&result.rows,
                                  resource_detail_kind,
                                  &ordinal,
                                  resource_catalog_seed,
                                  detail_payload,
                                  resource_bundle_object.value);
    if (!typed.ok()) { return typed; }
    resource_catalog_seed += 4;
  }

  for (const auto& dependency : image.index_dependencies) {
    std::vector<std::pair<std::string, std::string>> fields = {
        {"index_name", dependency.dependent_artifact_name},
        {"system_index", "1"},
        {"dependent_artifact_class", dependency.dependent_artifact_class},
        {"resource_family", ResourceSeedFamilyName(dependency.family)},
        {"required_resource_version", dependency.required_version},
        {"required_resource_hash", dependency.required_content_hash},
        {"dependency_epoch", std::to_string(dependency.dependency_epoch)},
        {"resource_epoch", std::to_string(image.resource_epoch)},
        {"runtime_cache_epoch", std::to_string(image.runtime_cache_epoch)},
        {"compatibility_proof_required", "1"},
        {"index_rebuild_required_on_epoch_change", "1"},
        {"resource_dependency_evidence", dependency.compatibility_evidence},
        {"resource_seed_pack", image.seed_pack_name},
        {"resource_seed_version", image.seed_pack_version},
        {"loaded_at_database_create", "1"},
        {"engine_owned", "1"},
    };
    if (dependency.dependent_artifact_name == "sys.catalog.resource_seed_text_order_dependency_idx") {
      fields.push_back({"resource_families", "charset,collation,locale"});
      fields.push_back({"charset_version", image.charset_version});
      fields.push_back({"charset_epoch", std::to_string(image.charset_epoch)});
      fields.push_back({"collation_version", image.collation_version});
      fields.push_back({"collation_epoch", std::to_string(image.collation_epoch)});
      fields.push_back({"locale_version", image.locale_version});
      fields.push_back({"locale_epoch", std::to_string(image.locale_epoch)});
      fields.push_back({"key", "family,canonical_name,resource_epoch"});
    } else {
      fields.push_back({"resource_families", "timezone"});
      fields.push_back({"timezone_version", image.timezone_version});
      fields.push_back({"timezone_epoch", std::to_string(image.timezone_epoch)});
      fields.push_back({"key", "timezone_name,activation_epoch"});
    }
    const auto typed_dependency = AddTypedCatalogRecord(&result.rows,
                                                        CatalogRecordKind::index_descriptor,
                                                        &ordinal,
                                                        resource_catalog_seed,
                                                        KeyValuePayload(fields),
                                                        resource_bundle_object.value);
    if (!typed_dependency.ok()) {
      return typed_dependency;
    }
    resource_catalog_seed += 4;
  }

  const std::array<std::pair<CatalogPageRowKind, std::pair<CatalogRecordKind, u32>>, 7> summaries = {{
      {CatalogPageRowKind::charset_record, {CatalogRecordKind::charset, image.charset_records}},
      {CatalogPageRowKind::charset_alias_record, {CatalogRecordKind::charset_alias, image.charset_alias_records}},
      {CatalogPageRowKind::collation_record, {CatalogRecordKind::collation, image.collation_records}},
      {CatalogPageRowKind::collation_tailoring_record, {CatalogRecordKind::collation_tailoring, image.collation_tailoring_records}},
      {CatalogPageRowKind::timezone_record, {CatalogRecordKind::timezone, image.timezone_records}},
      {CatalogPageRowKind::timezone_transition_record, {CatalogRecordKind::timezone_transition, image.timezone_transition_records}},
      {CatalogPageRowKind::timezone_leap_second_record, {CatalogRecordKind::timezone_leap_second, image.timezone_leap_second_records}},
  }};
  for (const auto& summary : summaries) {
    if (summary.second.first == CatalogRecordKind::charset ||
        summary.second.first == CatalogRecordKind::charset_alias ||
        summary.second.first == CatalogRecordKind::timezone ||
        summary.second.first == CatalogRecordKind::collation) continue;
    const std::string payload = KeyValuePayload({{"record_count", std::to_string(summary.second.second)}});
    result.rows.push_back(Row(summary.first, ordinal++, payload));
    const auto typed_summary = AddTypedCatalogRecord(&result.rows,
                                                     summary.second.first,
                                                     &ordinal,
                                                     config.creation_unix_epoch_millis + 60000 + ordinal * 2,
                                                     payload,
                                                     resource_bundle_object.value);
    if (!typed_summary.ok()) {
      return typed_summary;
    }
  }
  std::vector<CatalogTypedRecord> resource_graph;
  for (const auto& row : result.rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
    const auto decoded=DecodeCatalogTypedRecord(row);
    if (!decoded.ok()) return CatalogRowsBuildError(decoded.status,decoded.diagnostic);
    resource_graph.push_back(decoded.record);
  }
  if (image.charset_records != image.charsets.size() || image.collation_records != image.collations.size() ||
      !scratchbird::core::catalog::ValidateCatalogResourceGraph(resource_graph)) {
    const auto refused=LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
        "catalog.record_codec.fields_missing",config.path,"resource_binary_payload_or_graph_invalid");
    return CatalogRowsBuildError(refused.status,refused.diagnostic);
  }
  // SEARCH_KEY: SB_CREATE_REGISTERS_ALL_OBJECT_NAMES. Every named SQL object
  // create wrote gets its lookup entry, unless it already has one.
  {
    std::set<scratchbird::core::platform::Uuid> named;
    std::vector<std::pair<TypedUuid, CreateObjectName>> pending;
    for (const auto& row : result.rows) {
      if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
      const auto decoded = DecodeCatalogTypedRecord(row);
      if (!decoded.ok()) return CatalogRowsBuildError(decoded.status, decoded.diagnostic);
      if (decoded.record.header.kind == CatalogRecordKind::localized_name) {
        const auto name = scratchbird::core::catalog::DecodeCatalogLocalizedName(
            decoded.record.payload);
        if (name.ok()) named.insert(name.record->target_object_uuid.value);
        continue;
      }
      if (auto object_name = CreateObjectNameFor(decoded.record))
        pending.push_back({decoded.record.header.object_uuid, std::move(*object_name)});
    }
    u64 name_seed = config.creation_unix_epoch_millis + 15000;
    u64 filespace_ordinal = 0;
    for (auto& [object, object_name] : pending) {
      if (object_name.object_class == "filespace") {
        object_name.path = object_name.name = "filespace_" + std::to_string(filespace_ordinal++);
      }
      if (named.contains(object.value)) continue;
      const auto added = AddLocalizedName(&result.rows, &ordinal, name_seed, object, "en",
          object_name.path, object_name.name);
      if (!added.ok()) return added;
      named.insert(object.value);
      name_seed += 4;
    }
  }
  return result;
}

std::optional<ResourceSeedCatalogImage> BuildResourceImageFromCatalogRows(const std::vector<CatalogPageRow>& rows) {
  ResourceSeedCatalogImage image;
  std::vector<std::string_view> artifact_fragments;
  for (const auto& row : rows)
    if (row.kind == CatalogPageRowKind::resource_seed_artifact) artifact_fragments.push_back(row.payload);
  if (!scratchbird::core::resources::DecodeResourceSeedArtifactContents(artifact_fragments, &image.artifacts))
    return std::nullopt;
  std::map<scratchbird::core::platform::Uuid, const ResourceSeedArtifact*> artifacts_by_id;
  std::set<scratchbird::core::platform::Uuid> verified_artifacts;
  for (const auto& artifact : image.artifacts) artifacts_by_id.emplace(artifact.artifact_uuid, &artifact);
  std::vector<scratchbird::core::catalog::CatalogCharsetRecord> charsets;
  std::vector<scratchbird::core::catalog::CatalogCollationRecord> collations;
  std::vector<scratchbird::core::catalog::CatalogResourceAliasRecord> aliases;
  std::vector<scratchbird::core::catalog::CatalogResourceAliasRecord> timezones;
  for (const CatalogPageRow& row : rows) {
    if (row.kind == CatalogPageRowKind::resource_seed_artifact) continue;
    if (row.kind == CatalogPageRowKind::charset_alias_record ||
        row.kind == CatalogPageRowKind::collation_record ||
        (row.kind == CatalogPageRowKind::timezone_record && row.payload.starts_with("SBCV"))) {
      const auto decoded = scratchbird::core::catalog::DecodeCatalogResourceAliasRecord(row.payload);
      if (!decoded.ok()) return std::nullopt;
      const auto family = decoded.record->family;
      if ((row.kind == CatalogPageRowKind::charset_alias_record && family != 0) ||
          (row.kind == CatalogPageRowKind::collation_record && family != 3) ||
          (row.kind == CatalogPageRowKind::timezone_record && family != 9 && family != 10)) return std::nullopt;
      aliases.push_back(*decoded.record);
      continue;
    }
    const auto fields = row.kind == CatalogPageRowKind::typed_catalog_record
        ? std::map<std::string,std::string>{} : ParseKeyValuePayload(row.payload);
    if (row.kind == CatalogPageRowKind::resource_seed_pack) {
      image.seed_pack_name = fields.count("seed_pack_name") == 0 ? "" : fields.at("seed_pack_name");
      image.seed_pack_version = fields.count("seed_pack_version") == 0 ? "" : fields.at("seed_pack_version");
      image.seed_pack_root = fields.count("seed_pack_root") == 0 ? "" : fields.at("seed_pack_root");
      image.manifest_path = fields.count("manifest_path") == 0 ? "" : fields.at("manifest_path");
      image.content_hash = fields.count("content_hash") == 0 ? "" : fields.at("content_hash");
      image.i18n_version = fields.count("i18n_version") == 0 ? "" : fields.at("i18n_version");
      image.timezone_version = fields.count("timezone_version") == 0 ? "" : fields.at("timezone_version");
      image.charset_version = fields.count("charset_version") == 0 ? "" : fields.at("charset_version");
      image.collation_version = fields.count("collation_version") == 0 ? "" : fields.at("collation_version");
      image.locale_version = fields.count("locale_version") == 0 ? "" : fields.at("locale_version");
      image.charset_content_hash = fields.count("charset_content_hash") == 0 ? "" : fields.at("charset_content_hash");
      image.collation_content_hash = fields.count("collation_content_hash") == 0 ? "" : fields.at("collation_content_hash");
      image.locale_content_hash = fields.count("locale_content_hash") == 0 ? "" : fields.at("locale_content_hash");
      image.timezone_content_hash = fields.count("timezone_content_hash") == 0 ? "" : fields.at("timezone_content_hash");
      image.active = ParseU32Field(fields, "active") != 0;
      image.minimal_bootstrap = ParseU32Field(fields, "minimal_bootstrap") != 0;
      image.database_create_ready = ParseU32Field(fields, "database_create_ready") != 0;
      image.database_open_ready = ParseU32Field(fields, "database_open_ready") != 0;
      image.missing_seed_refusal_required = ParseU32Field(fields, "missing_seed_refusal_required") != 0;
      image.unsupported_upgrade_refusal_required = ParseU32Field(fields, "unsupported_upgrade_refusal_required") != 0;
      image.resource_bundle_records = ParseU32Field(fields, "resource_bundle_records");
      image.resource_artifact_records = ParseU32Field(fields, "resource_artifact_records");
      image.resource_activation_records = ParseU32Field(fields, "resource_activation_records");
      image.charset_records = ParseU32Field(fields, "charset_records");
      image.charset_alias_records = ParseU32Field(fields, "charset_alias_records");
      image.charset_mapping_artifacts = ParseU32Field(fields, "charset_mapping_artifacts");
      image.collation_records = ParseU32Field(fields, "collation_records");
      image.collation_tailoring_records = ParseU32Field(fields, "collation_tailoring_records");
      image.locale_records = ParseU32Field(fields, "locale_records");
      image.timezone_records = ParseU32Field(fields, "timezone_records");
      image.timezone_transition_records = ParseU32Field(fields, "timezone_transition_records");
      image.timezone_leap_second_records = ParseU32Field(fields, "timezone_leap_second_records");
      image.runtime_cache_invalidation_records = ParseU32Field(fields, "runtime_cache_invalidation_records");
      image.index_dependency_records = ParseU32Field(fields, "index_dependency_records");
      image.resource_epoch = ParseU64Field(fields, "resource_epoch");
      image.charset_epoch = ParseU64Field(fields, "charset_epoch");
      image.collation_epoch = ParseU64Field(fields, "collation_epoch");
      image.timezone_epoch = ParseU64Field(fields, "timezone_epoch");
      image.locale_epoch = ParseU64Field(fields, "locale_epoch");
      image.runtime_cache_epoch = ParseU64Field(fields, "runtime_cache_epoch");
      auto add_family = [&image](ResourceSeedFamily family,
                                 const std::string& version,
                                 const std::string& content_hash,
                                 u64 epoch) {
        if (version.empty() || content_hash.empty() || epoch == 0) {
          return;
        }
        scratchbird::core::resources::ResourceSeedFamilyVersion family_version;
        family_version.family = family;
        family_version.version = version;
        family_version.content_hash = content_hash;
        family_version.activation_epoch = epoch;
        family_version.active = true;
        image.family_versions.push_back(std::move(family_version));
      };
      add_family(ResourceSeedFamily::charset,
                 image.charset_version,
                 image.charset_content_hash,
                 image.charset_epoch);
      add_family(ResourceSeedFamily::collation,
                 image.collation_version,
                 image.collation_content_hash,
                 image.collation_epoch);
      add_family(ResourceSeedFamily::locale,
                 image.locale_version,
                 image.locale_content_hash,
                 image.locale_epoch);
      add_family(ResourceSeedFamily::timezone_version,
                 image.timezone_version,
                 image.timezone_content_hash,
                 image.timezone_epoch);
    } else if (row.kind == CatalogPageRowKind::timezone_record && fields.count("alias") != 0) {
      return std::nullopt;  // No prototype text alias fallback.
    } else if (row.kind == CatalogPageRowKind::typed_catalog_record) {
      const auto decoded = DecodeCatalogTypedRecord(row);
      if (!decoded.ok()) {
        return std::nullopt;
      }
      if (decoded.record.header.kind == CatalogRecordKind::resource_artifact) {
        const auto found = artifacts_by_id.find(decoded.record.header.object_uuid.value);
        if (found == artifacts_by_id.end() || !verified_artifacts.insert(found->first).second)
          return std::nullopt;
        const auto& artifact = *found->second;
        const auto metadata = ParseKeyValuePayload(decoded.record.payload);
        const auto matches = [&](const char* key, const std::string& expected) {
          const auto entry = metadata.find(key);
          return entry != metadata.end() && entry->second == expected;
        };
        if (!matches("family", ResourceSeedFamilyName(artifact.family)) ||
            !matches("canonical_path", artifact.canonical_path) ||
            !matches("source_pattern", artifact.source_pattern) ||
            !matches("content_hash", artifact.content_hash) ||
            !matches("content_size_bytes", std::to_string(artifact.content_size_bytes)) ||
            !matches("required_catalog_rows", artifact.required_catalog_rows) ||
            !matches("create_time_action", artifact.create_time_action) ||
            !matches("creator_tx", std::to_string(kBootstrapCatalogTransactionId))) return std::nullopt;
        continue;
      }
      if (decoded.record.header.kind == CatalogRecordKind::charset) {
        auto payload=scratchbird::core::catalog::DecodeCatalogCharsetRecord(decoded.record.payload);
        if (!payload.ok()) return std::nullopt;
        charsets.push_back(std::move(*payload.record));
        continue;
      }
      if (decoded.record.header.kind == CatalogRecordKind::collation) {
        auto payload=scratchbird::core::catalog::DecodeCatalogCollationRecord(decoded.record.payload);
        if (!payload.ok()) return std::nullopt;
        collations.push_back(std::move(*payload.record));
        continue;
      }
      if (decoded.record.header.kind == CatalogRecordKind::timezone) {
        const auto payload=scratchbird::core::catalog::DecodeCatalogResourceAliasRecord(decoded.record.payload);
        if (!payload.ok())return std::nullopt;
        timezones.push_back(*payload.record);continue;
      }
      if (decoded.record.header.kind != CatalogRecordKind::index_descriptor) continue;
      const auto typed_fields=ParseKeyValuePayload(decoded.record.payload);
      if (typed_fields.count("resource_dependency_evidence") == 0 ||
          typed_fields.count("index_name") == 0 ||
          typed_fields.count("resource_family") == 0) {
        continue;
      }
      scratchbird::core::resources::ResourceSeedIndexDependencyEvidence dependency;
      dependency.dependent_artifact_name = typed_fields.at("index_name");
      dependency.dependent_artifact_class =
          typed_fields.count("dependent_artifact_class") == 0
              ? "index"
              : typed_fields.at("dependent_artifact_class");
      dependency.family = ParseResourceFamilyName(typed_fields.at("resource_family"));
      dependency.required_version =
          typed_fields.count("required_resource_version") == 0
              ? ""
              : typed_fields.at("required_resource_version");
      dependency.required_content_hash =
          typed_fields.count("required_resource_hash") == 0
              ? ""
              : typed_fields.at("required_resource_hash");
      dependency.dependency_epoch = ParseU64Field(typed_fields, "dependency_epoch");
      dependency.compatibility_proven = true;
      dependency.compatibility_evidence = typed_fields.at("resource_dependency_evidence");
      image.index_dependencies.push_back(std::move(dependency));
    }
  }
  if (verified_artifacts.size() != image.artifacts.size() ||
      image.resource_artifact_records != image.artifacts.size()) return std::nullopt;
  if (image.charset_records != charsets.size() || image.collation_records != collations.size())
    return std::nullopt;
  for (const auto& r:charsets) {
    if (!r.loaded_at_database_create || !r.engine_owned ||
        r.creator_transaction_number!=kBootstrapCatalogTransactionId) return std::nullopt;
    if (r.resource_seed_pack!=image.seed_pack_name || r.resource_seed_version!=image.seed_pack_version ||
        r.resource_epoch!=image.resource_epoch || r.family_epoch!=image.charset_epoch ||
        r.family_version!=image.charset_version) return std::nullopt;
    ResourceSeedCharsetDescriptor charset;
    charset.resource_uuid=r.resource_uuid.value;
    charset.canonical_name=r.canonical_name; charset.description=r.description; charset.aliases=r.aliases;
    charset.min_bytes=static_cast<u32>(r.min_bytes); charset.max_bytes=static_cast<u32>(r.max_bytes);
    charset.variable_width=r.variable_width; charset.encoding_type=r.encoding_type; charset.iana_name=r.iana_name;
    charset.supported_by=r.supported_by; charset.default_collation_name=r.default_collation_name;
    if (r.default_collation_uuid)
      charset.default_collation_uuid=r.default_collation_uuid->value;
    charset.source_path=r.source_path; charset.resource_epoch=r.resource_epoch;
    charset.family_epoch=r.family_epoch; charset.family_version=r.family_version;
    image.charsets.push_back(std::move(charset));
  }
  for (const auto& r:collations) {
    if (!r.loaded_at_database_create || !r.engine_owned ||
        r.creator_transaction_number!=kBootstrapCatalogTransactionId) return std::nullopt;
    if (r.resource_seed_pack!=image.seed_pack_name || r.resource_seed_version!=image.seed_pack_version ||
        r.resource_epoch!=image.resource_epoch || r.family_epoch!=image.collation_epoch ||
        r.family_version!=image.collation_version) return std::nullopt;
    ResourceSeedCollationDescriptor collation;
    collation.resource_uuid=r.resource_uuid.value;
    collation.canonical_name=r.canonical_name; collation.charset_name=r.charset_name;
    collation.charset_uuid=r.charset_uuid.value;
    collation.default_for_charset=r.default_for_charset; collation.default_authority=r.default_authority;
    collation.case_insensitive=r.case_insensitive; collation.accent_insensitive=r.accent_insensitive;
    collation.comparison_profile=r.comparison_profile;
    collation.language=r.language; collation.description=r.description; collation.supported_by=r.supported_by;
    collation.source_path=r.source_path; collation.resource_epoch=r.resource_epoch;
    collation.family_epoch=r.family_epoch; collation.family_version=r.family_version;
    image.collations.push_back(std::move(collation));
  }
  for (const auto& record : aliases) {
    if (!record.loaded_at_database_create || !record.engine_owned ||
        record.creator_transaction_number != kBootstrapCatalogTransactionId ||
        record.seed_pack_name != image.seed_pack_name || record.seed_pack_version != image.seed_pack_version ||
        record.resource_epoch != image.resource_epoch) return std::nullopt;
    if ((record.family == 0 && (record.family_epoch != image.charset_epoch || record.family_version != image.charset_version)) ||
        (record.family == 3 && (record.family_epoch != image.collation_epoch || record.family_version != image.collation_version)) ||
        ((record.family == 9 || record.family == 10) &&
         (record.family_epoch != image.timezone_epoch || record.family_version != image.timezone_version)))
      return std::nullopt;
    ResourceSeedAlias alias;
    alias.family = static_cast<ResourceSeedFamily>(record.family); alias.alias = record.alias;
    alias.canonical_name = record.canonical_name; alias.source_path = record.source_path;
    if (record.target_uuid) alias.canonical_resource_uuid = record.target_uuid->value;
    image.aliases.push_back(std::move(alias));
  }
  for (const auto& record:timezones) {
    if (record.family!=9 || record.alias!=record.canonical_name || !record.target_uuid ||
        !record.loaded_at_database_create || !record.engine_owned || record.creator_transaction_number!=kBootstrapCatalogTransactionId ||
        record.seed_pack_name!=image.seed_pack_name || record.seed_pack_version!=image.seed_pack_version ||
        record.resource_epoch!=image.resource_epoch || record.family_epoch!=image.timezone_epoch ||
        record.family_version!=image.timezone_version)return std::nullopt;
    scratchbird::core::resources::ResourceSeedTimezoneDescriptor timezone;
    timezone.resource_uuid=record.target_uuid->value;timezone.canonical_name=record.canonical_name;
    timezone.source_path=record.source_path;timezone.resource_epoch=record.resource_epoch;
    timezone.family_epoch=record.family_epoch;timezone.family_version=record.family_version;
    image.timezones.push_back(std::move(timezone));
  }
  return image;
}

PolicySeedPackCatalogImage BuildPolicyImageFromCatalogRows(const std::vector<CatalogPageRow>& rows,
                                                          const TypedUuid& committed_origin) {
  PolicySeedPackCatalogImage image;
  std::set<scratchbird::core::catalog::BootstrapPolicyArea> profile_areas;
  u32 default_policy_records_from_catalog = 0;
  u64 native_providers=0,native_local_enabled=0,native_external_disabled=0,native_profiles=0;
  std::set<Uuid> native_identities;
  std::map<Uuid,scratchbird::core::catalog::CatalogMemoryConfiguration> memory_configurations;
  std::set<Uuid> bound_memory_configurations;
  u64 native_packs=0,pack_summaries=0;
  std::string_view selected_pack_payload;
  Uuid selected_pack_identity;
  for (const CatalogPageRow& row : rows) {
    if (row.kind == CatalogPageRowKind::policy_seed_pack) {
      namespace c=scratchbird::core::catalog;
      const auto decoded=c::DecodeCatalogBootstrapPolicyPack(row.payload);
      if(!decoded.ok()||++pack_summaries!=1) {
        image.native_definition_error=c::CatalogValueError::invalid_value;continue;
      }
      const auto& pack=*decoded.record;
      selected_pack_payload=row.payload;selected_pack_identity=pack.policy_pack_uuid;
      image.active = true;
      // 3b: the record carries no text id, version or status text; the pack is
      // identified by its UUID and content hash, the status is a constant.
      image.policy_pack_uuid=pack.policy_pack_uuid;
      image.content_sha256=HexDigest(pack.content_sha256.data(),pack.content_sha256.size());
      if(pack.declared_signature_status!=c::BootstrapSignatureStatus::signature_ready_unsigned)
        image.native_definition_error=c::CatalogValueError::invalid_value;
      if(pack.imported_schema_version>std::numeric_limits<u32>::max()||pack.generation>std::numeric_limits<u32>::max()||
          std::any_of(pack.declared_counts.begin(),pack.declared_counts.end(),[](u64 n){return n>std::numeric_limits<u32>::max();})) {
        image.native_definition_error=c::CatalogValueError::invalid_value;continue;
      }
      image.schema_version=static_cast<u32>(pack.imported_schema_version);image.policy_generation=static_cast<u32>(pack.generation);
      image.create_time_only=pack.create_time_only;image.post_create_filesystem_authority=pack.post_create_filesystem_authority;
      image.local_password_only=pack.local_password_only;
      image.materialized_inside_create_transaction=true;image.requires_mga_catalog_commit=true;
      image.security_provider_records=pack.declared_counts[0];image.enabled_local_password_provider_records=pack.declared_counts[1];
      image.external_provider_disabled_records=pack.declared_counts[2];image.role_records=pack.declared_counts[3];
      image.group_records=pack.declared_counts[4];image.group_membership_records=pack.declared_counts[5];image.grant_records=pack.declared_counts[6];
      image.policy_profile_records=pack.declared_counts[7];image.default_policy_records=pack.declared_counts[8];
      if(pack.origin_transaction_uuid.kind!=committed_origin.kind||pack.origin_transaction_uuid.value!=committed_origin.value||
          pack.origin_local_transaction_id!=kBootstrapCatalogTransactionId)
        image.native_definition_error=c::CatalogValueError::invalid_value;
      continue;
    }
    if (row.kind != CatalogPageRowKind::typed_catalog_record) {
      continue;
    }
    // Keep text views in the immutable row backing, not in the temporary
    // owning record decoder. Reopen never consults the original import path.
    const auto borrowed=scratchbird::core::catalog::DecodeCatalogTypedRecordView(row.kind,row.payload);
    if(borrowed.ok()&&scratchbird::core::catalog::IsCatalogMemoryConfigurationPayload(borrowed.record->payload)) {
      namespace c=scratchbird::core::catalog;
      const auto memory=c::DecodeCatalogMemoryConfiguration(borrowed.record->payload);
      if(!memory.ok()||borrowed.record->header.kind!=CatalogRecordKind::config_profile||
          !native_identities.insert(borrowed.record->header.object_uuid.value).second||
          !native_identities.insert(borrowed.record->header.row_uuid.value).second||
          !memory_configurations.emplace(memory.record->configuration_uuid,*memory.record).second)
        image.native_definition_error=c::CatalogValueError::invalid_value;
      continue;
    }
    const auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok()) {
      continue;
    }
    if (decoded.record.header.kind != CatalogRecordKind::policy) continue;
    if(scratchbird::core::catalog::IsCatalogBootstrapPolicyPayload(decoded.record.payload)) {
      namespace c=scratchbird::core::catalog;
      if (!native_identities.insert(decoded.record.header.object_uuid.value).second ||
          !native_identities.insert(decoded.record.header.row_uuid.value).second)
        image.native_definition_error=c::CatalogValueError::invalid_value;
      const auto provider=c::DecodeCatalogBootstrapSecurityProvider(decoded.record.payload);
      const auto profile=c::DecodeCatalogBootstrapPolicyProfile(decoded.record.payload);
      const auto pack=c::DecodeCatalogBootstrapPolicyPack(decoded.record.payload);
      if(provider.ok()) {
        ++native_providers;
        native_local_enabled+=provider.record->family==c::BootstrapProviderFamily::local_password&&provider.record->enabled_by_default;
        native_external_disabled+=provider.record->external_provider&&!provider.record->enabled_by_default;
      }else if(profile.ok()) {
        ++native_profiles;profile_areas.emplace(profile.record->area);
      }else if(pack.ok()) {
        ++native_packs;
      }else image.native_definition_error=c::CatalogValueError::invalid_value;
      continue;
    }
    const auto fields = ParseKeyValuePayload(decoded.record.payload);
    if (decoded.record.header.kind == CatalogRecordKind::policy) {
      const auto policy_class = fields.find("policy_class");
      if (policy_class == fields.end()) {
        continue;
      }
      if (policy_class->second == "security_provider") {
        image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
      } else if (policy_class->second == "policy_profile" || policy_class->second == "policy_pack") {
        image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
      } else if (fields.count("default_profile") != 0 &&
                 fields.count("tx1_seed_required") != 0 &&
                 fields.at("tx1_seed_required") == "1" &&
                 fields.count("policy_pack_uuid") != 0) {
        ++default_policy_records_from_catalog;
      }
    }
  }
  if(image.active&&(native_providers!=image.security_provider_records||
      native_local_enabled!=image.enabled_local_password_provider_records||
      native_external_disabled!=image.external_provider_disabled_records||native_profiles!=image.policy_profile_records))
    image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
  if(image.active&&native_packs!=1)
    image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
  if(!image.active&&(native_providers||native_profiles||native_packs||!memory_configurations.empty()))
    image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
  if(image.active) {
      std::array<u64,4> security_counts{}; // role, group, membership, grant
      for(const auto& row:rows) {
      if(row.kind!=CatalogPageRowKind::typed_catalog_record)continue;
      const auto decoded=DecodeCatalogTypedRecord(row);
      if(!decoded.ok())continue;
      namespace c=scratchbird::core::catalog;
      if(c::IsCatalogSecurityRecordKind(decoded.record.header.kind)) {
        const auto security=c::DecodeCatalogSecurityRecordView(decoded.record.header.kind,decoded.record.payload);
        if(!security.ok()) { image.native_definition_error=c::CatalogValueError::invalid_value;continue; }
        const auto pack_identity=security.record->Identity("policy_pack_uuid");
        if(!pack_identity.is_nil()) {
          if(pack_identity!=selected_pack_identity||
              !native_identities.insert(decoded.record.header.object_uuid.value).second||
              !native_identities.insert(decoded.record.header.row_uuid.value).second)
            image.native_definition_error=c::CatalogValueError::invalid_value;
          if(decoded.record.header.kind==CatalogRecordKind::role_account)++security_counts[0];
          else if(decoded.record.header.kind==CatalogRecordKind::group_account)++security_counts[1];
          else if(decoded.record.header.kind==CatalogRecordKind::grant_record) {
            const auto grant_class=security.record->Attribute("grant_class");
            if(grant_class=="group_membership")++security_counts[2];
            else if(grant_class=="privilege")++security_counts[3];
            else image.native_definition_error=c::CatalogValueError::invalid_value;
          }else image.native_definition_error=c::CatalogValueError::invalid_value;
        }
      }
      const auto provider=scratchbird::core::catalog::DecodeCatalogBootstrapSecurityProvider(decoded.record.payload);
      const auto profile=scratchbird::core::catalog::DecodeCatalogBootstrapPolicyProfile(decoded.record.payload);
      const auto pack=scratchbird::core::catalog::DecodeCatalogBootstrapPolicyPack(decoded.record.payload);
      if(pack.ok()&&decoded.record.payload!=selected_pack_payload)
        image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
      if(provider.ok()&&(provider.record->policy_pack_uuid!=selected_pack_identity||
          provider.record->origin_transaction_uuid.kind!=committed_origin.kind||
          provider.record->origin_transaction_uuid.value!=committed_origin.value||
          provider.record->policy_pack_generation!=image.policy_generation||provider.record->generation!=image.policy_generation||
          provider.record->origin_local_transaction_id!=kBootstrapCatalogTransactionId))
        image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
      if(profile.ok()&&(profile.record->policy_pack_uuid!=selected_pack_identity||
          profile.record->origin_transaction_uuid.kind!=committed_origin.kind||
          profile.record->origin_transaction_uuid.value!=committed_origin.value||
          profile.record->policy_pack_generation!=image.policy_generation||profile.record->generation!=image.policy_generation||
          profile.record->origin_local_transaction_id!=kBootstrapCatalogTransactionId))
        image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
      if(profile.ok()) {
        const auto& p=*profile.record;
        if(p.area==c::BootstrapPolicyArea::memory_resource_governance) {
          const auto found=p.resource_definition_uuid?memory_configurations.find(*p.resource_definition_uuid):memory_configurations.end();
          if(p.mode!=c::BootstrapPolicyMode::configured_policy_required||!p.resource_definition_generation||found==memory_configurations.end())
            image.native_definition_error=c::CatalogValueError::invalid_value;
          else {
            const auto& memory=found->second;
            if(!bound_memory_configurations.insert(memory.configuration_uuid).second||
                memory.generation!=*p.resource_definition_generation||memory.generation!=image.policy_generation||
                memory.policy_pack_uuid!=selected_pack_identity||memory.policy_pack_generation!=image.policy_generation||
                memory.profile_uuid!=p.profile_uuid||memory.imported_schema_version!=image.schema_version||
                memory.origin_transaction_uuid.kind!=committed_origin.kind||memory.origin_transaction_uuid.value!=committed_origin.value||
                memory.origin_local_transaction_id!=kBootstrapCatalogTransactionId)
              image.native_definition_error=c::CatalogValueError::invalid_value;
          }
        }else if(p.resource_definition_uuid) {
          // Each future resource family needs its own authoritative resolver;
          // a path or an unrelated memory configuration is not that resolver.
          image.native_definition_error=c::CatalogValueError::invalid_value;
        }
      }
      }
      if(security_counts!=std::array<u64,4>{image.role_records,image.group_records,image.group_membership_records,image.grant_records})
        image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
      if(bound_memory_configurations.size()!=memory_configurations.size())
        image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
  }
  if (!profile_areas.empty()) {
    image.policy_profile_areas.assign(profile_areas.begin(), profile_areas.end());
  }
  if (image.active && image.default_policy_records != default_policy_records_from_catalog)
    image.native_definition_error=scratchbird::core::catalog::CatalogValueError::invalid_value;
  return image;
}

DatabaseLifecycleResult ValidatePolicySeedCatalogImage(const PolicySeedPackCatalogImage& image,
                                                       const std::string& path) {
  if(image.native_definition_error!=scratchbird::core::catalog::CatalogValueError::none)
    return LifecycleError("SB-POLICY-PACK-CATALOG-INVALID",
        "storage.database_lifecycle.policy_pack_catalog_invalid",path,"native_policy_definition_or_cohort_invalid");
  if (!image.active) {
    DatabaseLifecycleResult result;
    result.status = DatabaseLifecycleOkStatus();
    return result;
  }
  // 3b: no text id, version or status text to check (see the reader); the
  // status constant was checked while the image was read.
  if (!IsEngineIdentityUuid(image.policy_pack_uuid) ||
      !IsSha256Hex(image.content_sha256) ||
      image.schema_version != 1 ||
      image.policy_generation != 1 ||
      !image.create_time_only ||
      image.post_create_filesystem_authority ||
      !image.local_password_only ||
      !image.materialized_inside_create_transaction ||
      !image.requires_mga_catalog_commit ||
      image.security_provider_records == 0 ||
      image.enabled_local_password_provider_records != 1 ||
      image.role_records < 5 ||
      image.group_records < 6 ||
      image.grant_records == 0 ||
      image.policy_profile_records == 0 ||
      image.default_policy_records != RequiredDefaultPolicyKeys().size() ||
      !PolicyProfileAreasExactlyCovered(image.policy_profile_areas)) {
    return LifecycleError("SB-POLICY-PACK-CATALOG-INVALID",
                          "storage.database_lifecycle.policy_pack_catalog_invalid",
                          path,
                          "native_policy_pack_declaration_invalid");
  }
  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseCatalogSummaryResult BuildTypedCatalogSummary(const std::vector<CatalogPageRow>& rows) {
  DatabaseCatalogSummaryResult result;
  result.status = DatabaseLifecycleOkStatus();
  std::map<std::string, u32> counts;
  for (const CatalogPageRow& row : rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) {
      continue;
    }
    const auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok()) {
      return DatabaseCatalogSummaryError(decoded.status, decoded.diagnostic);
    }
    ++result.typed_record_count;
    ++counts[CatalogRecordKindName(decoded.record.header.kind)];
  }
  for (const auto& entry : counts) {
    result.typed_record_kinds.push_back(entry.first + "=" + std::to_string(entry.second));
  }
  return result;
}

DatabaseLifecycleResult WriteCatalogPageBodies(FileDevice* device,
                                               const PageManagerContext& page_context,
                                               const std::vector<CatalogPageRow>& rows,
                                               u64 creation_unix_epoch_millis) {
  const auto page_set = BuildCatalogPageSet(rows,
                                            page_context.page_size,
                                            kCatalogPageNumber,
                                            kCatalogOverflowFirstPageNumber);
  if (!page_set.ok()) {
    return PropagateDiagnostic(page_set.status, page_set.diagnostic);
  }

  for (std::size_t first = 0; first < page_set.pages.size();) {
    const auto& page = page_set.pages[first];
    std::size_t count = 1;
    if (page.page_number != kCatalogPageNumber) {
      const MemoryTag tag{Subsystem::storage_page, "catalog_page_body_write",
          MemoryCategory::page_buffer, MemoryLifetime::page_buffer,
          "storage.page.manager", "page_buffer"};
      const auto available = DefaultMemoryManager().allocator()->AvailableCapacity(tag);
      // A headroom observation only bounds the proposal. The managed allocation
      // below still admits every byte atomically and may refuse a concurrent
      // change. Never retry an allocation failure or hide an injected refusal.
      const auto limit = available.ok()
          ? std::max<std::size_t>(1, std::min<std::size_t>(16,
                available.available_bytes / page_context.page_size)) : 1;
      while (count < limit && first + count < page_set.pages.size() &&
             page_set.pages[first + count].page_number == page.page_number + count &&
             page_set.pages[first + count].page_number != kCatalogPageNumber) ++count;
    }
    auto page_buffer = AllocateManagedPageBuffer(page_context,
                                                 PageType::catalog,
                                                 "catalog_page_body_write", count);
    if (!page_buffer.ok()) {
      return PropagateDiagnostic(page_buffer.status, page_buffer.diagnostic);
    }
    auto* buffer_bytes = static_cast<scratchbird::core::platform::byte*>(page_buffer.buffer.data());
    if (page.page_number != kCatalogPageNumber) {
      // This is a fresh create image or an unpublished sealed migration copy,
      // never a live catalog update. Assemble the already bounded body and its
      // native header in admitted memory. Coalesce only physically contiguous
      // overflow pages, at most sixteen. This does not assert atomic page I/O
      // or change Sync/MGA publication ordering, including partial-write errors.
      for (std::size_t i = 0; i < count; ++i) {
        const auto& current = page_set.pages[first + i];
        const auto page_header = BuildInitialPageHeader(page_context,
                                                        PageType::catalog,
                                                        current.page_number,
                                                        creation_unix_epoch_millis);
        if (!page_header.ok()) {
          return PropagateDiagnostic(page_header.status, page_header.diagnostic);
        }
        auto* image = buffer_bytes + i * page_context.page_size;
        std::memcpy(image, page_header.serialized.data(), page_header.serialized.size());
        std::memcpy(image + kPageHeaderSerializedBytes, current.body.data(), current.body.size());
      }
      const auto page_offset = CheckedPageOffset(page_context.page_size, page.page_number);
      if (!page_offset.ok()) return PropagateDiagnostic(page_offset.status, page_offset.diagnostic);
      const auto written = device->WriteAt(page_offset.offset, buffer_bytes, page_buffer.buffer.size());
      if (!written.ok()) return PropagateDiagnostic(written.status, written.diagnostic);
      first += count;
      continue;
    }

    std::memcpy(buffer_bytes + kPageHeaderSerializedBytes, page.body.data(), page.body.size());
    const auto body_offset = CheckedPageBodyOffset(page_context.page_size,
                                                   page.page_number,
                                                   kPageHeaderSerializedBytes);
    if (!body_offset.ok()) {
      return PropagateDiagnostic(body_offset.status, body_offset.diagnostic);
    }
    const auto write = device->WriteAt(body_offset.offset,
                                       buffer_bytes + kPageHeaderSerializedBytes,
                                       page.body.size());
    if (!write.ok()) {
      return PropagateDiagnostic(write.status, write.diagnostic);
    }
    ++first;
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

// SB-DATABASE-TXN-INVENTORY-INTEGRATION-ANCHOR
DatabaseLifecycleResult WriteTransactionInventoryPage(FileDevice* device,
                                                      u32 page_size,
                                                      LocalTransactionInventory& inventory) {
  const auto persisted = PersistLocalTransactionInventoryToOpenDevice(device, page_size, inventory);
  if (!persisted.ok()) {
    return PropagateDiagnostic(persisted.status, persisted.diagnostic);
  }

  inventory = persisted.inventory;

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

struct LifecycleTransactionEvidence {
  LocalTransactionInventory inventory;
  LocalTransactionHorizons horizons;
  u64 committed_local_transaction_id = 0;
};

DatabaseLifecycleResult PrepareInitialTransactionInventory(
    const PageManagerContext& page_context,
    u64 creation_unix_epoch_millis,
    LifecycleTransactionEvidence* evidence) {
  if (evidence == nullptr) {
    return LifecycleError("SB-DB-LIFECYCLE-TXN-ARGUMENT-INVALID",
                          "storage.database_lifecycle.transaction_argument_invalid");
  }

  const auto bootstrap_tx_uuid =
      GenerateEngineIdentityV7(UuidKind::transaction, creation_unix_epoch_millis + 10001);
  if (!bootstrap_tx_uuid.ok()) {
    return PropagateDiagnostic(bootstrap_tx_uuid.status, bootstrap_tx_uuid.diagnostic);
  }
  auto begun = BeginLocalTransaction(MakeEmptyLocalTransactionInventory(),
                                     bootstrap_tx_uuid.value,
                                     creation_unix_epoch_millis);
  if (!begun.ok()) { return PropagateDiagnostic(begun.status, begun.diagnostic); }
  if (begun.entry.identity.local_id.value != kBootstrapCatalogTransactionId) {
    return LifecycleError("SB-DB-LIFECYCLE-BOOTSTRAP-TX-ID-INVALID",
                          "storage.database_lifecycle.bootstrap_transaction_id_invalid",
                          page_context.database_uuid.valid()
                              ? scratchbird::core::uuid::UuidToString(page_context.database_uuid.value)
                              : std::string{},
                          std::to_string(begun.entry.identity.local_id.value));
  }
  auto committed = CommitLocalTransaction(std::move(begun.inventory),
                                          MakeLocalTransactionId(kBootstrapCatalogTransactionId),
                                          creation_unix_epoch_millis);
  if (!committed.ok()) { return PropagateDiagnostic(committed.status, committed.diagnostic); }
  const auto computed_horizons = ComputeLocalTransactionHorizons(committed.inventory);
  if (!computed_horizons.ok()) {
    return PropagateDiagnostic(computed_horizons.status, computed_horizons.diagnostic);
  }
  evidence->committed_local_transaction_id = kBootstrapCatalogTransactionId;
  evidence->horizons = computed_horizons.horizons;
  evidence->inventory = std::move(committed.inventory);

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

struct InitialTransactionInventoryPublishResult {
  DatabaseLifecycleResult lifecycle;
  bool database_sync_completed = false;

  bool ok() const {
    return lifecycle.ok();
  }
};

InitialTransactionInventoryPublishResult PublishInitialTransactionInventoryPage(
    FileDevice* device,
    const PageManagerContext& page_context,
    const LifecycleTransactionEvidence& evidence,
    const std::string& fault_injection_point) {
  auto failure = [](DatabaseLifecycleResult lifecycle,
                    bool database_sync_completed = false) {
    InitialTransactionInventoryPublishResult result;
    result.lifecycle = std::move(lifecycle);
    result.database_sync_completed = database_sync_completed;
    return result;
  };
  if (fault_injection_point == "inventory_publish_write") {
    return failure(LifecycleError(
        "SB-DB-LIFECYCLE-CREATE-FAULT-INVENTORY-WRITE",
        "storage.database_lifecycle.create_fault_inventory_write",
        device == nullptr ? std::string{} : device->path(),
        "injected_before_committed_inventory_publication"));
  }
  TransactionInventoryPageBody body;
  body.page_number = kTransactionInventoryPageNumber;
  // Initial publication authority is independent of bootstrap transaction count.
  body.inventory_generation = 1;
  body.inventory = evidence.inventory;
  body.horizons = evidence.horizons;
  const auto built = BuildTransactionInventoryPageBody(
      body,
      page_context.page_size);
  if (!built.ok()) {
    return failure(PropagateDiagnostic(built.status, built.diagnostic));
  }
  const auto body_offset = CheckedPageBodyOffset(
      page_context.page_size,
      kTransactionInventoryPageNumber,
      kPageHeaderSerializedBytes);
  if (!body_offset.ok()) {
    return failure(PropagateDiagnostic(body_offset.status,
                                       body_offset.diagnostic));
  }
  const auto written = device->WriteAt(body_offset.offset,
                                       built.serialized.data(),
                                       built.serialized.size());
  if (!written.ok()) {
    return failure(PropagateDiagnostic(written.status, written.diagnostic));
  }
  if (fault_injection_point == "inventory_publish_sync") {
    return failure(LifecycleError(
        "SB-DB-LIFECYCLE-CREATE-FAULT-INVENTORY-SYNC",
        "storage.database_lifecycle.create_fault_inventory_sync",
        device->path(),
        "injected_after_committed_inventory_write_before_sync"));
  }
  const auto sync = device->Sync();
  if (!sync.ok()) {
    return failure(PropagateDiagnostic(sync.status, sync.diagnostic));
  }
  if (fault_injection_point == "subordinate_publish_journal") {
    return failure(
        LifecycleError(
            "SB-DB-LIFECYCLE-CREATE-FAULT-SUBORDINATE-PUBLISH-JOURNAL",
            "storage.database_lifecycle.create_fault_subordinate_publish_journal",
            device->path(),
            "injected_after_committed_inventory_sync"),
        true);
  }
  InitialTransactionInventoryPublishResult result;
  result.lifecycle.status = DatabaseLifecycleOkStatus();
  result.database_sync_completed = true;
  return result;
}

DatabaseLifecycleResult ReadTransactionInventoryPage(FileDevice* device,
                                                     u32 page_size,
                                                     LocalTransactionInventory* inventory,
                                                     LocalTransactionHorizons* horizons) {
  const auto loaded = LoadLocalTransactionInventoryFromOpenDevice(device, page_size);
  if (!loaded.ok()) { return PropagateDiagnostic(loaded.status, loaded.diagnostic); }
  *inventory = loaded.inventory;
  *horizons = loaded.horizons;

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult ReadTransactionInventoryPageWithoutJournal(
    FileDevice* device,
    u32 page_size,
    LocalTransactionInventory* inventory,
    LocalTransactionHorizons* horizons,
    const scratchbird::core::platform::Uuid& expected_database,
    const scratchbird::core::platform::Uuid& expected_filespace) {
  if (device == nullptr || inventory == nullptr || horizons == nullptr ||
      page_size <= kPageHeaderSerializedBytes || expected_database.is_nil() ||
      expected_filespace.is_nil()) {
    return LifecycleError(
        "SB-DB-LIFECYCLE-TXN-ARGUMENT-INVALID",
        "storage.database_lifecycle.transaction_argument_invalid");
  }
  const auto size = device->Size();
  if (!size.ok()) return PropagateDiagnostic(size.status, size.diagnostic);
  if (size.size_bytes % page_size != 0)
    return LifecycleError("SB-DB-BOOTSTRAP-SECURITY-INVENTORY-CHAIN-INVALID",
        "storage.database_lifecycle.bootstrap_inventory_chain_invalid", device->path());
  const u64 page_count = size.size_bytes / page_size;
  // Reuse bounded body storage for the retained source's complete chain.
  std::vector<scratchbird::core::platform::byte> serialized_body(
      page_size - kPageHeaderSerializedBytes, 0);
  LocalTransactionInventory loaded;
  std::set<u64> visited;
  u64 page_number = kTransactionInventoryPageNumber;
  u64 previous_page_number = 0;
  u64 inventory_generation = 0;
  while (page_number != 0) {
    if (page_number >= page_count || visited.size() >= 4096 ||
        !visited.insert(page_number).second) {
      return LifecycleError(
          "SB-DB-BOOTSTRAP-SECURITY-INVENTORY-CHAIN-INVALID",
          "storage.database_lifecycle.bootstrap_inventory_chain_invalid",
          device->path(),
          std::to_string(page_number));
    }
    const auto page_header = ReadDevicePageHeader(
        device,
        page_size,
        page_number,
        LifecycleDiskPolicy(page_size, true, true));
    if (!page_header.ok()) {
      return PropagateDiagnostic(page_header.status, page_header.diagnostic);
    }
    const auto parsed_header = ParsePageHeader(page_header.serialized);
    if (!parsed_header.ok())
      return PropagateDiagnostic(parsed_header.status, parsed_header.diagnostic);
    if (parsed_header.header.database_uuid != expected_database ||
        parsed_header.header.filespace_uuid != expected_filespace ||
        parsed_header.header.page_number != page_number ||
        parsed_header.header.page_size != page_size)
      return LifecycleError("SB-DB-LIFECYCLE-INVENTORY-PAGE-IDENTITY-MISMATCH",
          "storage.database_lifecycle.inventory_page_identity_mismatch",
          device->path(), std::to_string(page_number));
    if (page_header.classification.page_type != PageType::transaction_inventory) {
      return LifecycleError(
          "SB-DB-BOOTSTRAP-SECURITY-INVENTORY-PAGE-TYPE-INVALID",
          "storage.database_lifecycle.bootstrap_inventory_page_type_invalid",
          device->path(),
          std::to_string(page_number));
    }
    const auto body_offset = CheckedPageBodyOffset(
        page_size, page_number, kPageHeaderSerializedBytes);
    if (!body_offset.ok()) {
      return PropagateDiagnostic(body_offset.status, body_offset.diagnostic);
    }
    const auto read = device->ReadAt(body_offset.offset,
                                     serialized_body.data(),
                                     serialized_body.size());
    if (!read.ok()) {
      return PropagateDiagnostic(read.status, read.diagnostic);
    }
    const auto parsed =
        ParseTransactionInventoryPageBody(serialized_body, page_number);
    if (!parsed.ok()) {
      return PropagateDiagnostic(parsed.status, parsed.diagnostic);
    }
    if (parsed.body.previous_page_number != previous_page_number ||
        (inventory_generation != 0 &&
         parsed.body.inventory_generation != inventory_generation)) {
      return LifecycleError(
          "SB-DB-BOOTSTRAP-SECURITY-INVENTORY-CHAIN-INVALID",
          "storage.database_lifecycle.bootstrap_inventory_chain_invalid",
          device->path(),
          std::to_string(page_number));
    }
    if (inventory_generation == 0) {
      inventory_generation = parsed.body.inventory_generation;
      loaded.next_local_transaction_id =
          parsed.body.inventory.next_local_transaction_id;
      loaded.next_commit_sequence = parsed.body.inventory.next_commit_sequence;
    } else if (loaded.next_local_transaction_id !=
               parsed.body.inventory.next_local_transaction_id ||
               loaded.next_commit_sequence != parsed.body.inventory.next_commit_sequence) {
      return LifecycleError(
          "SB-DB-BOOTSTRAP-SECURITY-INVENTORY-NEXT-ID-MISMATCH",
          "storage.database_lifecycle.bootstrap_inventory_next_id_mismatch",
          device->path(),
          std::to_string(page_number));
    }
    loaded.entries.insert(loaded.entries.end(),
                          parsed.body.inventory.entries.begin(),
                          parsed.body.inventory.entries.end());
    previous_page_number = page_number;
    page_number = parsed.body.next_page_number;
  }
  const auto computed = ComputeLocalTransactionHorizons(loaded);
  if (!computed.ok()) {
    return PropagateDiagnostic(computed.status, computed.diagnostic);
  }
  *inventory = std::move(loaded);
  *horizons = computed.horizons;
  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult CommitLifecycleTransaction(FileDevice* device,
                                                   u32 page_size,
                                                   LocalTransactionInventory* inventory,
                                                   LocalTransactionHorizons* horizons,
                                                   u64 now_millis,
                                                   u64 expected_local_transaction_id,
                                                   const std::string& path,
                                                   const std::string& invalid_id_code,
                                                   const std::string& invalid_id_key,
                                                   u64* committed_local_transaction_id) {
  if (inventory == nullptr || horizons == nullptr || committed_local_transaction_id == nullptr) {
    return LifecycleError("SB-DB-LIFECYCLE-TXN-ARGUMENT-INVALID",
                          "storage.database_lifecycle.transaction_argument_invalid",
                          path);
  }

  const auto tx_uuid = GenerateEngineIdentityV7(UuidKind::transaction, now_millis);
  if (!tx_uuid.ok()) {
    return PropagateDiagnostic(tx_uuid.status, tx_uuid.diagnostic);
  }
  auto begun = BeginLocalTransaction(*inventory, tx_uuid.value, now_millis);
  if (!begun.ok()) {
    return PropagateDiagnostic(begun.status, begun.diagnostic);
  }
  const u64 local_transaction_id = begun.entry.identity.local_id.value;
  if (expected_local_transaction_id != 0 && local_transaction_id != expected_local_transaction_id) {
    return LifecycleError(invalid_id_code,
                          invalid_id_key,
                          path,
                          std::to_string(local_transaction_id));
  }
  auto committed = CommitLocalTransaction(std::move(begun.inventory),
                                          MakeLocalTransactionId(local_transaction_id),
                                          now_millis);
  if (!committed.ok()) {
    return PropagateDiagnostic(committed.status, committed.diagnostic);
  }
  const auto written = PersistLocalTransactionInventoryToOpenDevice(device, page_size, committed.inventory);
  if (!written.ok()) {
    return PropagateDiagnostic(written.status, written.diagnostic);
  }
  *inventory = written.inventory;
  const auto computed_horizons = ComputeLocalTransactionHorizons(*inventory);
  if (!computed_horizons.ok()) {
    return PropagateDiagnostic(computed_horizons.status, computed_horizons.diagnostic);
  }
  *horizons = computed_horizons.horizons;
  *committed_local_transaction_id = local_transaction_id;

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult ValidateCommittedLifecycleTransaction(const LocalTransactionInventory& inventory,
                                                              u64 local_transaction_id,
                                                              const std::string& path,
                                                              const std::string& missing_code,
                                                              const std::string& invalid_state_code) {
  const auto lookup = LookupLocalTransaction(inventory, MakeLocalTransactionId(local_transaction_id));
  if (!lookup.ok()) {
    return LifecycleError(missing_code,
                          "storage.database_lifecycle.lifecycle_transaction_missing",
                          path,
                          std::to_string(local_transaction_id));
  }
  if (lookup.entry.state != TransactionState::committed || !lookup.entry.evidence_record_written) {
    return LifecycleError(invalid_state_code,
                          "storage.database_lifecycle.lifecycle_transaction_invalid_state",
                          path,
                          std::to_string(local_transaction_id));
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult ValidateBootstrapLifecycleEvidence(const StartupStateRecord& startup_state,
                                                           const LocalTransactionInventory& inventory,
                                                           const std::string& path) {
  if (startup_state.bootstrap_local_transaction_id != kBootstrapCatalogTransactionId) {
    return LifecycleError("SB-DB-LIFECYCLE-BOOTSTRAP-EVIDENCE-MISSING",
                          "storage.database_lifecycle.bootstrap_evidence_missing",
                          path,
                          std::to_string(startup_state.bootstrap_local_transaction_id));
  }
  if (!StartupLifecycleEvidencePresent(startup_state,
                                       StartupLifecycleEvidenceFlag::bootstrap_tx1_committed)) {
    return LifecycleError("SB-DB-LIFECYCLE-BOOTSTRAP-EVIDENCE-MISSING",
                          "storage.database_lifecycle.bootstrap_evidence_missing",
                          path,
                          "bootstrap_tx1_committed");
  }
  return ValidateCommittedLifecycleTransaction(inventory,
                                               kBootstrapCatalogTransactionId,
                                               path,
                                               "SB-DB-LIFECYCLE-BOOTSTRAP-TXN-MISSING",
                                               "SB-DB-LIFECYCLE-BOOTSTRAP-TXN-INVALID-STATE");
}

DatabaseLifecycleResult ValidateAgentRuntimeAuthority(const std::string& path, AgentLifecycleMode mode) {
  const auto registry = ValidateCanonicalAgentRegistry();
  if (!registry.ok) {
    return LifecycleError("SB-DB-LIFECYCLE-AGENT-REGISTRY-INVALID",
                          "storage.database_lifecycle.agent_registry_invalid",
                          path,
                          registry.diagnostic_code + ":" + registry.detail);
  }
  if (!AgentPersistenceUsesScratchBirdStorageAuthority()) {
    return LifecycleError("SB-DB-LIFECYCLE-AGENT-STORAGE-AUTHORITY-INVALID",
                          "storage.database_lifecycle.agent_storage_authority_invalid",
                          path);
  }
  AgentRuntimeContext context;
  context.security_context_present = true;
  context.cluster_authority_available = false;
  context.private_features_available = true;
  context.standalone_edition = true;
  context.shutdown_requested = mode == AgentLifecycleMode::shutdown ||
                               mode == AgentLifecycleMode::database_close;
  context.read_only_mode = mode == AgentLifecycleMode::read_only ||
                           mode == AgentLifecycleMode::shutdown ||
                           mode == AgentLifecycleMode::database_close;
  context.trace_tags.push_back(std::string("database_lifecycle:") + AgentLifecycleModeName(mode));

  for (const auto& descriptor : CanonicalAgentRegistry()) {
    const AgentFeatureAvailability availability = EvaluateAgentFeatureAvailability(descriptor, context);
    if (availability == AgentFeatureAvailability::unavailable_cluster_authority ||
        availability == AgentFeatureAvailability::unavailable_edition) {
      continue;
    }
    if (availability != AgentFeatureAvailability::available) {
      return LifecycleError("SB-DB-LIFECYCLE-AGENT-FEATURE-UNAVAILABLE",
                            "storage.database_lifecycle.agent_feature_unavailable",
                            path,
                            descriptor.type_id + ":" + AgentFeatureAvailabilityName(availability));
    }
    auto policy = BaselinePolicyForAgent(descriptor);
    policy.activation = EffectiveActivationForLifecycle(policy.activation, mode);
    const auto policy_status = ValidateAgentPolicy(policy, descriptor);
    if (!policy_status.ok) {
      return LifecycleError("SB-DB-LIFECYCLE-AGENT-POLICY-INVALID",
                            "storage.database_lifecycle.agent_policy_invalid",
                            path,
                            policy_status.diagnostic_code + ":" + policy_status.detail);
    }
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseEngineAgentInput MakeDatabaseEngineAgentInput(TypedUuid database_uuid,
                                                      DatabaseLifecyclePhase phase,
                                                      const StartupStateRecord& startup_state,
                                                      AgentLifecycleMode mode) {
  DatabaseEngineAgentInput input;
  input.database_uuid.assign(reinterpret_cast<const char*>(database_uuid.value.bytes.data()), database_uuid.value.bytes.size());
  input.engine_instance_uuid =
      DeterministicAgentRuntimeObjectUuidFromKey("database_engine_agent|" + input.database_uuid);
  input.database_lifecycle_state = DatabaseLifecyclePhaseName(phase);
  input.lifecycle_mode = mode;
  input.policy_generation = startup_state.lifecycle_generation == 0 ? 1 : startup_state.lifecycle_generation;
  input.catalog_generation = startup_state.lifecycle_generation == 0 ? 1 : startup_state.lifecycle_generation;
  input.security_generation = startup_state.lifecycle_generation == 0 ? 1 : startup_state.lifecycle_generation;
  input.filespace_generation = startup_state.restart_generation == 0 ? 1 : startup_state.restart_generation;
  input.agent_set_generation = startup_state.runtime_activation_generation == 0
      ? startup_state.lifecycle_generation
      : startup_state.runtime_activation_generation;
  if (input.agent_set_generation == 0) {
    input.agent_set_generation = 1;
  }
  input.health_generation = input.agent_set_generation;
  input.tx1_bootstrap_visible =
      StartupLifecycleEvidencePresent(startup_state,
                                      StartupLifecycleEvidenceFlag::bootstrap_tx1_committed);
  input.tx2_activation_committed =
      startup_state.first_open_activation_local_transaction_id != 0 &&
      StartupLifecycleEvidencePresent(startup_state,
                                      StartupLifecycleEvidenceFlag::first_open_tx2_committed);
  input.startup_admitted = startup_state.runtime_activation_complete &&
                           startup_state.agent_runtime_started &&
                           input.tx2_activation_committed;
  input.shutdown_requested = mode == AgentLifecycleMode::shutdown ||
                             mode == AgentLifecycleMode::database_close;
  input.graceful_shutdown = true;
  input.cluster_authority_available = false;
  input.health_publication_allowed = true;
  input.health_publication_persisted = true;
  input.allow_degraded_service = true;
  return input;
}

DatabaseEngineAgentHealthPublication MakeDatabaseEngineAgentNotStartedHealth(
    TypedUuid database_uuid,
    DatabaseLifecyclePhase phase,
    const StartupStateRecord& startup_state) {
  const auto input = MakeDatabaseEngineAgentInput(database_uuid,
                                                 phase,
                                                 startup_state,
                                                 AgentLifecycleMode::database_open);
  DatabaseEngineAgentHealthPublication health;
  health.database_uuid = input.database_uuid;
  health.engine_instance_uuid = input.engine_instance_uuid;
  health.database_lifecycle_state = input.database_lifecycle_state;
  health.agent_state = DatabaseEngineAgentLifecycleState::not_started;
  health.health_generation = input.health_generation;
  health.policy_generation = input.policy_generation;
  health.catalog_generation = input.catalog_generation;
  health.security_generation = input.security_generation;
  health.filespace_generation = input.filespace_generation;
  health.agent_set_generation = input.agent_set_generation;
  health.ordinary_admission_allowed = false;
  health.cluster_paths_failed_closed = true;
  health.health_publication_redacted = true;
  health.redacted_diagnostics.push_back("ENGINE.AGENT_LIFECYCLE_NOT_STARTED");
  return health;
}

DatabaseEngineAgentHealthPublication BuildDatabaseEngineAgentHealth(TypedUuid database_uuid,
                                                                    DatabaseLifecyclePhase phase,
                                                                    const StartupStateRecord& startup_state) {
  if (!startup_state.agent_runtime_started ||
      !StartupLifecycleEvidencePresent(startup_state,
                                       StartupLifecycleEvidenceFlag::first_open_tx2_committed)) {
    return MakeDatabaseEngineAgentNotStartedHealth(database_uuid, phase, startup_state);
  }
  const auto input = MakeDatabaseEngineAgentInput(database_uuid,
                                                 phase,
                                                 startup_state,
                                                 AgentLifecycleMode::database_open);
  const auto started = StartDatabaseEngineLifecycleAgent(input);
  if (started.ok()) {
    return started.health;
  }
  auto failed = MakeDatabaseEngineAgentNotStartedHealth(database_uuid, phase, startup_state);
  failed.agent_state = DatabaseEngineAgentLifecycleState::failed;
  failed.redacted_diagnostics.push_back(started.status.diagnostic_code);
  return failed;
}

void RecordDatabaseEngineAgentShutdownEvidence(StartupStateRecord* startup_state,
                                               TypedUuid database_uuid) {
  if (startup_state == nullptr) {
    return;
  }
  const auto current = BuildDatabaseEngineAgentHealth(database_uuid,
                                                     DatabaseLifecyclePhase::closed,
                                                     *startup_state);
  auto input = MakeDatabaseEngineAgentInput(database_uuid,
                                           DatabaseLifecyclePhase::closed,
                                           *startup_state,
                                           AgentLifecycleMode::shutdown);
  input.shutdown_requested = true;
  input.graceful_shutdown = true;
  input.health_generation = current.health_generation + 1;
  const auto stopped = StopDatabaseEngineLifecycleAgent(input, current);
  startup_state->completed_phases.push_back(stopped.ok()
      ? "close.database_engine_agent_stopped"
      : "close.database_engine_agent_stop_failed_closed");
  startup_state->agent_runtime_started = false;
}

// SEARCH_KEY: SB_DATABASE_RUNTIME_ACTIVATION_EVIDENCE
void RecordRuntimeActivationEvidence(StartupStateRecord* startup_state,
                                     bool suppress_background_agents) {
  if (startup_state == nullptr) {
    return;
  }
  startup_state->runtime_activation_complete = true;
  startup_state->cache_runtime_started = true;
  startup_state->agent_runtime_started = !suppress_background_agents;
  startup_state->ipc_runtime_started = !suppress_background_agents;
  startup_state->server_runtime_started = !suppress_background_agents;
  if (startup_state->runtime_activation_generation == 0) {
    startup_state->runtime_activation_generation = startup_state->lifecycle_generation;
  }
  startup_state->completed_phases.push_back("open.cache_runtime_started");
  if (suppress_background_agents) {
    startup_state->completed_phases.push_back("open.embedded_background_agents_suppressed");
    startup_state->completed_phases.push_back("open.embedded_ipc_runtime_suppressed");
    startup_state->completed_phases.push_back("open.embedded_server_runtime_suppressed");
  } else {
    startup_state->completed_phases.push_back("open.runtime_agents_started");
    startup_state->completed_phases.push_back("open.ipc_runtime_started");
    startup_state->completed_phases.push_back("open.server_runtime_started");
  }
}

PageCacheLifecycleInput MakePageCacheLifecycleInput(TypedUuid database_uuid,
                                                    const StartupStateRecord& startup_state,
                                                    DatabaseLifecyclePhase phase,
                                                    bool shutdown_requested = false) {
  PageCacheLifecycleInput input;
  input.database_uuid = database_uuid;
  input.filespace_uuid = startup_state.first_filespace_uuid;
  input.database_lifecycle_state = DatabaseLifecyclePhaseName(phase);
  input.policy_generation = startup_state.lifecycle_generation == 0 ? 1 : startup_state.lifecycle_generation;
  input.checkpoint_generation = startup_state.checkpoint_generation == 0 ? 1 : startup_state.checkpoint_generation;
  input.dirty_epoch = startup_state.startup_counter;
  input.tx2_activation_committed =
      startup_state.first_open_activation_local_transaction_id != 0 &&
      StartupLifecycleEvidencePresent(startup_state,
                                      StartupLifecycleEvidenceFlag::first_open_tx2_committed);
  input.cache_runtime_started = startup_state.cache_runtime_started;
  const bool embedded_direct_cache_owner =
      startup_state.runtime_activation_complete &&
      startup_state.cache_runtime_started &&
      !startup_state.agent_runtime_started &&
      !startup_state.ipc_runtime_started &&
      !startup_state.server_runtime_started;
  input.engine_agent_active = startup_state.agent_runtime_started || embedded_direct_cache_owner;
  input.writeback_allowed = true;
  input.checkpoint_allowed = true;
  input.clean_close_requested = shutdown_requested;
  input.shutdown_requested = shutdown_requested;
  input.force = shutdown_requested;
  input.standalone_mode = true;
  input.cluster_authority_available = false;
  return input;
}

DatabaseLifecycleResult BuildCorePageCacheEntries(FileDevice* device,
                                                  u32 page_size,
                                                  const DiskDevicePolicy& policy,
                                                  TypedUuid database_uuid,
                                                  TypedUuid filespace_uuid,
                                                  std::vector<PageCacheEntry>* entries,
                                                  const std::string& path) {
  if (device == nullptr || entries == nullptr) {
    return LifecycleError("SB-DB-LIFECYCLE-CACHE-INPUT-INVALID",
                          "storage.database_lifecycle.cache_input_invalid",
                          path);
  }
  const std::array<std::pair<PageType, u64>, 5> preload_pages = {{
      {PageType::system_state, kSystemStatePageNumber},
      {PageType::catalog, kCatalogPageNumber},
      {PageType::allocation_map, kAllocationMapPageNumber},
      {PageType::transaction_inventory, kTransactionInventoryPageNumber},
      {PageType::security_root, kBootstrapReservedPageNumber},
  }};

  entries->clear();
  for (const auto& [expected_type, page_number] : preload_pages) {
    const auto page = ReadDevicePageHeader(device, page_size, page_number, policy);
    if (!page.ok()) {
      return PropagateDiagnostic(page.status, page.diagnostic);
    }
    const auto parsed = ParsePageHeader(page.serialized);
    if (!parsed.ok()) {
      return PropagateDiagnostic(parsed.status, parsed.diagnostic);
    }
    if (parsed.header.page_type != expected_type ||
        !(parsed.header.database_uuid == database_uuid.value) ||
        !(parsed.header.filespace_uuid == filespace_uuid.value)) {
      return LifecycleError("SB-DB-LIFECYCLE-CACHE-PAGE-IDENTITY-MISMATCH",
                            "storage.database_lifecycle.cache_page_identity_mismatch",
                            path);
    }
    PageCacheEntry entry;
    entry.database_uuid = database_uuid;
    entry.filespace_uuid = filespace_uuid;
    entry.page_uuid.kind = UuidKind::page;
    entry.page_uuid.value = parsed.header.page_uuid;
    entry.page_type = parsed.header.page_type;
    entry.page_number = parsed.header.page_number;
    entry.page_generation = parsed.header.page_generation;
    entry.page_size = parsed.header.page_size;
    entries->push_back(entry);
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult RecordPageCachePreloadEvidence(FileDevice* device,
                                                       u32 page_size,
                                                       StartupStateRecord* startup_state,
                                                       TypedUuid database_uuid,
                                                       const std::string& path) {
  if (startup_state == nullptr) {
    return LifecycleError("SB-DB-LIFECYCLE-CACHE-INPUT-INVALID",
                          "storage.database_lifecycle.cache_input_invalid",
                          path);
  }
  std::vector<PageCacheEntry> entries;
  const auto build_entries = BuildCorePageCacheEntries(device,
                                                       page_size,
                                                       LifecycleDiskPolicy(page_size, false, true),
                                                       database_uuid,
                                                       startup_state->first_filespace_uuid,
                                                       &entries,
                                                       path);
  if (!build_entries.ok()) {
    return build_entries;
  }

  PageCacheLedger ledger;
  PageCachePolicy policy = MakeAdaptivePageCachePolicyFromMemoryPolicy(
      DefaultMemoryManager().policy(),
      page_size,
      std::max<u64>(16, entries.size()));
  const auto input = MakePageCacheLifecycleInput(database_uuid,
                                                *startup_state,
                                                DatabaseLifecyclePhase::opened);
  const auto preload = StartPageCacheLifecycle(&ledger, policy, input, entries);
  if (!preload.ok()) {
    return LifecycleError("SB-DB-LIFECYCLE-CACHE-PRELOAD-FAILED",
                          "storage.database_lifecycle.cache_preload_failed",
                          path,
                          preload.diagnostic.diagnostic_code);
  }
  startup_state->durable_evidence_flags |= StartupLifecycleEvidenceFlag::cache_preload_completed;
  startup_state->completed_phases.push_back("open.page_cache_preload_complete");
  startup_state->completed_phases.push_back("open.cache_checkpoint_evidence_not_finality");

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult RecordPageCacheShutdownFlushEvidence(FileDevice* device,
                                                             u32 page_size,
                                                             StartupStateRecord* startup_state,
                                                             TypedUuid database_uuid,
                                                             const std::string& path) {
  if (startup_state == nullptr) {
    return LifecycleError("SB-DB-LIFECYCLE-CACHE-INPUT-INVALID",
                          "storage.database_lifecycle.cache_input_invalid",
                          path);
  }
  std::vector<PageCacheEntry> entries;
  const auto build_entries = BuildCorePageCacheEntries(device,
                                                       page_size,
                                                       LifecycleDiskPolicy(page_size, false, true),
                                                       database_uuid,
                                                       startup_state->first_filespace_uuid,
                                                       &entries,
                                                       path);
  if (!build_entries.ok()) {
    return build_entries;
  }

  PageCacheLedger ledger;
  PageCachePolicy policy = MakeAdaptivePageCachePolicyFromMemoryPolicy(
      DefaultMemoryManager().policy(),
      page_size,
      std::max<u64>(16, entries.size()));
  auto input = MakePageCacheLifecycleInput(database_uuid,
                                          *startup_state,
                                          DatabaseLifecyclePhase::closed);
  auto preload_input = input;
  preload_input.shutdown_requested = false;
  preload_input.clean_close_requested = false;
  const auto preload = StartPageCacheLifecycle(&ledger, policy, preload_input, entries);
  if (!preload.ok()) {
    return LifecycleError("SB-DB-LIFECYCLE-CACHE-PRELOAD-FAILED",
                          "storage.database_lifecycle.cache_preload_failed",
                          path,
                          preload.diagnostic.diagnostic_code);
  }
  for (const auto& entry : entries) {
    const auto marked = MarkPageCacheEntryDirty(&ledger, entry.page_uuid, true);
    if (!marked.ok()) {
      return LifecycleError("SB-DB-LIFECYCLE-CACHE-DIRTY-TRACKING-FAILED",
                            "storage.database_lifecycle.cache_dirty_tracking_failed",
                            path,
                            marked.diagnostic.diagnostic_code);
    }
  }
  input.checkpoint_generation = input.checkpoint_generation + 1;
  input.dirty_epoch = ledger.dirty_epoch;
  input.shutdown_requested = true;
  input.clean_close_requested = true;
  const auto shutdown_flush = ShutdownFlushPageCacheLifecycle(&ledger, input);
  if (!shutdown_flush.ok()) {
    return LifecycleError("SB-DB-LIFECYCLE-CACHE-SHUTDOWN-FLUSH-FAILED",
                          "storage.database_lifecycle.cache_shutdown_flush_failed",
                          path,
                          shutdown_flush.diagnostic.diagnostic_code);
  }
  startup_state->checkpoint_generation = input.checkpoint_generation;
  startup_state->durable_evidence_flags |= StartupLifecycleEvidenceFlag::cache_preload_completed |
                                           StartupLifecycleEvidenceFlag::cache_checkpoint_completed |
                                           StartupLifecycleEvidenceFlag::cache_shutdown_flush_completed;
  startup_state->completed_phases.push_back("close.page_cache_dirty_tracking_complete");
  startup_state->completed_phases.push_back("close.page_cache_writeback_complete");
  startup_state->completed_phases.push_back("close.cache_checkpoint_clean_close_evidence_recorded");
  startup_state->completed_phases.push_back("close.cache_shutdown_flush_complete");
  startup_state->completed_phases.push_back("close.cache_checkpoint_not_transaction_finality");
  const auto manifest = EmitDirtyManifestForCheckpoint(path, *startup_state, entries);
  if (!manifest.ok()) {
    return manifest;
  }
  startup_state->completed_phases.push_back("close.dirty_manifest_emitted");

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

PageCacheCheckpointPublication BuildPageCachePublication(TypedUuid database_uuid,
                                                         DatabaseLifecyclePhase phase,
                                                         const StartupStateRecord& startup_state) {
  PageCacheCheckpointPublication publication;
  publication.database_uuid = database_uuid.value;
  publication.filespace_uuid = startup_state.first_filespace_uuid.value;
  publication.database_lifecycle_state = DatabaseLifecyclePhaseName(phase);
  publication.policy_generation = startup_state.lifecycle_generation == 0 ? 1 : startup_state.lifecycle_generation;
  publication.checkpoint_generation = startup_state.checkpoint_generation == 0
      ? 1
      : startup_state.checkpoint_generation;
  publication.dirty_epoch = startup_state.startup_counter;
  publication.cluster_paths_failed_closed = true;
  publication.lifecycle_state = startup_state.cache_runtime_started
      ? PageCacheLifecycleState::active
      : PageCacheLifecycleState::not_started;
  publication.preload_complete =
      StartupLifecycleEvidencePresent(startup_state,
                                      StartupLifecycleEvidenceFlag::cache_preload_completed);
  publication.checkpoint_complete =
      StartupLifecycleEvidencePresent(startup_state,
                                      StartupLifecycleEvidenceFlag::cache_checkpoint_completed);
  publication.clean_close_evidence =
      StartupLifecycleEvidencePresent(startup_state,
                                      StartupLifecycleEvidenceFlag::cache_shutdown_flush_completed);
  publication.shutdown_flush_complete = publication.clean_close_evidence;
  publication.writeback_complete = publication.checkpoint_complete;
  publication.ordinary_admission_allowed = startup_state.cache_runtime_started &&
                                           !startup_state.write_admission_fenced;
  if (publication.shutdown_flush_complete) {
    publication.lifecycle_state = PageCacheLifecycleState::stopped;
    publication.checkpoint_mode = PageCacheCheckpointMode::shutdown_flush;
    publication.ordinary_admission_allowed = false;
    publication.diagnostics.push_back("CACHE.CHECKPOINT_SHUTDOWN_FLUSH_COMPLETE");
  } else if (publication.preload_complete) {
    publication.checkpoint_mode = PageCacheCheckpointMode::try_checkpoint;
    publication.diagnostics.push_back("CACHE.CHECKPOINT_PRELOAD_COMPLETE");
  } else {
    publication.diagnostics.push_back("CACHE.CHECKPOINT_NOT_STARTED");
  }
  return publication;
}

DatabaseLifecycleResult EnsureFirstOpenActivationTransaction(FileDevice* device,
                                                             u32 page_size,
                                                             StartupStateRecord* startup_state,
                                                             LocalTransactionInventory* inventory,
                                                             LocalTransactionHorizons* horizons,
                                                             const std::string& path,
                                                             bool suppress_background_agents) {
  if (startup_state == nullptr || inventory == nullptr || horizons == nullptr) {
    return LifecycleError("SB-DB-LIFECYCLE-ACTIVATION-ARGUMENT-INVALID",
                          "storage.database_lifecycle.activation_argument_invalid",
                          path);
  }

  const auto agent_runtime = ValidateAgentRuntimeAuthority(path, AgentLifecycleMode::database_open);
  if (!agent_runtime.ok()) {
    return agent_runtime;
  }

  if (startup_state->first_open_activation_local_transaction_id != 0) {
    if (!StartupLifecycleEvidencePresent(*startup_state,
                                         StartupLifecycleEvidenceFlag::first_open_tx2_committed)) {
      return LifecycleError("SB-DB-LIFECYCLE-ACTIVATION-EVIDENCE-MISSING",
                            "storage.database_lifecycle.activation_evidence_missing",
                            path,
                            "first_open_tx2_committed");
    }
    const auto validation = ValidateCommittedLifecycleTransaction(
        *inventory,
        startup_state->first_open_activation_local_transaction_id,
        path,
        "SB-DB-LIFECYCLE-ACTIVATION-TXN-MISSING",
        "SB-DB-LIFECYCLE-ACTIVATION-TXN-INVALID-STATE");
    if (validation.ok()) {
      RecordRuntimeActivationEvidence(startup_state, suppress_background_agents);
    }
    return validation;
  }

  const auto existing_tx2 = LookupLocalTransaction(
      *inventory,
      MakeLocalTransactionId(kFirstOpenActivationLocalTransactionId));
  if (existing_tx2.ok()) {
    if (existing_tx2.entry.state != TransactionState::committed ||
        !existing_tx2.entry.evidence_record_written) {
      return LifecycleError("SB-DB-LIFECYCLE-ACTIVATION-TXN-INVALID-STATE",
                            "storage.database_lifecycle.activation_transaction_invalid_state",
                            path,
                            std::to_string(kFirstOpenActivationLocalTransactionId));
    }
    startup_state->first_open_activation_local_transaction_id =
        kFirstOpenActivationLocalTransactionId;
    *startup_state = RecordStartupLifecycleEvidence(
        std::move(*startup_state),
        StartupLifecycleDurablePhase::open_tx2_committed,
        kFirstOpenActivationLocalTransactionId,
        existing_tx2.entry.final_unix_epoch_millis,
        StartupLifecycleEvidenceFlag::first_open_tx2_committed);
    startup_state->completed_phases.push_back("open.first_connection_activation_transaction_recovered");
    startup_state->completed_phases.push_back("open.agent_registry_validated");
    startup_state->completed_phases.push_back("open.agent_lifecycle_mode_validated");
    startup_state->completed_phases.push_back("open.runtime_activation_policy_loaded");
    RecordRuntimeActivationEvidence(startup_state, suppress_background_agents);
    return DatabaseLifecycleResult{DatabaseLifecycleOkStatus(), {}, {}};
  }

  if (inventory->next_local_transaction_id != kFirstOpenActivationLocalTransactionId) {
    return LifecycleError("SB-DB-LIFECYCLE-ACTIVATION-TX-ID-INVALID",
                          "storage.database_lifecycle.activation_transaction_id_invalid",
                          path,
                          std::to_string(inventory->next_local_transaction_id));
  }

  u64 committed_local_transaction_id = 0;
  const u64 activation_unix_epoch_millis = CurrentUnixEpochMillis();
  const auto committed = CommitLifecycleTransaction(
      device,
      page_size,
      inventory,
      horizons,
      activation_unix_epoch_millis,
      kFirstOpenActivationLocalTransactionId,
      path,
      "SB-DB-LIFECYCLE-ACTIVATION-TX-ID-INVALID",
      "storage.database_lifecycle.activation_transaction_id_invalid",
      &committed_local_transaction_id);
  if (!committed.ok()) {
    return committed;
  }

  startup_state->first_open_activation_local_transaction_id = committed_local_transaction_id;
  *startup_state = RecordStartupLifecycleEvidence(
      std::move(*startup_state),
      StartupLifecycleDurablePhase::open_tx2_committed,
      committed_local_transaction_id,
      activation_unix_epoch_millis,
      StartupLifecycleEvidenceFlag::first_open_tx2_committed);
  startup_state->completed_phases.push_back("open.first_connection_activation_transaction_committed");
  startup_state->completed_phases.push_back("open.agent_registry_validated");
  startup_state->completed_phases.push_back("open.agent_lifecycle_mode_validated");
  startup_state->completed_phases.push_back("open.runtime_activation_policy_loaded");
  RecordRuntimeActivationEvidence(startup_state, suppress_background_agents);
  return DatabaseLifecycleResult{DatabaseLifecycleOkStatus(), {}, {}};
}

// The exact page images of one catalog chain walk, in walk order. Identical
// images walk identically and decode to identical rows. The bytes are held
// in fixed-size chunks admitted and charged by the process memory manager
// (catalog_bootstrap), which the image keeps alive; if the manager is absent
// or refuses a chunk, the capture is abandoned and the walk itself is
// unaffected.
struct CatalogChainImage {
  static constexpr std::size_t kChunkPages = 64;

  // Declared first so it is destroyed last, after the chunks below.
  std::shared_ptr<scratchbird::core::memory::MemoryManager> manager;
  u32 page_size = 0;
  bool complete = false;
  // The identities every page of this walk was checked against: the caller's
  // expectations, or page 1's own when the caller passed none.
  scratchbird::core::platform::Uuid database_uuid{};
  scratchbird::core::platform::Uuid filespace_uuid{};
  std::vector<u64> pages;
  std::vector<scratchbird::core::memory::ScopedAllocation> chunks;

  void Begin(u32 size) {
    page_size = size;
    pages.clear();
    chunks.clear();
    manager = scratchbird::core::memory::RetainDefaultMemoryManagerV1();
    complete = manager != nullptr;
  }

  void Append(u64 page_number, const scratchbird::core::platform::byte* page) {
    if (!complete) return;
    const std::size_t slot = pages.size() % kChunkPages;
    if (slot == 0) {
      auto chunk = Allocate(kChunkPages);
      if (!chunk.ok()) return Abandon();
      chunks.push_back(std::move(chunk.allocation));
    }
    std::memcpy(static_cast<scratchbird::core::platform::byte*>(chunks.back().data()) +
                    slot * page_size,
                page, page_size);
    pages.push_back(page_number);
  }

  // Shrinks the last chunk to the pages it holds, so the charge is exact.
  void Finish(const scratchbird::core::platform::Uuid& walked_database,
              const scratchbird::core::platform::Uuid& walked_filespace) {
    database_uuid = walked_database;
    filespace_uuid = walked_filespace;
    if (!complete) return;
    const std::size_t used = pages.size() % kChunkPages;
    if (pages.empty()) return Abandon();
    if (used == 0) return;
    auto exact = Allocate(used);
    if (!exact.ok()) return Abandon();
    std::memcpy(exact.allocation.data(), chunks.back().data(), used * page_size);
    chunks.back() = std::move(exact.allocation);
  }

  const scratchbird::core::platform::byte* PageBytes(std::size_t index) const {
    return static_cast<const scratchbird::core::platform::byte*>(
               chunks[index / kChunkPages].data()) +
           (index % kChunkPages) * page_size;
  }

  std::size_t ChargedBytes() const {
    std::size_t total = 0;
    for (const auto& chunk : chunks) total += chunk.size();
    return total;
  }

  // Same walk: same pages, same checked identities, byte-identical images.
  bool SameAs(const CatalogChainImage& other) const {
    if (!complete || !other.complete || page_size != other.page_size ||
        database_uuid != other.database_uuid || filespace_uuid != other.filespace_uuid ||
        pages != other.pages || chunks.size() != other.chunks.size())
      return false;
    for (std::size_t i = 0; i < chunks.size(); ++i)
      if (chunks[i].size() != other.chunks[i].size() ||
          std::memcmp(chunks[i].data(), other.chunks[i].data(), chunks[i].size()) != 0)
        return false;
    return true;
  }

 private:
  scratchbird::core::memory::ScopedAllocationResult Allocate(std::size_t page_count) {
    return manager->AllocateScoped(
        page_count * page_size, alignof(std::max_align_t),
        MemoryTag{Subsystem::storage_disk,
                  "bootstrap_security_catalog_chain_image",
                  MemoryCategory::catalog_bootstrap,
                  MemoryLifetime::database,
                  "storage.database.lifecycle",
                  "open"});
  }

  void Abandon() {
    complete = false;
    pages.clear();
    chunks.clear();
  }
};

DatabaseLifecycleResult ReadCatalogPageRows(FileDevice* device,
                                            u32 page_size,
                                            std::vector<CatalogPageRow>* rows,
                                            scratchbird::core::platform::Uuid expected_database = {},
                                            scratchbird::core::platform::Uuid expected_filespace = {},
                                            CatalogChainImage* image = nullptr) {
  const auto size = device->Size();
  if (!size.ok()) return PropagateDiagnostic(size.status, size.diagnostic);
  if (page_size <= kPageHeaderSerializedBytes || size.size_bytes % page_size != 0)
    return LifecycleError("SB-CATALOG-PAGE-BODY-NEXT-CHAIN-TOO-LONG",
                          "storage.database_lifecycle.catalog_next_chain_too_long");
  const u64 page_count = size.size_bytes / page_size;
  u64 page_number = kCatalogPageNumber;
  std::set<u64> visited;
  std::vector<CatalogPageRow> staged;
  scratchbird::core::memory::PageBufferRequest page_buffer_request;
  page_buffer_request.page_size = page_size;
  page_buffer_request.page_count = 1;
  page_buffer_request.tag = MemoryTag{Subsystem::storage_disk,
      "catalog_page_body_read", MemoryCategory::page_buffer,
      MemoryLifetime::page_buffer, "storage.database.lifecycle", "open"};
  auto page_buffer = DefaultMemoryManager().AllocateScopedPageBuffer(page_buffer_request);
  if (!page_buffer.ok()) return PropagateDiagnostic(page_buffer.status, page_buffer.diagnostic);
  auto* buffer_bytes = static_cast<scratchbird::core::platform::byte*>(page_buffer.buffer.data());
  // Reuse one admitted full-page buffer and one parser-owned body throughout
  // the chain. No per-page reallocation or second I/O just to validate headers.
  std::vector<scratchbird::core::platform::byte> body(page_size - kPageHeaderSerializedBytes);
  if (image) image->Begin(page_size);
  while (page_number != 0) {
    if (page_number >= page_count || !visited.insert(page_number).second) {
      return LifecycleError("SB-CATALOG-PAGE-BODY-NEXT-CHAIN-TOO-LONG",
                            "storage.database_lifecycle.catalog_next_chain_too_long");
    }
    const auto body_offset = CheckedPageOffset(page_size, page_number);
    if (!body_offset.ok()) {
      return PropagateDiagnostic(body_offset.status, body_offset.diagnostic);
    }
    const auto read = device->ReadAt(body_offset.offset, buffer_bytes, page_size);
    if (!read.ok()) {
      return PropagateDiagnostic(read.status, read.diagnostic);
    }
    if (image) image->Append(page_number, buffer_bytes);
    scratchbird::storage::disk::SerializedPageHeader header_bytes{};
    std::copy_n(buffer_bytes, header_bytes.size(), header_bytes.begin());
    const auto header = ParsePageHeader(header_bytes);
    if (!header.ok()) return PropagateDiagnostic(header.status, header.diagnostic);
    const auto classification = scratchbird::storage::disk::ClassifyPageHeader(header_bytes);
    if (classification.kind != scratchbird::storage::disk::PageClassificationKind::supported_local ||
        !classification.readable || classification.cluster_authority_required ||
        classification.decryption_required)
      return LifecycleError("SB-DB-LIFECYCLE-CATALOG-PAGE-AUTHORITY-REQUIRED",
          "storage.database_lifecycle.catalog_page_authority_required", device->path(),
          std::to_string(page_number));
    if (page_number == kCatalogPageNumber) {
      if (expected_database.is_nil()) expected_database = header.header.database_uuid;
      if (expected_filespace.is_nil()) expected_filespace = header.header.filespace_uuid;
    }
    if (header.header.page_type != PageType::catalog ||
        header.header.page_number != page_number || header.header.page_size != page_size ||
        header.header.database_uuid != expected_database ||
        header.header.filespace_uuid != expected_filespace)
      return LifecycleError("SB-DB-LIFECYCLE-CATALOG-PAGE-IDENTITY-MISMATCH",
          "storage.database_lifecycle.catalog_page_identity_mismatch", device->path(),
          std::to_string(page_number));
    std::copy_n(buffer_bytes + kPageHeaderSerializedBytes, body.size(), body.begin());
    auto parsed = ParseCatalogPageBody(body, page_number);
    if (!parsed.ok()) {
      return PropagateDiagnostic(parsed.status, parsed.diagnostic);
    }
    if (parsed.body.page_sequence != visited.size() - 1)
      return LifecycleError("SB-DB-LIFECYCLE-CATALOG-PAGE-SEQUENCE-MISMATCH",
          "storage.database_lifecycle.catalog_page_sequence_mismatch", device->path(),
          std::to_string(page_number));
    staged.insert(staged.end(), std::make_move_iterator(parsed.body.rows.begin()),
                  std::make_move_iterator(parsed.body.rows.end()));
    page_number = parsed.body.next_page_number;
  }

  if (image) image->Finish(expected_database, expected_filespace);
  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  rows->swap(staged);
  return result;
}

// True only when every page of a previously walked chain is still on the
// device with byte-identical contents. Any read problem answers false so the
// caller takes the full read, which reports it.
bool CatalogChainImageMatches(FileDevice* device, const CatalogChainImage& image) {
  const auto& pages = image.pages;
  const u32 page_size = image.page_size;
  if (!image.complete || pages.empty() ||
      image.ChargedBytes() != pages.size() * page_size)
    return false;
  const auto size = device->Size();
  if (!size.ok() || page_size == 0 || size.size_bytes % page_size != 0) return false;
  const u64 page_count = size.size_bytes / page_size;
  constexpr std::size_t kRunPages = CatalogChainImage::kChunkPages;
  scratchbird::core::memory::PageBufferRequest request;
  request.page_size = page_size;
  request.page_count = kRunPages;
  request.tag = MemoryTag{Subsystem::storage_disk,
      "catalog_chain_image_compare", MemoryCategory::page_buffer,
      MemoryLifetime::page_buffer, "storage.database.lifecycle", "open"};
  auto buffer = DefaultMemoryManager().AllocateScopedPageBuffer(request);
  if (!buffer.ok()) return false;
  auto* bytes = static_cast<scratchbird::core::platform::byte*>(buffer.buffer.data());
  // Chain pages are usually consecutive; compare each consecutive run with
  // one read per kRunPages pages instead of one read per page. A run never
  // crosses a chunk, so its remembered bytes are contiguous.
  for (std::size_t at = 0; at < pages.size();) {
    std::size_t run = 1;
    while (run < kRunPages && at + run < pages.size() &&
           (at + run) % kRunPages != 0 &&
           pages[at + run] == pages[at] + run) ++run;
    if (pages[at] + run > page_count) return false;
    const auto offset = CheckedPageOffset(page_size, pages[at]);
    if (!offset.ok()) return false;
    if (!device->ReadAt(offset.offset, bytes, run * page_size).ok()) return false;
    if (std::memcmp(bytes, image.PageBytes(at), run * page_size) != 0)
      return false;
    at += run;
  }
  return true;
}

// SEARCH_KEY: BOOTSTRAP_SECURITY_RESULT_MEMO / CATALOG_CHAIN_MEMO
// Three readers walk and checksum the whole catalog chain on hot paths: the
// bootstrap security read and the datatype catalog identity read on every
// statement-context acquisition, and the read-only open behind every resource
// catalog lookup. What each derives from the chain is a pure function of the
// chain's page bytes plus that reader's own key (page size, identities, the
// committed bootstrap transaction's origin, a migration plan), so a result is
// reused only when all of them are identical: the chain is re-read through
// the reader's own opened device and compared byte for byte on every call,
// never by digest or version, and every check that does not come from the
// chain (header, health, locator, core and startup pages, inventory and
// commitment) still runs fresh. Only successes are kept.
// One page image per path is shared by all three, each with its own result.
// The images are the walks' own chunks, admitted and charged by the process
// memory manager, and each entry keeps that manager alive. The open's derived
// result (the admitted resource image with its compiled Unicode tables) is
// charged as a capacity reservation sized by its retained bytes; the small
// security and identity results are not charged. Runtime security state lives
// in the security event store and is not here.
struct SecurityChainResult {
  scratchbird::core::platform::Uuid database_uuid{};
  scratchbird::core::platform::Uuid origin_transaction_uuid{};
  DatabaseBootstrapSecurityCatalogReadResult result;
};

// The one live version-1 database record, found after every typed row decoded.
struct IdentityChainResult {
  scratchbird::core::catalog::CatalogDatabaseRecord record;
};

struct OpenChainResult {
  // Declared first so it is destroyed last, after the reservation below.
  std::shared_ptr<scratchbird::core::memory::MemoryManager> manager;
  std::unique_ptr<scratchbird::core::memory::MemoryCapacityReservation> charge;
  std::size_t charged_bytes = 0;
  scratchbird::core::platform::Uuid database_uuid{};
  scratchbird::core::platform::Uuid filespace_uuid{};
  scratchbird::core::platform::Uuid origin_transaction_uuid{};
  std::string migration_plan_id;
  bool seed_catalog_present = false;
  ResourceSeedCatalogImage resource_seed_catalog;
  PolicySeedPackCatalogImage policy_seed_catalog;
  DatabaseCatalogSummaryResult catalog_summary;
};

class CatalogChainMemo {
 public:
  struct Entry {
    CatalogChainImage chain;
    mutable std::mutex results_mutex;
    mutable std::shared_ptr<const SecurityChainResult> security;
    mutable std::shared_ptr<const IdentityChainResult> identity;
    mutable std::shared_ptr<const OpenChainResult> open;

    template <class T>
    std::shared_ptr<const T> Get(std::shared_ptr<const T> Entry::*slot) const {
      std::lock_guard lock(results_mutex);
      return this->*slot;
    }
  };

  // The entry for path, only if its walk was checked against the same
  // identities the caller requires (nil: none required) and every page is
  // still byte-identical on the caller's device. A changed chain is dropped.
  std::shared_ptr<const Entry> FindCurrent(const std::string& path,
                                           FileDevice* device,
                                           u32 page_size,
                                           const scratchbird::core::platform::Uuid& expected_database,
                                           const scratchbird::core::platform::Uuid& expected_filespace) {
    const auto manager = scratchbird::core::memory::RetainDefaultMemoryManagerV1();
    if (!manager || path.empty()) return nullptr;
    std::shared_ptr<const Entry> entry;
    {
      std::shared_lock lock(mutex_);
      const auto found = entries_.find(path);
      if (found == entries_.end() || found->second.entry->chain.manager != manager)
        return nullptr;
      entry = found->second.entry;
    }
    const auto& chain = entry->chain;
    if (chain.page_size != page_size ||
        (!expected_database.is_nil() && chain.database_uuid != expected_database) ||
        (!expected_filespace.is_nil() && chain.filespace_uuid != expected_filespace))
      return nullptr;
    if (!CatalogChainImageMatches(device, chain)) {
      // Stale: release its memory now rather than when a later read succeeds.
      Forget(path, entry.get());
      return nullptr;
    }
    return entry;
  }

  // Keeps value for the chain just walked. An identical existing image takes
  // the value beside its other results; otherwise the new image replaces it.
  template <class T>
  void Remember(const std::string& path,
                CatalogChainImage chain,
                std::shared_ptr<const T> Entry::*slot,
                std::shared_ptr<const T> value) {
    const std::size_t cost = chain.ChargedBytes();
    if (path.empty() || !chain.complete || chain.pages.empty() || cost > kBudgetBytes ||
        chain.ChargedBytes() != chain.pages.size() * chain.page_size)
      return;
    std::unique_lock lock(mutex_);
    if (const auto found = entries_.find(path);
        found != entries_.end() && found->second.entry->chain.SameAs(chain)) {
      // Pointer-to-member ignores mutable; this memo owns the entry and the
      // result slots are guarded by results_mutex.
      std::lock_guard results(found->second.entry->results_mutex);
      const_cast<Entry*>(found->second.entry.get())->*slot = std::move(value);
      return;
    }
    auto entry = std::make_shared<Entry>();
    entry->chain = std::move(chain);
    entry.get()->*slot = std::move(value);
    const auto& manager = entry->chain.manager;
    DropUnlocked(path);
    // Entries bound to a replaced manager can never be used again.
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (it->second.entry->chain.manager != manager) {
        bytes_ -= it->second.cost;
        it = entries_.erase(it);
      } else {
        ++it;
      }
    }
    // Bounded: evict the oldest remembered databases until this one fits.
    // Entries for files that are gone or replaced are never consulted again,
    // so keeping old entries instead would stop the memo for good.
    while (bytes_ + cost > kBudgetBytes && !entries_.empty()) {
      auto oldest = entries_.begin();
      for (auto it = entries_.begin(); it != entries_.end(); ++it)
        if (it->second.sequence < oldest->second.sequence) oldest = it;
      bytes_ -= oldest->second.cost;
      entries_.erase(oldest);
    }
    bytes_ += cost;
    entries_.emplace(path, Slot{++sequence_, cost, std::move(entry)});
  }

 private:
  void Forget(const std::string& path, const Entry* stale) {
    std::unique_lock lock(mutex_);
    if (const auto found = entries_.find(path);
        found != entries_.end() && found->second.entry.get() == stale) {
      bytes_ -= found->second.cost;
      entries_.erase(found);
    }
  }

  void DropUnlocked(const std::string& path) {
    if (const auto found = entries_.find(path); found != entries_.end()) {
      bytes_ -= found->second.cost;
      entries_.erase(found);
    }
  }

  struct Slot {
    u64 sequence = 0;
    std::size_t cost = 0;
    std::shared_ptr<const Entry> entry;
  };

  static constexpr std::size_t kBudgetBytes = std::size_t{256} << 20;
  mutable std::shared_mutex mutex_;
  std::unordered_map<std::string, Slot> entries_;
  std::size_t bytes_ = 0;
  u64 sequence_ = 0;
};

CatalogChainMemo& SharedCatalogChainMemo() {
  static CatalogChainMemo memo;
  return memo;
}

StartupRecoveryClassification ClassifyStartupStateForOpen(const StartupStateRecord& state) {
  if (state.clean_shutdown && state.startup_dirty) {
    return StartupRecoveryClassification::restricted_open_required;
  }
  if (state.clean_shutdown && !state.startup_dirty && !state.write_admission_fenced) {
    return StartupRecoveryClassification::clean_checkpoint_path;
  }
  if (!state.clean_shutdown && state.startup_dirty) {
    return StartupRecoveryClassification::repaired_recovery;
  }
  if (state.write_admission_fenced) {
    return StartupRecoveryClassification::fence_writes_until_safe;
  }
  return StartupRecoveryClassification::checkpoint_rebuild_required;
}

enum class BootstrapSecurityContextAuthorityClass : std::uint8_t {
  current,
  legacy_missing,
  invalid,
};

BootstrapSecurityContextAuthorityClass InspectBootstrapSecurityContextAuthority(
    const std::vector<CatalogPageRow>& rows,
    u64* generation,
    u32* authority_row_count = nullptr) {
  if (generation == nullptr) {
    return BootstrapSecurityContextAuthorityClass::invalid;
  }
  const auto sysarch = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::object, kCanonicalSysarchRoleIdentity);
  if (!sysarch.ok()) return BootstrapSecurityContextAuthorityClass::invalid;
  *generation = 0;
  u32 relevant = 0;
  u32 current = 0;
  u32 legacy = 0;
  for (const auto& row : rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
    const auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok() || decoded.record.header.deleted) continue;
    if (!scratchbird::core::catalog::IsCatalogSecurityRecordKind(decoded.record.header.kind)) continue;
    auto security = scratchbird::core::catalog::DecodeCatalogSecurityRecord(
        decoded.record.header.kind, decoded.record.payload);
    if (!security.ok()) return BootstrapSecurityContextAuthorityClass::invalid;
    const auto& fields = security.record->attributes;
    const bool relevant_role =
        decoded.record.header.kind == CatalogRecordKind::role_account &&
        security.record->Identity("role_uuid") == sysarch.value.value;
    const bool relevant_principal =
        decoded.record.header.kind == CatalogRecordKind::user_account &&
        fields.contains("bootstrap_principal") &&
        security.record->Boolean("bootstrap_principal") == true;
    const bool relevant_membership =
        decoded.record.header.kind == CatalogRecordKind::grant_record &&
        fields.contains("grant_class") &&
        security.record->Attribute("grant_class") == "role_membership" &&
        security.record->Identity("role_uuid") == sysarch.value.value;
    if (!relevant_role && !relevant_principal && !relevant_membership) {
      continue;
    }
    ++relevant;
    const auto version = security.record->Unsigned("security_context_authority_version").value_or(0);
    const auto row_generation = security.record->Unsigned("security_context_generation").value_or(0);
    const bool has_version =
        fields.contains("security_context_authority_version");
    const bool has_generation = fields.contains("security_context_generation");
    if (!has_version && !has_generation) {
      ++legacy;
      continue;
    }
    if (!has_version || !has_generation || version != 1 ||
        row_generation == 0 || (*generation != 0 &&
                                *generation != row_generation)) {
      return BootstrapSecurityContextAuthorityClass::invalid;
    }
    *generation = row_generation;
    ++current;
  }
  if (authority_row_count != nullptr) *authority_row_count = relevant;
  if (relevant == 0 || (current != 0 && legacy != 0)) {
    return BootstrapSecurityContextAuthorityClass::invalid;
  }
  if (legacy == relevant) {
    *generation = 0;
    return BootstrapSecurityContextAuthorityClass::legacy_missing;
  }
  return current == relevant && *generation != 0
             ? BootstrapSecurityContextAuthorityClass::current
             : BootstrapSecurityContextAuthorityClass::invalid;
}

bool AddBootstrapSecurityContextAuthorityToRows(
    std::vector<CatalogPageRow>* rows) {
  if (rows == nullptr) return false;
  const auto sysarch = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::object, kCanonicalSysarchRoleIdentity);
  if (!sysarch.ok()) return false;
  u32 updated = 0;
  for (auto& row : *rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
    const auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok() || decoded.record.header.deleted) continue;
    if (!scratchbird::core::catalog::IsCatalogSecurityRecordKind(decoded.record.header.kind)) continue;
    auto security = scratchbird::core::catalog::DecodeCatalogSecurityRecord(
        decoded.record.header.kind, decoded.record.payload);
    if (!security.ok()) return false;
    const auto& fields = security.record->attributes;
    const bool relevant_role =
        decoded.record.header.kind == CatalogRecordKind::role_account &&
        security.record->Identity("role_uuid") == sysarch.value.value;
    const bool relevant_principal =
        decoded.record.header.kind == CatalogRecordKind::user_account &&
        fields.contains("bootstrap_principal") &&
        security.record->Boolean("bootstrap_principal") == true;
    const bool relevant_membership =
        decoded.record.header.kind == CatalogRecordKind::grant_record &&
        fields.contains("grant_class") &&
        security.record->Attribute("grant_class") == "role_membership" &&
        security.record->Identity("role_uuid") == sysarch.value.value;
    if (!relevant_role && !relevant_principal && !relevant_membership) {
      continue;
    }
    if (fields.contains("security_context_authority_version") ||
        fields.contains("security_context_generation")) {
      return false;
    }
    auto record = decoded.record;
    security.record->attributes["security_context_authority_version"] = u64{1};
    security.record->attributes["security_context_generation"] = u64{1};
    const auto payload = scratchbird::core::catalog::EncodeCatalogSecurityRecord(*security.record);
    if (!payload.ok()) return false;
    record.payload.assign(payload.bytes.begin(), payload.bytes.end());
    const auto encoded = EncodeCatalogTypedRecord(record, row.ordinal);
    if (!encoded.ok()) return false;
    row = encoded.row;
    ++updated;
  }
  return updated != 0;
}

bool SyncParentDirectory(const std::string& path) {
#if defined(_WIN32)
  auto parent = std::filesystem::path(path).parent_path();
  if (parent.empty()) parent = ".";
  HANDLE handle = ::CreateFileA(
      parent.string().c_str(),
      GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS,
      nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  const bool ok = ::FlushFileBuffers(handle) != 0;
  ::CloseHandle(handle);
  return ok;
#else
  const auto parent = std::filesystem::path(path).parent_path();
  const std::string directory = parent.empty() ? "." : parent.string();
  const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return false;
  const bool ok = ::fsync(fd) == 0;
  ::close(fd);
  return ok;
#endif
}

DatabaseLifecycleResult MigrateBootstrapSecurityContextAuthority(
    const DatabaseOpenConfig& config,
    FileDevice* source_device) {
  auto fail = [&](std::string detail) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-CONTEXT-MIGRATION-FAILED",
        "storage.database_lifecycle.bootstrap_security_context_migration_failed",
        config.path, std::move(detail));
  };
  if (source_device == nullptr || !source_device->is_open() ||
      source_device->read_only() || source_device->path() != config.path) {
    return fail("source_owner_lock_not_held");
  }
  const std::string temporary =
      config.path + ".sb.security_context_generation_v1.migration_tmp";
  std::error_code error;
  if (std::filesystem::exists(temporary, error)) {
    if (error || !std::filesystem::remove(temporary, error) || error) {
      return fail("abandoned_temporary_cleanup_failed");
    }
  } else if (error) {
    return fail("abandoned_temporary_inspection_failed");
  }
  if (!std::filesystem::copy_file(config.path, temporary, error) || error) {
    return fail("sealed_copy_failed");
  }
  // Retain source_device solely as the recognized exclusive owner across the
  // temporary-image rewrite and atomic publication; the live source is never
  // mutated through this handle.
  struct TemporaryImageGuard {
    std::string path;
    bool published = false;
    ~TemporaryImageGuard() {
      if (published || path.empty()) return;
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
    }
  } temporary_guard{temporary, false};
  if (config.security_context_migration_fault_injection_point ==
      "after_copy_before_rewrite") {
    return fail("injected_after_copy_before_rewrite");
  }

  FileDevice migrated;
  const auto opened = migrated.Open(temporary, FileOpenMode::open_existing);
  if (!opened.ok()) {
    return PropagateDiagnostic(opened.status, opened.diagnostic);
  }
  SerializedDatabaseHeader serialized{};
  const auto header_read = migrated.ReadAt(
      0, serialized.data(), serialized.size());
  if (!header_read.ok()) {
    return PropagateDiagnostic(header_read.status, header_read.diagnostic);
  }
  const auto parsed = ParseDatabaseHeader(serialized);
  if (!parsed.ok()) {
    return PropagateDiagnostic(parsed.status, parsed.diagnostic);
  }
  const auto startup = ReadStartupStatePageBody(
      &migrated, parsed.header.page_size);
  if (!startup.ok()) {
    return PropagateDiagnostic(startup.status, startup.diagnostic);
  }
  std::vector<CatalogPageRow> rows;
  const auto rows_read = ReadCatalogPageRows(
      &migrated, parsed.header.page_size, &rows);
  if (!rows_read.ok()) return rows_read;
  u64 generation = 0;
  if (InspectBootstrapSecurityContextAuthority(rows, &generation) !=
          BootstrapSecurityContextAuthorityClass::legacy_missing ||
      !AddBootstrapSecurityContextAuthorityToRows(&rows)) {
    return fail("legacy_authority_not_exactly_migratable");
  }
  PageManagerContext page_context;
  page_context.page_size = parsed.header.page_size;
  page_context.database_uuid.kind = UuidKind::database;
  page_context.database_uuid.value = parsed.header.database_uuid;
  page_context.filespace_uuid = startup.state.first_filespace_uuid;
  page_context.cluster_authority_active = false;
  const auto written = WriteCatalogPageBodies(
      &migrated, page_context, rows, CurrentUnixEpochMillis());
  if (!written.ok()) return written;
  const auto synced = migrated.Sync();
  if (!synced.ok()) {
    return PropagateDiagnostic(synced.status, synced.diagnostic);
  }
  const auto closed = migrated.Close();
  if (!closed.ok()) {
    return PropagateDiagnostic(closed.status, closed.diagnostic);
  }
  if (config.security_context_migration_fault_injection_point ==
      "after_rewrite_sync_before_publish") {
    return fail("injected_after_rewrite_sync_before_publish");
  }

#if defined(_WIN32)
  const bool published =
      ReplaceFileA(config.path.c_str(), temporary.c_str(), nullptr,
                   REPLACEFILE_WRITE_THROUGH, nullptr, nullptr) != 0;
  if (!published) return fail("sealed_replace_failed");
#else
  if (::rename(temporary.c_str(), config.path.c_str()) != 0) {
    return fail("sealed_rename_failed");
  }
#endif
  temporary_guard.published = true;
  const bool parent_synced = SyncParentDirectory(config.path);
  const auto source_closed = source_device->Close();
  if (!parent_synced) {
    return fail("sealed_parent_sync_failed");
  }
  if (!source_closed.ok()) {
    return PropagateDiagnostic(source_closed.status,
                               source_closed.diagnostic);
  }
  if (config.security_context_migration_fault_injection_point ==
      "after_publish_before_ack") {
    return fail("injected_after_publish_before_ack");
  }
  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult MigrateDatabaseLocalPrivateSecurityLocator(
    const DatabaseOpenConfig& config,
    FileDevice* source_device,
    const TypedUuid& database_uuid,
    u32 page_size,
    u64 bootstrap_security_context_generation) {
  auto fail = [&](std::string detail) {
    return LifecycleError(
        kDatabaseLocalPrivateSecurityLocatorUpgradeRequired,
        "storage.database_lifecycle.private_security_locator_migration_failed",
        config.path,
        std::move(detail));
  };
  if (source_device == nullptr || !source_device->is_open() ||
      source_device->read_only() || source_device->path() != config.path ||
      database_uuid.kind != UuidKind::database ||
      database_uuid.value.is_nil() || page_size == 0 ||
      bootstrap_security_context_generation == 0) {
    return fail("migration_authority_invalid");
  }

  const std::string temporary =
      config.path + ".sb.private_security_locator_v1.migration_tmp";
  std::error_code error;
  if (std::filesystem::exists(temporary, error)) {
    if (error || !std::filesystem::remove(temporary, error) || error) {
      return fail("abandoned_temporary_cleanup_failed");
    }
  } else if (error) {
    return fail("abandoned_temporary_inspection_failed");
  }
  if (!std::filesystem::copy_file(config.path, temporary, error) || error) {
    return fail("exclusive_temporary_copy_failed");
  }
  // Keep source_device open for the entire migration so its recognized
  // cross-process owner lock excludes concurrent opens. FileDevice data
  // handles use delete sharing on Windows, and POSIX permits rename of an
  // open inode, so publication can complete before that lock is released.
  struct TemporaryImageGuard {
    std::string path;
    bool published = false;
    ~TemporaryImageGuard() {
      if (published || path.empty()) return;
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
    }
  } temporary_guard{temporary, false};

  if (config.private_relation_locator_migration_fault_injection_point ==
      "after_copy_before_temp_scan") {
    return fail("injected_after_copy_before_temp_scan");
  }

  FileDevice temporary_device;
  const auto opened =
      temporary_device.Open(temporary, FileOpenMode::open_existing);
  if (!opened.ok()) {
    return PropagateDiagnostic(opened.status, opened.diagnostic);
  }
  SerializedDatabaseHeader serialized{};
  const auto header_read = temporary_device.ReadAt(
      0, serialized.data(), serialized.size());
  if (!header_read.ok()) {
    return PropagateDiagnostic(header_read.status, header_read.diagnostic);
  }
  const auto parsed = ParseDatabaseHeader(serialized);
  if (!parsed.ok()) {
    return PropagateDiagnostic(parsed.status, parsed.diagnostic);
  }
  if (!(parsed.header.database_uuid == database_uuid.value) ||
      parsed.header.page_size != page_size) {
    return fail("temporary_image_identity_mismatch");
  }

  DatabaseLocalPrivateSecurityLocatorMigrationRequestV1 migration_request;
  migration_request.temporary_image = &temporary_device;
  migration_request.database_uuid = database_uuid;
  migration_request.page_size = page_size;
  migration_request.bootstrap_security_context_generation =
      bootstrap_security_context_generation;
  migration_request.migration_unix_epoch_millis = CurrentUnixEpochMillis();
  const auto migrated =
      MigrateLegacyDatabaseLocalPrivateSecurityLocatorInTemporaryImageV1(
          migration_request);
  if (!migrated.ok()) {
    return PropagateDiagnostic(migrated.status, migrated.diagnostic);
  }
  const bool migrated_prior_digest_zero = std::all_of(
      migrated.locator.prior_locator_sha256.begin(),
      migrated.locator.prior_locator_sha256.end(),
      [](auto value) { return value == 0; });
  if (migrated.marker.migration_scan_count != 1 ||
      migrated.locator.lineage !=
          DatabaseLocalPrivateSecurityLocatorLineageV1::
              sealed_legacy_migration ||
      migrated.locator.locator_generation != 1 ||
      !migrated.locator.creator_transaction_uuid.is_nil() ||
      migrated.locator.creator_local_transaction_id != 0 ||
      !migrated_prior_digest_zero) {
    return fail("temporary_migrated_base_authority_invalid");
  }

  DatabaseHeader migrated_header = parsed.header;
  std::copy(
      migrated.marker_bytes.begin(), migrated.marker_bytes.end(),
      migrated_header.database_local_private_relation_locator_marker.begin());
  const auto encoded_header = SerializeDatabaseHeader(migrated_header);
  if (!encoded_header.ok()) {
    return PropagateDiagnostic(encoded_header.status,
                               encoded_header.diagnostic);
  }
  const auto header_written = temporary_device.WriteAt(
      0, encoded_header.serialized.data(), encoded_header.serialized.size());
  if (!header_written.ok()) {
    return PropagateDiagnostic(header_written.status,
                               header_written.diagnostic);
  }
  const auto synced = temporary_device.Sync();
  if (!synced.ok()) {
    return PropagateDiagnostic(synced.status, synced.diagnostic);
  }

  SerializedDatabaseHeader readback{};
  const auto readback_read = temporary_device.ReadAt(
      0, readback.data(), readback.size());
  if (!readback_read.ok()) {
    return PropagateDiagnostic(readback_read.status,
                               readback_read.diagnostic);
  }
  const auto parsed_readback = ParseDatabaseHeader(readback);
  if (!parsed_readback.ok()) {
    return PropagateDiagnostic(parsed_readback.status,
                               parsed_readback.diagnostic);
  }
  if (parsed_readback.header
          .database_local_private_relation_locator_marker !=
      migrated.marker_bytes) {
    return fail("temporary_marker_readback_mismatch");
  }
  DatabaseLocalPrivateSecurityLocatorInspectRequestV1 inspect_request;
  inspect_request.device = &temporary_device;
  inspect_request.marker_bytes = migrated.marker_bytes;
  inspect_request.expected_database_uuid = database_uuid;
  inspect_request.page_size = page_size;
  inspect_request.admit_exact_legacy_absence = false;
  const auto inspected =
      InspectDatabaseLocalPrivateSecurityLocatorV1(inspect_request);
  if (!inspected.ok() ||
      inspected.classification !=
          DatabaseLocalPrivateSecurityLocatorClassV1::sealed_current) {
    if (!inspected.ok()) {
      return PropagateDiagnostic(inspected.status, inspected.diagnostic);
    }
    return fail("temporary_locator_readback_not_current");
  }
  const auto closed = temporary_device.Close();
  if (!closed.ok()) {
    return PropagateDiagnostic(closed.status, closed.diagnostic);
  }
  if (config.private_relation_locator_migration_fault_injection_point ==
      "after_temp_sync_before_replace") {
    return fail("injected_after_temp_sync_before_replace");
  }

#if defined(_WIN32)
  const bool published =
      ReplaceFileA(config.path.c_str(), temporary.c_str(), nullptr,
                   REPLACEFILE_WRITE_THROUGH, nullptr, nullptr) != 0;
  if (!published) return fail("sealed_replace_failed");
#else
  if (::rename(temporary.c_str(), config.path.c_str()) != 0) {
    return fail("sealed_rename_failed");
  }
#endif
  temporary_guard.published = true;
  const bool parent_synced = SyncParentDirectory(config.path);
  const auto source_closed = source_device->Close();
  if (!parent_synced) {
    return fail("sealed_parent_sync_failed");
  }
  if (!source_closed.ok()) {
    return PropagateDiagnostic(source_closed.status,
                               source_closed.diagnostic);
  }
  if (config.private_relation_locator_migration_fault_injection_point ==
      "after_replace_directory_sync_before_reopen") {
    return fail("injected_after_replace_directory_sync_before_reopen");
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult ValidateCreateConfig(const DatabaseCreateConfig& config) {
  if (config.path.empty()) {
    return LifecycleError("SB-DB-LIFECYCLE-PATH-REQUIRED",
                          "storage.database_lifecycle.path_required");
  }
  if (!IsTypedEngineIdentity(config.database_uuid, UuidKind::database)) {
    return LifecycleError("SB-DB-LIFECYCLE-DATABASE-UUID-MUST-BE-V7",
                          "storage.database_lifecycle.database_uuid_must_be_v7",
                          config.path);
  }
  if (!IsTypedEngineIdentity(config.filespace_uuid, UuidKind::filespace)) {
    return LifecycleError("SB-DB-LIFECYCLE-FILESPACE-UUID-MUST-BE-V7",
                          "storage.database_lifecycle.filespace_uuid_must_be_v7",
                          config.path);
  }
  // OLD: the table held 8K..128K, so 4096 was refused here.  NEW: the table holds the tentative 4096 row too (owner
  // 2026-12-01); a size that is in no row (12288, 2048, ...) is still refused.
  if (scratchbird::storage::disk::FindCanonicalFilespacePageProfileForSize(
          config.page_size) == nullptr) {
    return LifecycleError("SB-STORAGE-DATABASE-PAGE-SIZE-INVALID",
                          "storage.database.page_size_invalid", config.path,
                          std::to_string(config.page_size));
  }
  if (config.require_resource_seed_pack && config.resource_seed_pack_root.empty()) {
    return LifecycleError("SB_RESOURCE_SEED_MISSING",
                          "storage.database_lifecycle.resource_seed_pack_required",
                          config.path);
  }
  if (config.bootstrap_principal_name.empty() &&
      !config.bootstrap_credential_fingerprint.empty()) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-PRINCIPAL-NAME-REQUIRED",
        "storage.database_lifecycle.bootstrap_principal_name_required",
        config.path);
  }
  if (!config.bootstrap_principal_name.empty() &&
      !IsSafeBootstrapPrincipalName(config.bootstrap_principal_name)) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-PRINCIPAL-NAME-INVALID",
        "storage.database_lifecycle.bootstrap_principal_name_invalid",
        config.path,
        config.bootstrap_principal_name);
  }
  if (!config.bootstrap_principal_name.empty() &&
      !IsBootstrapCredentialFingerprint(
          config.bootstrap_credential_fingerprint)) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-FINGERPRINT-INVALID",
        "storage.database_lifecycle.bootstrap_credential_fingerprint_invalid",
        config.path);
  }
  if (config.require_bootstrap_principal &&
      config.bootstrap_principal_name.empty() &&
      !config.allow_uncredentialed_bootstrap) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-PRINCIPAL-REQUIRED",
        "storage.database_lifecycle.bootstrap_principal_required",
        config.path);
  }
  static const std::set<std::string> kCreateFaultPoints = {
      "",
      "before_catalog",
      "after_catalog_before_prepublish_sync",
      "corrupt_catalog_before_verify",
      "after_prepublish_sync_before_inventory_publish",
      "inventory_publish_write",
      "inventory_publish_sync",
      "subordinate_publish_journal",
      "after_inventory_durable_before_readback",
  };
  if (kCreateFaultPoints.count(config.create_fault_injection_point) == 0) {
    return LifecycleError(
        "SB-DB-LIFECYCLE-CREATE-FAULT-POINT-INVALID",
        "storage.database_lifecycle.create_fault_point_invalid",
        config.path,
        config.create_fault_injection_point);
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleResult WriteInitialPageHeader(FileDevice* device,
                                               const PageManagerContext& context,
                                               PageType page_type,
                                               u64 page_number,
                                               u64 creation_unix_epoch_millis) {
  const auto built = BuildInitialPageHeader(context, page_type, page_number, creation_unix_epoch_millis);
  if (!built.ok()) {
    return PropagateDiagnostic(built.status, built.diagnostic);
  }

  auto page_buffer = AllocateManagedPageBuffer(context, page_type, "initial_page_header_write");
  if (!page_buffer.ok()) {
    return PropagateDiagnostic(page_buffer.status, page_buffer.diagnostic);
  }
  auto* buffer_bytes = static_cast<scratchbird::core::platform::byte*>(page_buffer.buffer.data());
  std::memcpy(buffer_bytes, built.serialized.data(), built.serialized.size());

  const auto page_offset = CheckedPageOffset(context.page_size, page_number);
  if (!page_offset.ok()) {
    return PropagateDiagnostic(page_offset.status, page_offset.diagnostic);
  }
  const auto write = device->WriteAt(page_offset.offset,
                                     buffer_bytes,
                                     page_buffer.buffer.size());
  if (!write.ok()) {
    return PropagateDiagnostic(write.status, write.diagnostic);
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  return result;
}

DatabaseLifecycleState MakeState(const std::string& path,
                                 const DatabaseHeader& header,
                                 TypedUuid database_uuid,
                                 TypedUuid filespace_uuid,
                                 DatabaseLifecyclePhase phase,
                                 bool cluster_authority_available,
                                 bool decryption_available,
                                 bool read_only_open,
                                 DiskHealthSnapshot disk_health,
                                 ResourceSeedCatalogImage resource_seed_catalog = {},
                                 PolicySeedPackCatalogImage policy_seed_catalog = {},
                                 DatabaseCatalogSummaryResult catalog_summary = {},
                                 LocalTransactionInventory local_transaction_inventory = {},
                                 LocalTransactionHorizons local_transaction_horizons = {},
                                 StartupStateRecord startup_state = {},
                                 DatabaseOpenCompatibilityClass compatibility_class =
                                     DatabaseOpenCompatibilityClass::current) {
  DatabaseLifecycleState state;
  state.path = path;
  state.header = header;
  state.database_uuid = database_uuid;
  state.filespace_uuid = filespace_uuid;
  state.phase = phase;
  state.cluster_structures_present =
      (header.feature_flags & scratchbird::storage::disk::DatabaseFeatureFlag::cluster_structures_present) != 0;
  (void)cluster_authority_available;
  state.cluster_authority_active = false;
  state.decryption_available = decryption_available;
  state.read_only_open = read_only_open;
  state.database_open_compatibility_class = compatibility_class;
  state.disk_health = std::move(disk_health);
  state.safe_unknown_page_handling_required =
      (header.compatibility_flags &
       scratchbird::storage::disk::DatabaseCompatibilityFlag::unknown_page_safe_classification_required) != 0;
  state.resource_seed_catalog_present = resource_seed_catalog.active || resource_seed_catalog.minimal_bootstrap;
  state.resource_seed_catalog = std::move(resource_seed_catalog);
  state.policy_seed_catalog_present = policy_seed_catalog.active;
  state.policy_seed_catalog = std::move(policy_seed_catalog);
  state.typed_catalog_records_present = catalog_summary.typed_record_count != 0;
  state.typed_catalog_record_count = catalog_summary.typed_record_count;
  state.typed_catalog_record_kinds = std::move(catalog_summary.typed_record_kinds);
  state.memory_accounting = DefaultMemoryManager().Snapshot();
  state.local_transaction_inventory = std::move(local_transaction_inventory);
  state.local_transaction_horizons = local_transaction_horizons;
  state.local_transaction_inventory_present = local_transaction_horizons.valid;
  state.startup_state = std::move(startup_state);
  state.startup_state_present = state.startup_state.first_filespace_uuid.valid();
  state.write_admission_fenced = read_only_open || state.startup_state.write_admission_fenced;
  state.startup_recovery_classification =
      StartupRecoveryClassificationName(state.startup_state.recovery_classification);
  state.startup_owner_token = state.startup_state.owner_token;
  if (state.startup_state_present) {
    state.engine_agent_health_present = true;
    state.engine_agent_health =
        BuildDatabaseEngineAgentHealth(state.database_uuid, phase, state.startup_state);
    state.engine_agent_health_json =
        SerializeDatabaseEngineAgentHealthJson(state.engine_agent_health, false);
    state.cache_checkpoint_present = true;
    state.cache_checkpoint = BuildPageCachePublication(state.database_uuid, phase, state.startup_state);
    state.cache_checkpoint_binary = SerializePageCacheCheckpoint(state.cache_checkpoint, false);
  }
  return state;
}

int CompareArtifactVersion(u32 left_major, u32 left_minor, u32 right_major, u32 right_minor) {
  if (left_major < right_major) return -1;
  if (left_major > right_major) return 1;
  if (left_minor < right_minor) return -1;
  if (left_minor > right_minor) return 1;
  return 0;
}

std::string ArtifactVersionDetail(const DatabaseArtifactVersionCompatibilityRequest& request) {
  return request.artifact_kind + "=" + std::to_string(request.format_major) + "." +
         std::to_string(request.format_minor) + " supported=" +
         std::to_string(request.min_supported_major) + "." +
         std::to_string(request.min_supported_minor) + ".." +
         std::to_string(request.max_supported_major) + "." +
         std::to_string(request.max_supported_minor) + " current=" +
         std::to_string(request.current_major) + "." +
         std::to_string(request.current_minor);
}

bool IsSupportedDatabaseMigrationPlan(const DatabaseArtifactVersionCompatibilityRequest& request) {
  if (request.migration_plan_id.empty()) {
    return false;
  }
  const std::string expected = request.artifact_kind + "_v" +
      std::to_string(request.format_major) + "_" + std::to_string(request.format_minor) +
      "_to_v" + std::to_string(request.current_major) + "_" +
      std::to_string(request.current_minor) + "_explicit_plan_v1";
  return request.migration_plan_id == expected;
}

DatabaseArtifactCompatibilityResult DatabaseArtifactCompatibilityOk(
    DatabaseOpenCompatibilityClass compatibility_class,
    bool migration_required,
    bool read_only_compatible = false) {
  DatabaseArtifactCompatibilityResult result;
  result.status = DatabaseLifecycleOkStatus();
  result.compatibility_class = compatibility_class;
  result.migration_required = migration_required;
  result.read_only_compatible = read_only_compatible;
  return result;
}

DatabaseArtifactCompatibilityResult DatabaseArtifactCompatibilityError(
    DatabaseOpenCompatibilityClass compatibility_class,
    std::string diagnostic_code,
    std::string message_key,
    std::string detail) {
  DatabaseArtifactCompatibilityResult result;
  result.status = DatabaseLifecycleErrorStatus();
  result.compatibility_class = compatibility_class;
  result.migration_required =
      compatibility_class == DatabaseOpenCompatibilityClass::missing_migration_plan_refused ||
      compatibility_class == DatabaseOpenCompatibilityClass::migration_required_without_plan_refused;
  result.diagnostic = MakeDatabaseLifecycleDiagnostic(result.status,
                                                      std::move(diagnostic_code),
                                                      std::move(message_key),
                                                      {},
                                                      std::move(detail));
  return result;
}

DatabaseOpenConfig ReadOnlyLifecycleOpenConfig(const DatabaseLifecycleOperationConfig& config) {
  DatabaseOpenConfig open;
  open.path = config.path;
  open.cluster_authority_available = config.cluster_authority_available;
  open.decryption_available = config.decryption_available;
  open.read_only = true;
  return open;
}

DatabaseOpenConfig ReadOnlyRepairOpenConfig(const DatabaseLifecycleRepairConfig& config) {
  DatabaseOpenConfig open;
  open.path = config.path;
  open.cluster_authority_available = config.cluster_authority_available;
  open.decryption_available = config.decryption_available;
  open.read_only = true;
  return open;
}

DatabaseLifecycleResult ClassifyReadOnlyLifecycle(const DatabaseOpenConfig& open_config,
                                                  DatabaseLifecyclePhase phase) {
  auto opened = OpenDatabaseFile(open_config);
  if (opened.ok()) {
    opened.state.phase = phase;
  }
  return opened;
}

std::string TypedUuidBytes(const TypedUuid& uuid) {
  return {reinterpret_cast<const char*>(uuid.value.bytes.data()), uuid.value.bytes.size()};
}

bool ExpectedIdentityMatches(const DatabaseLifecycleState& state,
                             const std::string& expected_database_uuid,
                             const std::string& expected_filespace_uuid) {
  return !expected_database_uuid.empty() &&
         !expected_filespace_uuid.empty() &&
         expected_database_uuid == TypedUuidBytes(state.database_uuid) &&
         expected_filespace_uuid == TypedUuidBytes(state.filespace_uuid);
}

DatabaseLifecycleResult DblcLifecycleError(std::string code,
                                           std::string message_key,
                                           const std::string& path,
                                           std::string detail = {}) {
  return LifecycleError(std::move(code), std::move(message_key), path, std::move(detail));
}

DatabaseLifecycleResult RecordStartupEvidence(const DatabaseLifecycleOperationConfig& config,
                                              DatabaseLifecyclePhase result_phase,
                                              StartupLifecycleDurablePhase durable_phase,
                                              u64 evidence_flags,
                                              bool fence_writes,
                                              bool clear_restricted_state,
                                              StartupRecoveryClassification classification,
                                              const std::string& completed_phase) {
  if (config.path.empty()) {
    return LifecycleError("SB-DB-LIFECYCLE-PATH-REQUIRED",
                          "storage.database_lifecycle.path_required");
  }

  FileDevice device;
  const auto open = device.Open(config.path, FileOpenMode::open_existing);
  if (!open.ok()) {
    return PropagateDiagnostic(open.status, open.diagnostic);
  }

  SerializedDatabaseHeader serialized{};
  const auto read_header = device.ReadAt(0, serialized.data(), serialized.size());
  if (!read_header.ok()) {
    return PropagateDiagnostic(read_header.status, read_header.diagnostic);
  }
  const auto parsed = ParseDatabaseHeader(serialized);
  if (!parsed.ok()) {
    return PropagateDiagnostic(parsed.status, parsed.diagnostic);
  }
  const bool cluster_authority_required =
      (parsed.header.compatibility_flags &
       scratchbird::storage::disk::DatabaseCompatibilityFlag::requires_cluster_authority) != 0 ||
      (parsed.header.feature_flags &
       scratchbird::storage::disk::DatabaseFeatureFlag::cluster_structures_present) != 0;
  if (cluster_authority_required && !config.cluster_authority_available) {
    return LifecycleError("SB-DB-LIFECYCLE-CLUSTER-AUTHORITY-REQUIRED",
                          "storage.database_lifecycle.cluster_authority_required",
                          config.path);
  }
  if (cluster_authority_required) {
    return LifecycleError("SB-DB-LIFECYCLE-CLUSTER-MAPPING-UNAVAILABLE",
                          "storage.database_lifecycle.cluster_mapping_unavailable",
                          config.path);
  }

  auto startup = ReadStartupStatePageBody(&device, parsed.header.page_size);
  if (!startup.ok()) {
    return PropagateDiagnostic(startup.status, startup.diagnostic);
  }
  if (!(startup.state.database_uuid.value == parsed.header.database_uuid)) {
    return LifecycleError("SB-DB-LIFECYCLE-STARTUP-DATABASE-UUID-MISMATCH",
                          "storage.database_lifecycle.startup_database_uuid_mismatch",
                          config.path);
  }

  LocalTransactionInventory local_transaction_inventory;
  LocalTransactionHorizons local_transaction_horizons;
  const auto read_txn_inventory = ReadTransactionInventoryPage(&device,
                                                              parsed.header.page_size,
                                                              &local_transaction_inventory,
                                                              &local_transaction_horizons);
  if (!read_txn_inventory.ok()) {
    return read_txn_inventory;
  }

  u64 committed_local_transaction_id = 0;
  const auto committed = CommitLifecycleTransaction(
      &device,
      parsed.header.page_size,
      &local_transaction_inventory,
      &local_transaction_horizons,
      CurrentUnixEpochMillis(),
      0,
      config.path,
      "SB-DB-LIFECYCLE-MAINTENANCE-TX-ID-INVALID",
      "storage.database_lifecycle.maintenance_transaction_id_invalid",
      &committed_local_transaction_id);
  if (!committed.ok()) {
    return committed;
  }

  startup.state.write_admission_fenced = fence_writes;
  if (clear_restricted_state && startup.state.clean_shutdown && !startup.state.startup_dirty) {
    startup.state.owner_token.clear();
  }
  startup.state.recovery_classification = classification;
  startup.state.completed_phases.push_back(completed_phase);
  startup.state = RecordStartupLifecycleEvidence(std::move(startup.state),
                                                 durable_phase,
                                                 committed_local_transaction_id,
                                                 CurrentUnixEpochMillis(),
                                                 evidence_flags);
  const auto written = WriteStartupStatePageBody(&device, startup.state);
  if (!written.ok()) {
    return PropagateDiagnostic(written.status, written.diagnostic);
  }
  const auto sync = device.Sync();
  if (!sync.ok()) {
    return PropagateDiagnostic(sync.status, sync.diagnostic);
  }
  const auto close = device.Close();
  if (!close.ok()) {
    return PropagateDiagnostic(close.status, close.diagnostic);
  }

  DatabaseOpenConfig read_back;
  read_back.path = config.path;
  read_back.cluster_authority_available = config.cluster_authority_available;
  read_back.decryption_available = config.decryption_available;
  read_back.read_only = true;
  auto result = OpenDatabaseFile(read_back);
  if (result.ok()) {
    result.state.phase = result_phase;
  }
  return result;
}

}  // namespace

// `enumeration`, when supplied, stops after the definition enumeration is
// built and reports it instead of assembling anything: the returned result
// carries the error and the source diagnostic but never records. Three input
// shapes are therefore admitted, and exactly one applies per call:
//   enumeration            - the caller is discovering the object set
//   generated_definitions  - the caller supplied a metadata seed and names;
//                            this function builds every envelope and name half
//   neither                - the caller supplied complete definitions, which
//                            must reproduce this function's own assignment
// SEARCH_KEY: SB_NATIVE_POLICY_FAMILY_SEEDS (owner direction 2026-11-04). Every
// native policy family record, built from the pack's seeds and the caller's
// identities with the values the native enrollment fixture uses, encoded and
// keyed by its own identity. `seen` holds every identity already taken; the
// family's own are added. Only database scope is supported, the evidence
// store is the primary filespace and the authorization schemas are
// sys.security: anything else refuses rather than guessing a placement.
// SB_DRIFT_NAME_CATALOG_TABLE_UNIVERSAL_UUID (owner direction 2026-11-04): "a
// UUID is the identifier, if a name is not needed, then use the uuid as text as
// a reference name, but only do that if the system needs a name for the
// object". A principal, role or group is addressed by name, and its name is the
// one its own record carries, by the same rule legacy create applies
// (CreateObjectNameFor): principal_name; role_name else role_code; group_name
// else group_code. Every other definition gets its UUID text, because the
// native name verification requires a name on every definition.
// 3b (SB_CATALOG_NO_TEXT_STEP3B): an object whose pack text was a human name
// carried in its record, removed from the record in 3b, takes that text as its
// reference name instead: the identifier profile (profile_name), the memory
// configuration (policy_name) and the policy pack (manifest policy_pack_id).
// 3a-2 (SB_CATALOG_NATIVE_SECURITY_RECORDS): the typed payload carries no name,
// so the name is taken from the attribute bag BEFORE conversion, by the same
// rule (an empty value counts as absent), and carried beside the definition.
std::optional<std::string> NativeSecurityReferenceName(const scratchbird::core::catalog::CatalogSecurityRecord& bag) {
  const auto attribute=[&](const char* key,const char* fallback)->std::optional<std::string> {
    auto value=bag.Attribute(key);
    if((!value||value->empty())&&fallback)value=bag.Attribute(fallback);
    if(!value||value->empty())return std::nullopt;
    return std::string(*value);
  };
  if(bag.kind==CatalogRecordKind::user_account)return attribute("principal_name",nullptr);
  if(bag.kind==CatalogRecordKind::role_account)return attribute("role_name","role_code");
  if(bag.kind==CatalogRecordKind::group_account)return attribute("group_name","group_code");
  return std::nullopt;
}
std::string NativeDefinitionReferenceName(const Uuid& identity,const std::optional<std::string>& reference) {
  return reference?*reference:scratchbird::core::uuid::UuidToString(identity);
}

// SEARCH_KEY: SB_CATALOG_NATIVE_SECURITY_RECORDS (commit 3a-2, owner Q61 = 1,
// Q62 = 1, Q65 = 1). The native create's one boundary adapter: the shared
// attribute-bag builders (which legacy create still uses unchanged) produce a
// CatalogSecurityRecord; this converts it once into the typed record and
// encodes it. Every text classification maps to its coding-time constant here
// and nowhere else; a value with no constant refuses (nullopt), never defaults.
// Names (principal_name, role_code/role_name, group_code/group_name) leave
// through NativeSecurityReferenceName into the names table; description and
// default_assignment are dropped (owner Q65); identity_authority must be
// "uuid" (the typed record IS UUID-identified) and is dropped. created_txn, when
// present, must equal creator_tx. Any other attribute or identity the typed
// record cannot carry refuses, except the grant-only exceptions noted below.
std::optional<std::string> NativeTypedSecurityPayload(const scratchbird::core::catalog::CatalogSecurityRecord& bag) {
  namespace c=scratchbird::core::catalog;
  std::set<std::string_view> used;
  const auto text=[&](std::string_view key)->std::optional<std::string_view> {
    if(bag.attributes.count(std::string(key)))used.insert(key);
    return bag.Attribute(key);
  };
  const auto number=[&](std::string_view key)->std::optional<u64> {
    if(bag.attributes.count(std::string(key)))used.insert(key);
    return bag.Unsigned(key);
  };
  const auto flag=[&](std::string_view key)->std::optional<bool> {
    if(bag.attributes.count(std::string(key)))used.insert(key);
    return bag.Boolean(key);
  };
  std::set<std::string_view> used_ids;
  const auto identity=[&](std::string_view key)->std::optional<Uuid> {
    const auto found=bag.identities.find(std::string(key));
    if(found==bag.identities.end())return std::nullopt;
    used_ids.insert(key);return found->second;
  };
  // Every attribute present must have been consumed with its right type: a
  // present key of the wrong type reads as absent above, so it is refused here.
  bool typed_ok=true;
  const auto require_number=[&](std::string_view key,u64& out){
    const auto v=number(key);if(!v){typed_ok=false;return;}out=*v;};
  const auto number_or=[&](std::string_view key,u64 fallback)->u64{
    if(!bag.attributes.count(std::string(key)))return fallback;
    const auto v=number(key);if(!v)typed_ok=false;return v.value_or(fallback);};
  const auto flag_or=[&](std::string_view key,bool fallback)->bool{
    if(!bag.attributes.count(std::string(key)))return fallback;
    const auto v=flag(key);if(!v)typed_ok=false;return v.value_or(fallback);};
  const auto authority=[&](std::optional<c::CatalogSecurityAuthorityClass>& out){
    if(!bag.attributes.count("authority_class"))return;
    const auto v=text("authority_class");
    using A=c::CatalogSecurityAuthorityClass;
    if(!v)typed_ok=false;
    else if(*v=="engine_owned_sysarch")out=A::engine_owned_sysarch;
    else if(*v=="l5_database")out=A::l5_database;
    else if(*v=="direct_bounded_action")out=A::direct_bounded_action;
    else if(*v=="observe_only")out=A::observe_only;
    else if(*v=="recommend_only")out=A::recommend_only;
    else if(*v=="request_action")out=A::request_action;
    else typed_ok=false;
  };
  const auto subject_kind=[&](std::string_view key,std::optional<c::CatalogSecuritySubjectKind>& out){
    if(!bag.attributes.count(std::string(key)))return;
    const auto v=text(key);
    using K=c::CatalogSecuritySubjectKind;
    if(!v)typed_ok=false;
    else if(*v=="principal")out=K::principal;
    else if(*v=="role")out=K::role;
    else if(*v=="group")out=K::group;
    else typed_ok=false;
  };
  // Dropped names and descriptions (consumed, never written).
  for(const auto key:{"role_code","role_name","group_code","group_name","principal_name","description","default_assignment"})
    if(bag.attributes.count(key)&&!text(key))typed_ok=false;
  if(bag.attributes.count("identity_authority")&&text("identity_authority")!="uuid")return std::nullopt;
  const auto primary=identity(c::CatalogSecurityPrimaryIdentityName(bag.kind));
  const auto origin=identity("origin_transaction_uuid");
  if(!primary||!origin)return std::nullopt;
  u64 creator=0;require_number("creator_tx",creator);
  if(bag.attributes.count("created_txn")&&number("created_txn")!=creator)return std::nullopt;
  const auto pack=identity("policy_pack_uuid");
  const auto common=[&](auto& r){
    r.origin_transaction_uuid={UuidKind::transaction,*origin};
    // creator_tx is the origin transaction's local id, as legacy writes it.
    r.origin_local_transaction_id=creator;r.creator_tx=creator;
    require_number("policy_generation",r.policy_generation);
    r.policy_pack_uuid=pack;
  };
  c::CatalogValueEncodeResult encoded;
  switch(bag.kind) {
    case CatalogRecordKind::user_account: {
      c::NativeSecurityPrincipal r;r.principal_uuid=*primary;common(r);
      // kind and principal_kind are one classification; both, when present, agree.
      std::optional<c::CatalogSecurityPrincipalKind> kind;
      for(const auto key:{"kind","principal_kind"}){
        if(!bag.attributes.count(key))continue;
        const auto v=text(key);
        const auto mapped=v=="user"?std::optional(c::CatalogSecurityPrincipalKind::user):
            v=="service"?std::optional(c::CatalogSecurityPrincipalKind::service):std::nullopt;
        if(!mapped||(kind&&*kind!=*mapped))return std::nullopt;
        kind=mapped;
      }
      if(!kind)return std::nullopt;
      r.principal_kind=*kind;authority(r.authority_class);
      // An absent active flag reads as active (the native readers' rule).
      r.active=flag_or("active",true);r.create_time_only=flag_or("create_time_only",false);
      r.bootstrap_principal=flag_or("bootstrap_principal",false);
      r.security_generation=number_or("security_generation",0);
      r.security_context_authority_version=number_or("security_context_authority_version",0);
      r.security_context_generation=number_or("security_context_generation",0);
      if(bag.attributes.count("credential_fingerprint")) {
        const auto fingerprint=text("credential_fingerprint");
        BootstrapCredentialFingerprintFields parsed;
        if(!fingerprint||!ParseBootstrapCredentialFingerprint(*fingerprint,&parsed))return std::nullopt;
        c::NativeSecurityCredential credential;
        credential.scheme=c::CatalogSecurityCredentialScheme::pbkdf2_sha256_v1;credential.iterations=parsed.iterations;
        const auto unhex=[](std::string_view hex,auto& out){
          if(hex.size()!=2*out.size())return false;
          const auto digit=[](char ch)->int{return ch>='0'&&ch<='9'?ch-'0':ch>='a'&&ch<='f'?10+ch-'a':-1;};
          for(std::size_t i=0;i<out.size();++i){
            const int hi=digit(hex[2*i]),lo=digit(hex[2*i+1]);if(hi<0||lo<0)return false;
            out[i]=static_cast<scratchbird::core::platform::byte>((hi<<4)|lo);
          }
          return true;
        };
        if(!unhex(parsed.salt_hex,credential.salt)||!unhex(parsed.verifier_hex,credential.verifier))return std::nullopt;
        r.credential=credential;
        // SB_AGENT_PASSWORD_SEED (Q274): the seed, 32 hex digits, with the credential.
        if(bag.attributes.count("password_seed")) {
          const auto seed_hex=text("password_seed");
          std::array<scratchbird::core::platform::byte,16> seed{};
          if(!seed_hex||!unhex(*seed_hex,seed))return std::nullopt;
          r.password_seed=seed;
        }
      }
      if(!typed_ok)return std::nullopt;
      encoded=c::EncodeNativeSecurityPrincipal(r);break;
    }
    case CatalogRecordKind::role_account: {
      c::NativeSecurityRole r;r.role_uuid=*primary;common(r);authority(r.authority_class);
      r.engine_owned=flag_or("engine_owned",false);r.immutable=flag_or("immutable",false);
      r.active=flag_or("active",true);r.loaded_at_database_create=flag_or("loaded_at_database_create",false);
      r.create_time_only=flag_or("create_time_only",false);
      r.security_context_authority_version=number_or("security_context_authority_version",0);
      r.security_context_generation=number_or("security_context_generation",0);
      if(!typed_ok)return std::nullopt;
      encoded=c::EncodeNativeSecurityRole(r);break;
    }
    case CatalogRecordKind::group_account: {
      c::NativeSecurityGroup r;r.group_uuid=*primary;common(r);
      r.engine_owned=flag_or("engine_owned",false);r.loaded_at_database_create=flag_or("loaded_at_database_create",false);
      if(!typed_ok)return std::nullopt;
      encoded=c::EncodeNativeSecurityGroup(r);break;
    }
    case CatalogRecordKind::grant_record: {
      c::NativeSecurityGrant r;r.grant_uuid=*primary;common(r);
      using G=c::CatalogSecurityGrantClass;
      const auto cls=text("grant_class");
      if(cls=="privilege")r.grant_class=G::privilege;
      else if(cls=="role_membership")r.grant_class=G::role_membership;
      else if(cls=="group_membership")r.grant_class=G::group_membership;
      else if(cls=="agent_principal_binding")r.grant_class=G::agent_principal_binding;
      else return std::nullopt;
      r.subject_uuid=identity("subject_uuid");r.member_uuid=identity("member_uuid");r.parent_uuid=identity("parent_uuid");
      r.target_uuid=identity("target_uuid");r.principal_uuid=identity("principal_uuid");r.role_uuid=identity("role_uuid");
      // A membership names itself: the bag repeats the primary as membership_uuid,
      // which the typed record forbids. Equal is omitted; different refuses.
      if(const auto membership=identity("membership_uuid");membership&&*membership!=*primary)return std::nullopt;
      subject_kind("subject_kind",r.subject_kind);subject_kind("member_kind",r.member_kind);
      subject_kind("parent_kind",r.parent_kind);
      if(bag.attributes.count("effect")){
        const auto v=text("effect");
        if(v=="allow")r.effect=c::CatalogSecurityEffect::allow;
        else if(v=="deny")r.effect=c::CatalogSecurityEffect::deny;
        else return std::nullopt;
      }
      if(bag.attributes.count("right")){
        const auto v=text("right");
        const auto right=v?c::CatalogSecurityRightForTag(*v):std::nullopt;
        if(!right)return std::nullopt;
        r.right=*right;
      }
      r.security_generation=number_or("security_generation",0);
      // Grant-only exceptions (3a-2 judgment, reported): the typed grant has no
      // state or context-version fields. The shared builders still stamp them
      // on grants (an always-true active, create_time_only, the context
      // version/generation, and the import provenance flags), and no native
      // reader consults them on a grant; they are consumed and dropped. A grant
      // marked inactive cannot be represented, so it refuses.
      if(bag.attributes.count("active")&&flag("active")!=true)return std::nullopt;
      for(const auto key:{"create_time_only","engine_owned","loaded_at_database_create"})
        if(bag.attributes.count(key)&&!flag(key))return std::nullopt;
      for(const auto key:{"security_context_authority_version","security_context_generation"})
        if(bag.attributes.count(key)&&!number(key))return std::nullopt;
      if(!typed_ok)return std::nullopt;
      encoded=c::EncodeNativeSecurityGrant(r);break;
    }
    default:return std::nullopt;
  }
  // Refuse anything the typed record could not carry.
  for(const auto& [key,value]:bag.attributes)if(!used.count(key))return std::nullopt;
  for(const auto& [key,value]:bag.identities)if(!used_ids.count(key))return std::nullopt;
  if(!encoded.ok())return std::nullopt;
  return std::string(encoded.bytes.begin(),encoded.bytes.end());
}

// The evidence policy body (version 1, with its two string sets) was the
// largest family record; this keeps that ceiling for every family encode.
constexpr std::size_t kNativePolicyFamilyBackingBytes=17280;
struct NativePolicyFamilyDefinition {
  Uuid identity;
  CatalogRecordKind kind;
  scratchbird::core::catalog::CatalogObjectSubtype subtype;
  std::string payload;
  // 3b (SB_CATALOG_NO_TEXT_STEP3B): a name the pack gives the object, which
  // its record no longer carries; it becomes the object's reference name.
  std::optional<std::string> reference_name{};
};
struct NativePolicyFamilyBuild {
  std::vector<NativePolicyFamilyDefinition> definitions;
  // Identities that are not definitions: descriptor versions, collision groups.
  std::vector<Uuid> other_identities;
  std::vector<std::pair<scratchbird::core::catalog::BootstrapPolicyArea,Uuid>> bindings;
};
// SEARCH_KEY: SB_NATIVE_CREATE_PRINCIPAL_NAME_COLLISION (owner Q152 = 1,
// Q153 = 1, 2026-11-14). The one conversion of a pack identifier-profile
// seed into the profile record the create writes; the policy family assembly
// below and the pre-plan principal-name collision check both use it, so the
// check derives keys under exactly the profile the name rows are written
// under. Generation 1, origin the construction transaction.
static scratchbird::core::catalog::CatalogIdentifierResolutionProfile NativeIdentifierProfileFromSeed(
    const NativeIdentifierProfileSeed& seed,const Uuid& profile_uuid,const Uuid& database_uuid,
    const TypedUuid& origin_transaction) {
  scratchbird::core::catalog::CatalogIdentifierResolutionProfile p;p.profile_uuid=profile_uuid;p.database_uuid=database_uuid;
  p.generation=1;p.escape_rule=seed.escape_rule;p.comparison_mode=seed.comparison_mode;
  p.storage_display_mode=seed.storage_display_mode;p.reserved_word_behavior=seed.reserved_word_behavior;
  p.length_unit=seed.length_unit;p.dialect_mode_flags=seed.dialect_mode_flags;
  // Q127 = 3 (SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE): the pack's maximum.
  // (Was: never set, so every native profile carried 0, no limit.)
  p.maximum_identifier_length=seed.maximum_identifier_length;
  // SB_CATALOG_IDENTIFIER_CASE_FOLD (owner Q177, Q180-Q183, 2026-11-14): the
  // pack's quote styles, fold and quoted-case rule. (Was: never set, so the
  // profile admitted no quote style, folded nothing and carried
  // quoted_preserves_case false.)
  p.quote_styles=seed.quote_styles;p.unquoted_fold_mode=seed.unquoted_fold_mode;
  p.quoted_preserves_case=seed.quoted_preserves_case;
  p.origin_transaction_uuid=origin_transaction;p.origin_local_transaction_id=kBootstrapCatalogTransactionId;
  return p;
}

NativeInitialPolicyError BuildNativePolicyFamilyDefinitions(
    const NativePolicyFamilySeeds& s,const NativeInitialPolicyFamilyIdentities& ids,const Uuid& database_uuid,
    const TypedUuid& tx,const Uuid& authority_owner_uuid,std::set<Uuid>& seen,NativePolicyFamilyBuild* out) {
  namespace c=scratchbird::core::catalog;
  using E=NativeInitialPolicyError;
  if(ids.verification_descriptors.size()!=s.verification_descriptors.size()||
      ids.transaction_descriptors.size()!=s.transaction_descriptors.size()||
      ids.collision_descriptors.size()!=s.collision_policies.size()||
      ids.verification_bodies.size()!=s.verification_bodies.size()||ids.evidence_bodies.size()!=s.evidence_bodies.size()||
      ids.authorization_bodies.size()!=s.authorization_bodies.size()||ids.transaction_bodies.size()!=s.transaction_bodies.size()||
      ids.lock_bodies.size()!=s.lock_bodies.size()||ids.isolation_profiles.size()!=s.isolation_profiles.size()||
      ids.management_profiles.size()!=s.management_profiles.size()||
      ids.management_descriptors.size()!=s.management_descriptors.size()||
      ids.identifier_profiles.size()!=s.identifier_profiles.size()||ids.dialect_profiles.size()!=s.dialect_profiles.size()||
      ids.collision_groups.size()!=s.collision_groups.size()||ids.collision_bodies.size()!=s.collision_policies.size()||
      // One collision policy: the generated names carry exactly one.
      s.collision_policies.size()!=1||s.collision_groups.size()>c::kCatalogNamingCollisionMaximumBindings||
      !IsEngineIdentityUuid(ids.primary_filespace_uuid)||!IsEngineIdentityUuid(ids.security_schema_uuid))
    return E::invalid_request;
  std::vector<Uuid> issued;
  for(const auto* list:{&ids.verification_descriptors,&ids.transaction_descriptors,&ids.collision_descriptors})
    for(const auto& d:*list){issued.push_back(d.policy_uuid);issued.push_back(d.version_uuid);out->other_identities.push_back(d.version_uuid);}
  for(const auto* list:{&ids.verification_bodies,&ids.evidence_bodies,&ids.authorization_bodies,&ids.transaction_bodies,
      &ids.lock_bodies,&ids.isolation_profiles,&ids.management_profiles,&ids.management_descriptors,
      &ids.identifier_profiles,&ids.dialect_profiles,&ids.collision_groups,&ids.collision_bodies})
    issued.insert(issued.end(),list->begin(),list->end());
  out->other_identities.insert(out->other_identities.end(),ids.collision_groups.begin(),ids.collision_groups.end());
  for(const auto& id:issued) {
    if(!IsEngineIdentityUuid(id))return E::invalid_request;
    if(id==ids.primary_filespace_uuid||id==ids.security_schema_uuid||!seen.insert(id).second)return E::duplicate_identity;
  }
  // Keys are one namespace across the four files (the loader refuses a reuse).
  std::map<std::string_view,Uuid> uuid_of;
  const auto key=[&](const auto& seeds,const auto& identities,auto identity) {
    for(std::size_t i=0;i<seeds.size();++i)uuid_of.emplace(seeds[i].key,identity(identities[i]));
  };
  const auto self=[](const Uuid& id){return id;};
  const auto policy=[](const NativePolicyFamilyDescriptorIdentity& id){return id.policy_uuid;};
  key(s.verification_descriptors,ids.verification_descriptors,policy);
  key(s.transaction_descriptors,ids.transaction_descriptors,policy);
  key(s.collision_policies,ids.collision_descriptors,policy);
  key(s.verification_bodies,ids.verification_bodies,self);key(s.evidence_bodies,ids.evidence_bodies,self);
  key(s.authorization_bodies,ids.authorization_bodies,self);key(s.transaction_bodies,ids.transaction_bodies,self);
  key(s.lock_bodies,ids.lock_bodies,self);key(s.isolation_profiles,ids.isolation_profiles,self);
  key(s.management_descriptors,ids.management_descriptors,self);key(s.identifier_profiles,ids.identifier_profiles,self);
  key(s.dialect_profiles,ids.dialect_profiles,self);key(s.collision_groups,ids.collision_groups,self);
  bool resolved=true;
  const auto ref=[&](std::string_view name)->Uuid {
    const auto found=uuid_of.find(name);
    if(found==uuid_of.end()){resolved=false;return {};}
    return found->second;
  };
  // 3b: one shared backing for every family encode below, sized for the
  // largest family record rather than borrowed from one family's limit.
  std::vector<scratchbird::core::platform::byte> backing(kNativePolicyFamilyBackingBytes);
  const auto emit=[&](const Uuid& id,CatalogRecordKind kind,scratchbird::core::catalog::CatalogObjectSubtype subtype,const c::CatalogValueEncodeIntoResult& encoded,
      std::optional<std::string> reference_name=std::nullopt) {
    if(!resolved||!encoded.ok())return false;
    out->definitions.push_back({id,kind,subtype,std::string(encoded.bytes.begin(),encoded.bytes.end()),std::move(reference_name)});
    return true;
  };
  const auto origin=[&](auto& record) {
    record.origin_transaction_uuid=record.creating_transaction_uuid=tx;
    record.origin_local_transaction_id=record.creating_local_transaction_id=kBootstrapCatalogTransactionId;
  };
  const auto descriptor=[&](const Uuid& id,const Uuid& version,c::CatalogPolicyClass policy_class,c::CatalogPolicyScope scope,
      const Uuid& body,u64 precedence,u64 enforcement,std::optional<c::CatalogPolicyDefault> decision,
      std::string_view evidence,u64 invalidation) {
    if(scope!=c::CatalogPolicyScope::database||precedence>0xffff||(enforcement&~c::kCatalogPolicyEnforcementMask)||
        invalidation>c::kCatalogPolicyInvalidationMask)return false;
    c::CatalogPolicyDescriptor d;
    d.policy_uuid=id;d.policy_version_uuid=version;d.database_uuid=database_uuid;
    d.body_uuid=body;d.body_generation=d.generation=1;d.policy_class=policy_class;
    d.origin_transaction_uuid=d.creating_transaction_uuid=tx;
    d.origin_local_transaction_id=d.creating_transaction_number=kBootstrapCatalogTransactionId;
    d.scope=scope;d.scope_uuid=database_uuid;d.authority_owner_uuid=authority_owner_uuid;
    d.precedence_rank=static_cast<scratchbird::core::platform::u16>(precedence);d.enforcement_points=enforcement;
    if(decision)d.default_decision=*decision;
    if(!evidence.empty())d.evidence_profile_uuid=ref(evidence);
    d.cache_invalidation_mask=invalidation;
    return emit(id,CatalogRecordKind::policy,c::CatalogObjectSubtype::policy_descriptor,c::EncodeCatalogPolicyDescriptorInto(d,backing));
  };
  for(const auto* family:{&s.verification_descriptors,&s.transaction_descriptors}) {
    const auto& identities=family==&s.verification_descriptors?ids.verification_descriptors:ids.transaction_descriptors;
    for(std::size_t i=0;i<family->size();++i) {
      const auto& seed=(*family)[i];
      if(!descriptor(identities[i].policy_uuid,identities[i].version_uuid,seed.policy_class,seed.scope,ref(seed.body),
            seed.precedence_rank,seed.enforcement_points,seed.default_decision,seed.evidence_profile,seed.cache_invalidation_mask))
        return E::invalid_definition;
    }
  }
  for(std::size_t i=0;i<s.verification_bodies.size();++i) {
    const auto& seed=s.verification_bodies[i];
    c::CatalogVerificationPolicyBody b;b.body_uuid=ids.verification_bodies[i];b.database_uuid=database_uuid;b.generation=1;
    b.role=seed.role;b.verification_class_mask=seed.verification_class_mask;b.authority_class_mask=seed.authority_class_mask;
    b.verification_level_mask=seed.verification_level_mask;b.maximum_scan_pages=seed.maximum_scan_pages;
    b.maximum_work_bytes=seed.maximum_work_bytes;b.maximum_findings=seed.maximum_findings;
    b.evidence_policy_uuid=ref(seed.evidence_policy);
    if(!seed.access_policy.empty())b.access_policy_uuid=ref(seed.access_policy);
    if(seed.mark_salvaged_output)b.flags|=c::kVerificationPolicyMarkSalvagedOutput;
    origin(b);
    if(!emit(b.body_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::verification_policy_body,c::EncodeCatalogVerificationPolicyInto(b,backing)))
      return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.evidence_bodies.size();++i) {
    const auto& seed=s.evidence_bodies[i];
    c::CatalogEvidencePolicyBody b;b.body_uuid=ids.evidence_bodies[i];b.database_uuid=database_uuid;b.generation=1;
    if(seed.storage_filespace!="primary")return E::invalid_definition;
    b.required_evidence_classes=seed.required_evidence_classes;
    b.storage_filespace_uuid=ids.primary_filespace_uuid;
    b.maximum_record_bytes=seed.maximum_record_bytes;b.maximum_batch_bytes=seed.maximum_batch_bytes;
    origin(b);
    if(!emit(b.body_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::evidence_policy_body,c::EncodeCatalogEvidencePolicyInto(b,backing)))
      return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.authorization_bodies.size();++i) {
    const auto& seed=s.authorization_bodies[i];
    if(seed.schema!=kLocalSysSecuritySchemaPath)return E::invalid_definition;
    c::CatalogAuthorizationPolicyBody b;b.body_uuid=ids.authorization_bodies[i];b.database_uuid=database_uuid;b.generation=1;
    b.user_schema_uuid=b.role_schema_uuid=b.group_schema_uuid=b.grant_schema_uuid=
        b.row_policy_schema_uuid=b.column_policy_schema_uuid=ids.security_schema_uuid;
    b.maximum_records=seed.maximum_records;b.maximum_membership_depth=seed.maximum_membership_depth;
    b.maximum_work=seed.maximum_work;
    origin(b);
    if(!emit(b.body_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::authorization_policy_body,c::EncodeCatalogAuthorizationPolicyInto(b,backing)))
      return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.transaction_bodies.size();++i) {
    const auto& seed=s.transaction_bodies[i];
    c::CatalogTransactionPolicyBody b;b.body_uuid=ids.transaction_bodies[i];b.database_uuid=database_uuid;b.generation=1;
    if(seed.allowed_isolation_profiles.size()>b.allowed_isolation_profiles.size())return E::invalid_definition;
    b.default_isolation_profile_uuid=ref(seed.default_isolation_profile);
    b.startup_isolation_profile_uuid=ref(seed.startup_isolation_profile);
    for(const auto& allowed:seed.allowed_isolation_profiles)
      b.allowed_isolation_profiles[b.allowed_isolation_profile_count++]=ref(allowed);
    b.read_mode_mask=seed.read_mode_mask;b.maximum_transaction_microseconds=seed.maximum_transaction_microseconds;
    b.maximum_snapshot_microseconds=seed.maximum_snapshot_microseconds;
    b.maximum_active_transactions=seed.maximum_active_transactions;
    b.lock_policy_uuid=ref(seed.lock_policy);b.evidence_policy_uuid=ref(seed.evidence_policy);
    origin(b);
    if(!emit(b.body_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::transaction_policy_body,c::EncodeCatalogTransactionPolicyInto(b,backing)))
      return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.lock_bodies.size();++i) {
    const auto& seed=s.lock_bodies[i];
    c::CatalogLockPolicyBody b;b.body_uuid=ids.lock_bodies[i];b.database_uuid=database_uuid;b.generation=1;
    b.fairness_threshold_microseconds=seed.fairness_threshold_microseconds;b.maximum_locks=seed.maximum_locks;
    b.maximum_lock_memory_bytes=seed.maximum_lock_memory_bytes;b.maximum_graph_nodes=seed.maximum_graph_nodes;
    b.maximum_graph_edges=seed.maximum_graph_edges;b.maximum_deadlock_work=seed.maximum_deadlock_work;
    b.deadlock_detection_interval_microseconds=seed.deadlock_detection_interval_microseconds;
    b.evidence_policy_uuid=ref(seed.evidence_policy);
    origin(b);
    if(!emit(b.body_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::lock_policy_body,c::EncodeCatalogLockPolicyInto(b,backing)))
      return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.isolation_profiles.size();++i) {
    const auto& seed=s.isolation_profiles[i];
    c::CatalogIsolationProfile b;b.profile_uuid=ids.isolation_profiles[i];b.database_uuid=database_uuid;b.generation=1;
    b.profile_kind=seed.profile_kind;b.snapshot_construction_point=seed.snapshot_construction_point;
    b.snapshot_refresh_mask=seed.snapshot_refresh_mask;b.write_conflict_detection_mask=seed.write_conflict_detection_mask;
    b.metadata_visibility=seed.metadata_visibility;
    b.wait_policy_uuid=ref(seed.wait_policy);b.deadlock_policy_uuid=ref(seed.deadlock_policy);
    origin(b);
    if(!emit(b.profile_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::isolation_profile,c::EncodeCatalogIsolationProfileInto(b,backing)))
      return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.management_profiles.size();++i) {
    c::CatalogManagementProfile p;p.profile_uuid=ids.management_profiles[i];p.database_uuid=database_uuid;p.generation=1;
    p.code=s.management_profiles[i];origin(p);
    if(!emit(p.profile_uuid,CatalogRecordKind::management_operation,c::CatalogObjectSubtype::management_profile,
          c::EncodeCatalogManagementProfileInto(p,backing)))return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.management_descriptors.size();++i) {
    const auto& seed=s.management_descriptors[i];
    c::CatalogManagementOperationDescriptor d;d.descriptor_uuid=ids.management_descriptors[i];d.database_uuid=database_uuid;
    d.generation=1;d.code=seed.code;d.flags=seed.flags;
    // Every cataloged profile, in profile-code order (the descriptor's contract).
    if(seed.profiles.size()!=d.profiles.size())return E::invalid_definition;
    for(std::size_t n=0;n<seed.profiles.size();++n) {
      const auto found=std::find(s.management_profiles.begin(),s.management_profiles.end(),seed.profiles[n]);
      if(found==s.management_profiles.end())return E::invalid_definition;
      d.profiles[n]=ids.management_profiles[static_cast<std::size_t>(found-s.management_profiles.begin())];
    }
    origin(d);
    if(!emit(d.descriptor_uuid,CatalogRecordKind::management_operation,c::CatalogObjectSubtype::management_descriptor,
          c::EncodeCatalogManagementDescriptorInto(d,backing)))return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.identifier_profiles.size();++i) {
    const auto& seed=s.identifier_profiles[i];
    // Q152/Q153 (SB_NATIVE_CREATE_PRINCIPAL_NAME_COLLISION): the seed's values
    // are copied by NativeIdentifierProfileFromSeed, shared with the
    // pre-plan principal-name collision check. (Was: the same assignments
    // inline here; the Q127 maximum is among them.)
    const auto p=NativeIdentifierProfileFromSeed(seed,ids.identifier_profiles[i],database_uuid,tx);
    // 3b: the pack's profile_name is the profile's reference name, not record data.
    if(!emit(p.profile_uuid,CatalogRecordKind::config_profile,c::CatalogObjectSubtype::identifier_resolution_profile,
          c::EncodeCatalogIdentifierProfileInto(p,backing),seed.profile_name))return E::invalid_definition;
  }
  for(std::size_t i=0;i<s.dialect_profiles.size();++i) {
    c::CatalogNamingDialectProfile p;p.profile_uuid=ids.dialect_profiles[i];p.database_uuid=database_uuid;
    p.identifier_profile_uuid=ref(s.dialect_profiles[i].identifier_profile);
    p.generation=p.identifier_profile_generation=1;origin(p);
    if(!emit(p.profile_uuid,CatalogRecordKind::config_profile,c::CatalogObjectSubtype::naming_dialect_profile,
          c::EncodeCatalogNamingDialectProfileInto(p,backing)))return E::invalid_definition;
  }
  {
    const auto& seed=s.collision_policies[0];
    c::CatalogNamingCollisionPolicyBody b;b.body_uuid=ids.collision_bodies[0];b.database_uuid=database_uuid;b.generation=1;
    origin(b);
    for(std::size_t i=0;i<s.collision_groups.size();++i)
      b.groups[b.group_count++]={ids.collision_groups[i],s.collision_groups[i].language_lane,s.collision_groups[i].key_lane};
    const auto group=ref(seed.record_kind_group);
    const auto kinds=c::BuiltinCatalogRecordDescriptorViews();
    if(!seed.all_built_in_record_kinds||kinds.size()>b.classes.size())return E::invalid_definition;
    for(const auto& kind:kinds)b.classes[b.class_count++]={kind.kind,group};
    std::sort(b.classes.begin(),b.classes.begin()+static_cast<std::ptrdiff_t>(b.class_count),[](const auto& x,const auto& y){
      return static_cast<scratchbird::core::platform::u16>(x.kind)<static_cast<scratchbird::core::platform::u16>(y.kind);});
    if(!emit(b.body_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::naming_collision_policy_body,
          c::EncodeCatalogNamingCollisionPolicyInto(b,backing)))return E::invalid_definition;
    // A collision descriptor governs catalog metadata: its class is fixed.
    if(!descriptor(ids.collision_descriptors[0].policy_uuid,ids.collision_descriptors[0].version_uuid,
          c::CatalogPolicyClass::metadata,seed.scope,b.body_uuid,seed.precedence_rank,seed.enforcement_points,
          std::nullopt,{},0))return E::invalid_definition;
  }
  for(const auto& binding:s.profile_bindings)out->bindings.emplace_back(binding.policy_profile_area,ref(binding.resource_definition));
  return resolved?E::none:E::invalid_definition;
}

static NativeInitialPolicyResult AssembleNativeInitialPolicyRecordsImpl(
    const NativeInitialPolicyRequest& request,
    std::optional<std::span<const NativeInitialMembershipIdentity>> security_memberships,
    const std::optional<NativeInitialBootstrapIdentity>& bootstrap,
    const std::optional<NativeInitialLocalServiceIdentity>& service,
    std::span<const NativeInitialAgentIdentity> agents,
    const std::optional<NativeInitialPolicyFamilyIdentities>& policy_families,
    NativeInitialDefinitionEnumerationResult* enumeration=nullptr) noexcept {
  namespace c=scratchbird::core::catalog;
  using E=NativeInitialPolicyError;
  const auto fail=[](E error,c::CatalogNamedCreationError names=c::CatalogNamedCreationError::none) {
    NativeInitialPolicyResult result;result.error=error;result.name_error=names;return result;
  };
  // The caller's definitions are authority only on the third shape above. On
  // the other two this function owns the enumeration, so every validator that
  // measures the caller's list against it is skipped rather than relaxed.
  const bool caller_definitions=!enumeration&&!request.generated_definitions;
  try {
    if(!IsEngineIdentityUuid(request.database_uuid)||!IsEngineIdentityUuid(request.memory_configuration_uuid)||
        request.construction_transaction.kind!=UuidKind::transaction||
        !IsEngineIdentityUuid(request.construction_transaction.value)||
        request.database_uuid==request.construction_transaction.value||
        request.memory_configuration_uuid==request.database_uuid||
        request.memory_configuration_uuid==request.construction_transaction.value||
        request.policy_seed_pack_root.empty()||!request.policy_seed_pack_root.data()||
        request.policy_seed_pack_root.find('\0')!=std::string_view::npos||
        !c::IsKnownCatalogLanguage(request.database_default_language)||
        // A supplied list and a generated one are mutually exclusive: one
        // authority per request, never a merge of two. Enumeration consults
        // neither, so it is not measured against either.
        (caller_definitions&&(request.definitions.empty()||!request.definitions.data()))||
        (request.generated_definitions&&!request.definitions.empty())||
        (security_memberships && ((caller_definitions&&security_memberships->size()>request.definitions.size())||
          (!security_memberships->empty()&&!security_memberships->data()))))
      return fail(E::invalid_request);
    if(!request.limits.maximum_records||!request.limits.maximum_encoded_bytes||
        (caller_definitions&&request.definitions.size()>request.limits.maximum_records/3))
      return fail(E::resource_exhausted);
    if(bootstrap) {
      const auto& b=*bootstrap;
      if(!security_memberships || !IsEngineIdentityUuid(b.principal_uuid)||!IsEngineIdentityUuid(b.membership_uuid)||
          !b.principal_name.data()||!b.credential_fingerprint.data()||b.credential_fingerprint.size()>256||
          // Q135: character rule only; the length is the profile's (below).
          !IsSafeBootstrapPrincipalNameCharacters(b.principal_name)||!ParseBootstrapCredentialFingerprint(b.credential_fingerprint))
        return fail(E::invalid_request);
      if(b.principal_uuid==b.membership_uuid)return fail(E::duplicate_identity);
      for(const auto& id:{b.principal_uuid,b.membership_uuid,kCanonicalSysarchRoleIdentity})
        if(id==request.database_uuid||id==request.memory_configuration_uuid||id==request.construction_transaction.value||
            (id==kCanonicalSysarchRoleIdentity&&(id==b.principal_uuid||id==b.membership_uuid)))
          return fail(E::duplicate_identity);
    }
    if(service) {
      const auto& s=*service;
      if(!bootstrap||!security_memberships||!s.principal_name.data()||!s.credential_fingerprint.data()||
          s.credential_fingerprint.size()>256||!IsSafeBootstrapPrincipalNameCharacters(s.principal_name)||  // Q135
          !ParseBootstrapCredentialFingerprint(s.credential_fingerprint))return fail(E::invalid_request);
      const std::array<Uuid,11> ids{s.principal_uuid,s.runtime_binding_uuid,s.credential_reference_uuid,
          s.provider_uuid,s.policy_uuid,s.grant_uuids[0],s.grant_uuids[1],s.grant_uuids[2],s.grant_uuids[3],s.grant_uuids[4],
          s.l5_membership_uuid};
      for(std::size_t i=0;i<ids.size();++i) {
        if(!IsEngineIdentityUuid(ids[i]))return fail(E::invalid_request);
        for(std::size_t j=0;j<i;++j)if(ids[i]==ids[j])return fail(E::duplicate_identity);
        for(const auto& reserved:{request.database_uuid,request.memory_configuration_uuid,request.construction_transaction.value,
            bootstrap->principal_uuid,bootstrap->membership_uuid,kCanonicalSysarchRoleIdentity})
          if(ids[i]==reserved)return fail(E::duplicate_identity);
      }
      const auto equal_name=[](std::string_view a,std::string_view b) {
        if(a.size()!=b.size())return false;
        for(std::size_t i=0;i<a.size();++i) {
          const auto lower=[](unsigned char ch){return ch>='A'&&ch<='Z'?ch+('a'-'A'):ch;};
          if(lower(a[i])!=lower(b[i]))return false;
        }
        return true;
      };
      // SB_ENGINE_NAME_BYTES_EXACT at create (owner 2026-12-18, Q2 = 1): the bootstrap and service principal names are
      // compared as bytes; a case variant is the parser's same-name rule, checked at the tool layer against the planned
      // names (SB_PARSER_PLANNED_CREATE_NAMES). The reserved ROOT comparison is unchanged (open question, see notes).
      // OLD: if(equal_name(s.principal_name,bootstrap->principal_name)||equal_name(s.principal_name,"ROOT"))
      // Was (2026-12-18): if(s.principal_name==bootstrap->principal_name||equal_name(s.principal_name,"ROOT"))
      // SB_CREATE_RESERVED_ROOT_NAME (owner 2026-12-19, C = 1): the reserved ROOT comparison is byte-exact too; "ROOT" is in
      // the planned names (origin reserved_service_principal_name), so the parser's rule refuses root / Root before the create
      // is sent. equal_name has no caller left; it is kept, unused, beside the rule it implemented.
      (void)equal_name;
      if(s.principal_name==bootstrap->principal_name||s.principal_name=="ROOT")
        return fail(E::duplicate_identity);
    }
    u64 proposed_records=0;
    if(caller_definitions)for(const auto& input:request.definitions) {
      if(!input.definition||!input.definition->record.payload.empty())return fail(E::invalid_definition);
      if(!input.vector_metadata||!input.vector||input.entries.empty()||!input.entries.data())return fail(E::invalid_names);
      if(request.limits.maximum_records-proposed_records<2||
          input.entries.size()>request.limits.maximum_records-proposed_records-2)return fail(E::resource_exhausted);
      proposed_records+=2+input.entries.size();
      for(const auto& entry:input.entries)if(!entry.metadata||!entry.entry)return fail(E::invalid_names);
    }
    std::map<std::pair<Uuid,Uuid>,Uuid> membership_identities;
    if(security_memberships)for(const auto& binding:*security_memberships) {
      if(!IsEngineIdentityUuid(binding.membership_uuid)||!IsEngineIdentityUuid(binding.member_uuid)||
          !IsEngineIdentityUuid(binding.parent_uuid)||binding.member_uuid==binding.parent_uuid)
        return fail(E::invalid_definition);
      if(!membership_identities.emplace(std::make_pair(binding.member_uuid,binding.parent_uuid),binding.membership_uuid).second)
        return fail(E::duplicate_identity);
    }
    const auto loaded=LoadSelectedPolicySeedPack(std::string(request.policy_seed_pack_root));
    if(!loaded.ok()) {
      auto result=fail(E::source_invalid);result.source_diagnostic=loaded.diagnostic;return result;
    }
    const auto& pack=loaded.pack;
    const auto security_count=security_memberships ?
        pack.roles.size()+pack.groups.size()+pack.memberships.size()+pack.grants.size():0;
    // SEARCH_KEY: SB_NATIVE_CREATE_AGENT_PRINCIPALS. A database with L5 must
    // carry every agent type's principal and rights; a partial set refuses.
    const auto agent_authority_for=[&](std::string_view type)->const PolicyAgentAuthoritySeed* {
      for(const auto& candidate:pack.agent_authority)if(candidate.agent_type_id==type)return &candidate;
      return nullptr;
    };
    std::size_t agent_rows=0;
    if(service&&!pack.agent_types.empty()&&agents.empty())return fail(E::invalid_request);
    if(!agents.empty()) {
      if(!service||!bootstrap||!security_memberships||agents.size()!=pack.agent_types.size()||!agents.data())
        return fail(E::invalid_request);
      std::set<Uuid> seen{request.database_uuid,request.memory_configuration_uuid,request.construction_transaction.value,
          bootstrap->principal_uuid,bootstrap->membership_uuid,kCanonicalSysarchRoleIdentity,
          service->principal_uuid,service->runtime_binding_uuid,service->credential_reference_uuid,
          service->provider_uuid,service->policy_uuid,service->l5_membership_uuid};
      for(const auto& id:service->grant_uuids)seen.insert(id);
      const auto fresh=[&](const Uuid& id){return IsEngineIdentityUuid(id)&&seen.insert(id).second;};
      for(std::size_t i=0;i<agents.size();++i) {
        const auto& agent=agents[i];
        const auto* authority=agent_authority_for(pack.agent_types[i].agent_type_id);
        const std::size_t rights=authority?authority->rights.size():0;
        const bool linked=!agent.policy_uuid.is_nil()||!agent.link_uuid.is_nil();
        if(agent.agent_type_id!=pack.agent_types[i].agent_type_id||agent.grant_uuids.size()!=rights||
            (linked&&(!IsEngineIdentityUuid(agent.policy_uuid)||!IsEngineIdentityUuid(agent.link_uuid))))
          return fail(E::invalid_request);
        if(!fresh(agent.principal_uuid)||!fresh(agent.membership_uuid)||(linked&&!fresh(agent.link_uuid)))
          return fail(E::duplicate_identity);
        for(const auto& grant:agent.grant_uuids)if(!fresh(grant))return fail(E::duplicate_identity);
        agent_rows+=2+rights+(linked?1:0);
      }
    }
    // The exact-count validator exists because a caller-supplied list can
    // disagree with the enumeration. It cannot disagree when one side produces
    // both, so it is unreachable on the generating and enumeration paths.
    // SB_NATIVE_POLICY_FAMILY_SEEDS: one definition per family object.
    std::size_t family_rows=0;
    if(policy_families&&pack.native_families) {
      const auto& f=*pack.native_families;
      family_rows=f.verification_descriptors.size()+f.transaction_descriptors.size()+2*f.collision_policies.size()+
          f.verification_bodies.size()+f.evidence_bodies.size()+f.authorization_bodies.size()+f.transaction_bodies.size()+
          f.lock_bodies.size()+f.isolation_profiles.size()+f.management_profiles.size()+f.management_descriptors.size()+
          f.identifier_profiles.size()+f.dialect_profiles.size();
    }
    if(!pack.image.active||!pack.memory_configuration||
        (caller_definitions&&
          request.definitions.size()!=2+pack.providers.size()+pack.profiles.size()+security_count+(bootstrap?3:0)+(service?8:0)+
              agent_rows+family_rows)||
        (security_memberships && security_memberships->size()!=pack.memberships.size()))return fail(E::invalid_definition);
    if(bootstrap)for(const auto& role:pack.roles)
      if(role.role_uuid==kCanonicalSysarchRoleIdentity||role.role_code=="ROLE_SYSARCH") {
        auto refused=fail(E::source_invalid);
        const auto diagnostic=LifecycleError("SB-DB-BOOTSTRAP-SECURITY-SYSARCH-DUPLICATE",
            "storage.database_lifecycle.bootstrap_security_sysarch_duplicate",{},role.role_code);
        refused.source_diagnostic=diagnostic.diagnostic;return refused;
      }
    if(service) {
      const auto& s=*service;
      const auto provider=std::find_if(pack.providers.begin(),pack.providers.end(),[&](const auto& p){return p.provider_uuid==s.provider_uuid;});
      const auto policy=std::find_if(pack.profiles.begin(),pack.profiles.end(),[&](const auto& p){return p.profile_uuid==s.policy_uuid;});
      if(provider==pack.providers.end()||provider->family!=c::BootstrapProviderFamily::local_password||
          !provider->enabled_by_default||provider->external_provider||
          provider->authority!=c::BootstrapProviderAuthority::durable_catalog||
          provider->verifier_policy!=c::BootstrapVerifierPolicy::local_password_verifier_required||
          policy==pack.profiles.end()||policy->area!=c::BootstrapPolicyArea::default_security_posture||
          policy->mode!=c::BootstrapPolicyMode::deny_by_default)
        return fail(E::invalid_definition);
    }
    // The policy-only entrypoint excludes these security definitions, but both
    // entrypoints already know their identities. Do not admit a new
    // configuration/enclosing identity which aliases one of them by kind.
    const auto aliases_enclosing=[&](const Uuid& identity) {
      return identity==request.database_uuid||identity==request.construction_transaction.value||
          identity==request.memory_configuration_uuid;
    };
    for(const auto& role:pack.roles)if(aliases_enclosing(role.role_uuid))return fail(E::duplicate_identity);
    for(const auto& group:pack.groups)if(aliases_enclosing(group.group_uuid))return fail(E::duplicate_identity);
    for(const auto& grant:pack.grants)if(aliases_enclosing(grant.grant_uuid))return fail(E::duplicate_identity);
    // SB_NATIVE_POLICY_FAMILY_SEEDS: the five native policy families, built
    // before any definition so the transaction profile can bind to them.
    std::optional<NativePolicyFamilyBuild> family_build;
    if(policy_families) {
      if(!service||!bootstrap||!security_memberships||!pack.native_families)return fail(E::invalid_request);
      std::set<Uuid> seen{request.database_uuid,request.memory_configuration_uuid,request.construction_transaction.value,
          bootstrap->principal_uuid,bootstrap->membership_uuid,kCanonicalSysarchRoleIdentity,
          service->principal_uuid,service->runtime_binding_uuid,service->credential_reference_uuid,
          service->provider_uuid,service->policy_uuid,service->l5_membership_uuid};
      for(const auto& id:service->grant_uuids)seen.insert(id);
      for(const auto& agent:agents) {
        seen.insert(agent.principal_uuid);seen.insert(agent.membership_uuid);
        seen.insert(agent.grant_uuids.begin(),agent.grant_uuids.end());
        if(!agent.link_uuid.is_nil()){seen.insert(agent.policy_uuid);seen.insert(agent.link_uuid);}
      }
      family_build.emplace();
      const auto built=BuildNativePolicyFamilyDefinitions(*pack.native_families,*policy_families,request.database_uuid,
          request.construction_transaction,bootstrap->principal_uuid,seen,&*family_build);
      if(built!=E::none)return fail(built);
    }
    // reference_name (3a-2): a security definition's name, taken from its
    // attribute bag before the typed conversion (NativeSecurityReferenceName).
    struct Definition {CatalogRecordKind kind;scratchbird::core::catalog::CatalogObjectSubtype subtype;std::string payload;
      std::optional<std::string> reference_name{};};
    std::map<Uuid,Definition> definitions;
    const auto append=[&]<class Record>(const Uuid& identity,CatalogRecordKind kind,scratchbird::core::catalog::CatalogObjectSubtype subtype,const Record& record,
        std::optional<std::string> reference_name=std::nullopt) {
      std::array<scratchbird::core::platform::byte,2048> backing;
      const auto encoded=[&] {
        if constexpr(std::is_same_v<Record,c::CatalogBootstrapPolicyPack>)return c::EncodeCatalogBootstrapPolicyPackInto(record,backing);
        else if constexpr(std::is_same_v<Record,c::CatalogBootstrapSecurityProvider>)return c::EncodeCatalogBootstrapSecurityProviderInto(record,backing);
        else if constexpr(std::is_same_v<Record,c::CatalogBootstrapPolicyProfile>)return c::EncodeCatalogBootstrapPolicyProfileInto(record,backing);
        else return c::EncodeCatalogMemoryConfigurationInto(record,backing);
      }();
      return encoded.ok()&&definitions.emplace(identity,Definition{kind,subtype,
          std::string(encoded.bytes.begin(),encoded.bytes.end()),std::move(reference_name)}).second;
    };
    const auto native_pack=NativePolicyPackDefinition(pack,request.construction_transaction);
    // 3b: the pack's text id (manifest policy_pack_id) is its reference name.
    if(!native_pack||!append(native_pack->policy_pack_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::bootstrap_policy_pack,*native_pack,
        pack.image.policy_pack_id))
      return fail(E::invalid_definition);
    for(const auto& provider:pack.providers)
      if(!append(provider.provider_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::bootstrap_security_provider,
          NativePolicyProviderDefinition(pack,provider,request.construction_transaction)))return fail(E::invalid_definition);
    for(const auto& profile:pack.profiles) {
      auto native=NativePolicyProfileDefinition(pack,profile,request.construction_transaction,request.memory_configuration_uuid);
      // A profile the pack binds to a native policy family descriptor selects
      // it, the way the memory profile selects the memory configuration.
      if(family_build)for(const auto& [area,resource]:family_build->bindings)if(area==profile.area) {
        if(native.resource_definition_uuid)return fail(E::invalid_definition);
        native.resource_definition_uuid=resource;native.resource_definition_generation=1;
      }
      if(!append(profile.profile_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::bootstrap_policy_profile,native))
        return fail(E::invalid_definition);
    }
    // 3b: the pack's memory policy_name is the configuration's reference name.
    if(!append(request.memory_configuration_uuid,CatalogRecordKind::config_profile,c::CatalogObjectSubtype::memory_configuration,
        NativeMemoryConfigurationDefinition(pack,request.memory_configuration_uuid,request.construction_transaction),
        pack.memory_configuration?std::optional<std::string>(pack.memory_configuration->ReferenceName()):std::nullopt))
      return fail(E::invalid_definition);
    if(family_build)for(auto& family:family_build->definitions)
      if(!definitions.emplace(family.identity,Definition{family.kind,family.subtype,std::move(family.payload),std::move(family.reference_name)}).second)
        return fail(E::duplicate_identity);

    if(security_memberships) {
      // SB_CATALOG_NATIVE_SECURITY_RECORDS (3a-2): the native create writes the
      // typed record, converted once from the shared builders' attribute bag.
      // The reference name is read from the bag first. A bag the adapter
      // cannot map is a definition failure (invalid_definition), reported
      // apart from an identity collision (duplicate_identity).
      bool security_conversion_failed=false;
      const auto append_security=[&](const c::CatalogSecurityRecord& record) {
        // An identity already taken is a collision whatever the record holds,
        // so it is classified before the conversion is attempted.
        const auto identity=record.Identity(c::CatalogSecurityPrimaryIdentityName(record.kind));
        if(definitions.count(identity))return false;
        const auto payload=NativeTypedSecurityPayload(record);
        if(!payload){security_conversion_failed=true;return false;}
        return definitions.emplace(identity,Definition{record.kind,
            c::CatalogSecuritySubtype(record.kind),*payload,NativeSecurityReferenceName(record)}).second;
      };
      const auto security_fail=[&](E collision){return fail(security_conversion_failed?E::invalid_definition:collision);};
      for(const auto& role:pack.roles)
        if(!append_security(NativeImportedRoleDefinition(pack,role,request.construction_transaction)))return security_fail(E::invalid_definition);
      for(const auto& group:pack.groups)
        if(!append_security(NativeImportedGroupDefinition(pack,group,request.construction_transaction)))return security_fail(E::invalid_definition);
      for(const auto& membership:pack.memberships) {
        const auto found=membership_identities.find({membership.member_uuid,membership.parent_uuid});
        if(found==membership_identities.end())return security_fail(E::invalid_definition);
        if(!append_security(NativeImportedMembershipDefinition(pack,membership,found->second,request.construction_transaction)))
          return security_fail(E::duplicate_identity);
      }
      for(const auto& grant:pack.grants)
        if(!append_security(NativeImportedGrantDefinition(pack,grant,request.construction_transaction)))return security_fail(E::invalid_definition);
      if(bootstrap) {
        if(!append_security(NativeBootstrapRoleDefinition(request.construction_transaction,pack.image.policy_generation))||
            !append_security(NativeBootstrapPrincipalDefinition(bootstrap->principal_uuid,bootstrap->principal_name,
              bootstrap->credential_fingerprint,request.construction_transaction,pack.image.policy_generation))||
            !append_security(NativeBootstrapMembershipDefinition(bootstrap->membership_uuid,bootstrap->principal_uuid,
              request.construction_transaction,pack.image.policy_generation)))return security_fail(E::duplicate_identity);
      }
      if(service) {
        // As legacy create writes it: L5's principal names its authority class
        // and L5 is a member of SYSARCH (D5).
        auto service_principal=NativeLocalServicePrincipalDefinition(*service,request.construction_transaction,pack.image.policy_generation);
        service_principal.attributes.emplace("authority_class",std::string(kL5AuthorityClass));
        if(!append_security(service_principal)||
            !append_security(NativeBootstrapMembershipDefinition(service->l5_membership_uuid,service->principal_uuid,
              request.construction_transaction,pack.image.policy_generation)))
          return security_fail(E::duplicate_identity);
        for(unsigned slot=0;slot<service->grant_uuids.size();++slot)
          if(!append_security(NativeLocalServiceGrantDefinition(*service,slot,request.construction_transaction,pack.image.policy_generation)))
            return security_fail(E::duplicate_identity);
        c::CatalogRuntimeAuthorityBinding binding;
        binding.binding_uuid=service->runtime_binding_uuid;binding.database_uuid=request.database_uuid;
        binding.service_principal_uuid=service->principal_uuid;binding.security_authority_uuid=request.database_uuid;
        binding.provider_uuid=service->provider_uuid;binding.policy_uuid=service->policy_uuid;
        binding.credential_reference_uuid=service->credential_reference_uuid;
        binding.generation=binding.security_epoch=binding.catalog_generation=1;
        binding.policy_epoch=binding.provider_generation=pack.image.policy_generation;
        binding.authority_mode=c::RuntimeAuthorityMode::database_local;
        binding.origin_transaction_uuid=request.construction_transaction;binding.origin_local_transaction_id=1;
        const auto encoded=c::EncodeCatalogRuntimeAuthorityBinding(binding);
        if(!encoded.ok()||!definitions.emplace(binding.binding_uuid,Definition{CatalogRecordKind::config_profile,
            c::CatalogObjectSubtype::agent_runtime_authority,std::string(encoded.bytes.begin(),encoded.bytes.end())}).second)
          return security_fail(E::duplicate_identity);
      }
      // SEARCH_KEY: SB_NATIVE_CREATE_AGENT_PRINCIPALS. Same records legacy create
      // writes (BuildBootstrapSecurityCatalogRows, policy links in
      // BuildCreateCatalogRows), from the same pack, with caller-issued identities.
      for(std::size_t i=0;i<agents.size();++i) {
        const auto& agent=agents[i];const auto& type=pack.agent_types[i];
        const auto* authority=agent_authority_for(type.agent_type_id);
        if(!append_security(NativeAgentPrincipalDefinition(agent.principal_uuid,type.agent_type_id,
              authority?std::string_view(authority->authority_class):std::string_view{},
              request.construction_transaction,pack.image.policy_generation)))return security_fail(E::duplicate_identity);
        if(authority)for(std::size_t r=0;r<authority->rights.size();++r)
          if(!append_security(NativeAgentPrincipalGrantDefinition(agent.principal_uuid,agent.grant_uuids[r],
                authority->rights[r],request.construction_transaction,pack.image.policy_generation)))
            return security_fail(E::duplicate_identity);
        if(!append_security(NativeAgentRoleMembershipDefinition(agent.membership_uuid,agent.principal_uuid,type.role_uuid,
              request.construction_transaction,pack.image.policy_generation)))return security_fail(E::duplicate_identity);
        if(!agent.link_uuid.is_nil()&&!append_security(NativeAgentPrincipalBindingDefinition(agent.link_uuid,
              agent.principal_uuid,agent.policy_uuid,request.construction_transaction,pack.image.policy_generation)))
          return security_fail(E::duplicate_identity);
      }
    }

    // Family identities that are not definitions (descriptor versions,
    // collision groups) may not alias any definition either.
    if(family_build)for(const auto& id:family_build->other_identities)
      if(definitions.count(id))return fail(E::duplicate_identity);

    // The map above IS the enumeration: one entry per object, carrying the kind
    // and subtype this function assigned it. Report it and stop when that is
    // all the caller asked for.
    if(enumeration) {
      enumeration->definitions.clear();
      enumeration->definitions.reserve(definitions.size());
      for(const auto& [identity,definition]:definitions)
        enumeration->definitions.push_back({identity,definition.kind,definition.subtype});
      NativeInitialPolicyResult enumerated;enumerated.error=E::none;return enumerated;
    }

    // Generated definitions: build one complete creation input per enumerated
    // object instead of validating a caller list that had to predict it. The
    // enclosing storage must outlive every borrowed pointer below, so it is
    // reserved exactly and bound only after it stops moving.
    std::vector<BootstrapNamedCreationUnit> units;
    std::vector<c::CatalogNamedCreationInput> generated;
    std::span<const c::CatalogNamedCreationInput> effective=request.definitions;
    if(request.generated_definitions) {
      const auto& seed=*request.generated_definitions;
      if(seed.names.size()!=definitions.size()||(!seed.names.empty()&&!seed.names.data()))
        return fail(E::invalid_names);
      if(seed.fresh_identities.size()!=5*definitions.size()||
          (!seed.fresh_identities.empty()&&!seed.fresh_identities.data()))return fail(E::invalid_request);
      // The service runtime authority binding carries its governing policy in
      // its own payload, and the strict matcher requires the metadata to agree.
      // A different policy here produces rows that encode cleanly and read back
      // as an absent binding, so refuse instead.
      if(service&&seed.security_policy_uuid!=service->policy_uuid)return fail(E::invalid_definition);
      // Every service-owned definition must be owned by the bootstrap principal.
      // Deliberately redundant with the per-definition service-owner check
      // below: this one refuses before sixty-odd units are built and names the
      // seed rather than one definition. Mutation-verified as redundant, which
      // is why it is documented rather than relied on as the only authority.
      if(service&&seed.owner_principal_uuid!=bootstrap->principal_uuid)return fail(E::invalid_definition);
      // With the native policy families present, every generated name uses the
      // pack's own naming family: its collision policy, a dialect profile and
      // that dialect's identifier profile, byte for byte. A seed that supplies
      // no identifier profile takes the family's own, decoded from the record
      // this call built (3b: the record borrows nothing).
      const c::CatalogIdentifierResolutionProfile* identifier_profile=seed.identifier_profile;
      std::optional<c::CatalogIdentifierResolutionProfile> family_identifier_profile;
      if(family_build) {
        const auto& ids=*policy_families;const auto& seeds=*pack.native_families;
        const auto dialect=std::find(ids.dialect_profiles.begin(),ids.dialect_profiles.end(),seed.dialect_profile_uuid);
        if(seed.name_collision_policy_uuid!=ids.collision_descriptors[0].policy_uuid||
            dialect==ids.dialect_profiles.end())return fail(E::invalid_definition);
        const auto& dialect_seed=seeds.dialect_profiles[static_cast<std::size_t>(dialect-ids.dialect_profiles.begin())];
        std::optional<Uuid> identifier;
        for(std::size_t i=0;i<seeds.identifier_profiles.size();++i)
          if(seeds.identifier_profiles[i].key==dialect_seed.identifier_profile)identifier=ids.identifier_profiles[i];
        if(!identifier)return fail(E::invalid_definition);
        const auto& family=definitions.at(*identifier).payload;
        if(!identifier_profile) {
          auto decoded=c::DecodeCatalogIdentifierProfile(family);
          if(!decoded.ok())return fail(E::invalid_definition);
          family_identifier_profile=std::move(*decoded.record);identifier_profile=&*family_identifier_profile;
        }
        if(identifier_profile->profile_uuid!=*identifier)return fail(E::invalid_definition);
        std::array<scratchbird::core::platform::byte,1024> profile_backing;
        const auto encoded=c::EncodeCatalogIdentifierProfileInto(*identifier_profile,profile_backing);
        if(!encoded.ok()||encoded.bytes.size()!=family.size()||
            !std::equal(encoded.bytes.begin(),encoded.bytes.end(),family.begin(),
                [](auto a,char b){return a==static_cast<scratchbird::core::platform::byte>(b);}))
          return fail(E::invalid_definition);
      }
      if(!identifier_profile)return fail(E::invalid_names);
      units.reserve(definitions.size());generated.reserve(definitions.size());
      std::size_t issued=0;
      for(const auto& [identity,definition]:definitions) {
        const auto name=std::find_if(seed.names.begin(),seed.names.end(),
            [&](const NativeInitialDefinitionName& supplied){return supplied.object_uuid==identity;});
        if(name==seed.names.end())return fail(E::invalid_names);
        BootstrapNamedCreationUnitInput input;
        input.definition.object_uuid=identity;
        input.definition.row_uuid=seed.fresh_identities[issued];
        input.definition.name_vector_uuid=seed.fresh_identities[issued+1];
        input.definition.default_name_entry_uuid=seed.fresh_identities[issued+2];
        input.name_vector_row_uuid=seed.fresh_identities[issued+3];
        input.name_entry_row_uuid=seed.fresh_identities[issued+4];
        issued+=5;
        input.definition.kind=definition.kind;
        input.definition.object_subtype=definition.subtype;
        input.definition.owner_principal_uuid=seed.owner_principal_uuid;
        input.definition.audit_object_uuid=seed.audit_object_uuid;
        input.definition.security_policy_uuid=seed.security_policy_uuid;
        // Per object, not shared: the system catalog is a recursive schema tree
        // and the authoritative name index is scoped by the parent, so each
        // object is placed where its own family belongs.
        input.definition.owning_schema_uuid=name->owning_schema_uuid;
        input.definition.creator_transaction_uuid=request.construction_transaction;
        input.language_uuid=request.database_default_language;
        // An empty name asks for the object's own reference name.
        input.name_text=name->name_text.empty()?NativeDefinitionReferenceName(identity,definition.reference_name):
            std::string(name->name_text);
        input.name_collision_policy_uuid=seed.name_collision_policy_uuid;
        input.dialect_profile_uuid=seed.dialect_profile_uuid;
        // The profile, not its identity: the unit derives both lookup lanes
        // from it with the engine's own key derivation and then hands the
        // finished entry back to the engine's verifier.
        input.identifier_profile=identifier_profile;
        // SEARCH_KEY: SB_NATIVE_CREATE_NAMES_UNDER_PACK_PROFILE (owner Q130 =
        // 2, 2026-11-14). A name longer than this profile's maximum is refused
        // here exactly as before (the builder's key derivation refuses it,
        // invalid_names); the result now also says which kind of name it was,
        // by the same two rule functions key derivation applies, so native
        // CREATE DATABASE can refuse it before its file is opened.
        // Part B S6 (owner 2026-11-23): the profile's maximum is no longer enforced; the one engine name capacity is
        // kCatalogNameCapacityBytes (4096 bytes), refused as text_too_long by the same text rule. The result field keeps its
        // name (name_over_profile_maximum) and now means "over the engine name capacity". (Was: text admitted but over the
        // profile's maximum_identifier_length.)
        {
          if(c::AdmitCatalogIdentifierText(input.name_text)==c::CatalogIdentifierKeyError::text_too_long) {
            using N=NativeInitialNameOverProfileMaximum;
            auto refused=fail(E::invalid_names);
            refused.name_over_profile_maximum=bootstrap&&identity==bootstrap->principal_uuid?N::bootstrap_principal_name:
                service&&identity==service->principal_uuid?N::service_principal_name:N::pack_or_engine_name;
            return refused;
          }
        }
        auto built=BuildBootstrapNamedCreationUnit(input);
        if(!built.ok()) {
          using U=BootstrapNamedCreationUnitError;
          switch(built.error) {
            case U::language_unknown:case U::name_text_empty:
            case U::collision_policy_identity_invalid:case U::dialect_profile_identity_invalid:
            case U::identifier_profile_missing:case U::lookup_key_derivation_refused:
            case U::lookup_key_verification_failed:case U::name_resolution_epoch_invalid:
              return fail(E::invalid_names);
            default:return fail(E::invalid_definition);
          }
        }
        units.push_back(std::move(built.unit));
      }
      for(auto& unit:units) {unit.Bind();generated.push_back(unit.Input());}
      effective=generated;
      if(effective.size()>request.limits.maximum_records/3)return fail(E::resource_exhausted);
    }

    // All canonical payload/common/name validation and raw identity admission
    // precede owning metadata/name copies. No prototype row is decoded here.
    // Generated inputs are validated here too: PreflightLocalNamedCreationRecord
    // is reachable only from this loop, and it is the authority on whether the
    // two halves of each object agree.
    u64 records=0,bytes=0;
    for(const auto& input:effective) {
      if(!input.definition||!input.definition->record.payload.empty())return fail(E::invalid_definition);
      const auto found=definitions.find(input.definition->record.header.object_uuid.value);
      if(found==definitions.end()||input.definition->record.header.kind!=found->second.kind||
          input.definition->object_subtype!=found->second.subtype)return fail(E::invalid_definition);
      if(service&&(found->first==service->principal_uuid||found->first==service->runtime_binding_uuid||
          std::find(service->grant_uuids.begin(),service->grant_uuids.end(),found->first)!=service->grant_uuids.end())&&
          (input.definition->owner_uuid.kind!=UuidKind::principal||input.definition->owner_uuid.value!=bootstrap->principal_uuid))
        return fail(E::invalid_definition);
      if(input.vector->object_kind!=found->second.kind)return fail(E::invalid_names);
      auto view=c::BorrowCatalogMetadataVersion(*input.definition);view.record.payload=found->second.payload;
      const auto checked=c::PreflightLocalNamedCreationRecord(view,input,request.construction_transaction,
          request.database_default_language,{request.limits.maximum_records-records,request.limits.maximum_encoded_bytes-bytes});
      if(checked.error!=c::CatalogNamedCreationError::none)
        return fail(checked.error==c::CatalogNamedCreationError::resource_exhausted?E::resource_exhausted:E::invalid_names,checked.error);
      records+=checked.records;bytes+=checked.encoded_bytes;
    }
    const std::size_t enclosing=service?3:2;
    if(records>(std::numeric_limits<std::size_t>::max()-enclosing)/2)return fail(E::resource_exhausted);
    std::vector<Uuid> identities;identities.reserve(static_cast<std::size_t>(2*records+enclosing));
    identities.push_back(request.database_uuid);identities.push_back(request.construction_transaction.value);
    if(service)identities.push_back(service->credential_reference_uuid);
    const auto identify=[&](const auto& m) {
      identities.push_back(m.record.header.object_uuid.value);identities.push_back(m.record.header.row_uuid.value);
    };
    for(const auto& input:effective) {
      identify(*input.definition);identify(*input.vector_metadata);for(const auto& entry:input.entries)identify(*entry.metadata);
    }
    std::sort(identities.begin(),identities.end());
    if(std::adjacent_find(identities.begin(),identities.end())!=identities.end())return fail(E::duplicate_identity);
    std::vector<c::CatalogMetadataVersion> completed;completed.reserve(effective.size());
    std::vector<c::CatalogNamedCreationInput> inputs;inputs.reserve(effective.size());
    for(const auto& input:effective) {
      completed.push_back(*input.definition);
      completed.back().record.payload=definitions.at(completed.back().record.header.object_uuid.value).payload;
      inputs.push_back({&completed.back(),input.vector_metadata,input.vector,input.entries});
    }
    auto assembled=c::AssembleLocalNamedCreationRecords(request.database_uuid,request.construction_transaction,
        request.database_default_language,inputs,request.limits);
    if(!assembled.ok())return fail(assembled.error==c::CatalogNamedCreationError::resource_exhausted?
        E::resource_exhausted:E::invalid_names,assembled.error);
    NativeInitialPolicyResult result;result.error=E::none;result.records=std::move(assembled.records);return result;
  }catch(const std::bad_alloc&) {return fail(E::resource_exhausted);}
   catch(const std::length_error&) {return fail(E::resource_exhausted);}
   catch(...) {return fail(E::invalid_request);}
}

NativeInitialPolicyResult AssembleNativeInitialPolicyRecords(const NativeInitialPolicyRequest& request) noexcept {
  return AssembleNativeInitialPolicyRecordsImpl(request,std::nullopt,std::nullopt,std::nullopt,{},std::nullopt);
}
NativeInitialPolicyResult AssembleNativeInitialPolicySecurityRecords(
    const NativeInitialPolicySecurityRequest& request) noexcept {
  return AssembleNativeInitialPolicyRecordsImpl(request.policy,request.group_memberships,request.bootstrap,request.local_service,
      request.agents,request.policy_families);
}
static NativeInitialDefinitionEnumerationResult EnumerateImpl(
    const NativeInitialPolicyRequest& request,
    std::optional<std::span<const NativeInitialMembershipIdentity>> security_memberships,
    const std::optional<NativeInitialBootstrapIdentity>& bootstrap,
    const std::optional<NativeInitialLocalServiceIdentity>& service,
    std::span<const NativeInitialAgentIdentity> agents,
    const std::optional<NativeInitialPolicyFamilyIdentities>& policy_families) noexcept {
  NativeInitialDefinitionEnumerationResult result;
  const auto source=AssembleNativeInitialPolicyRecordsImpl(request,security_memberships,bootstrap,service,agents,
      policy_families,&result);
  result.error=source.error;
  result.source_diagnostic=source.source_diagnostic;
  // No partial enumeration survives a refusal.
  if(result.error!=NativeInitialPolicyError::none)result.definitions.clear();
  return result;
}
NativeInitialDefinitionEnumerationResult EnumerateNativeInitialPolicyDefinitions(
    const NativeInitialPolicyRequest& request) noexcept {
  return EnumerateImpl(request,std::nullopt,std::nullopt,std::nullopt,{},std::nullopt);
}
NativeInitialDefinitionEnumerationResult EnumerateNativeInitialPolicySecurityDefinitions(
    const NativeInitialPolicySecurityRequest& request) noexcept {
  return EnumerateImpl(request.policy,request.group_memberships,request.bootstrap,request.local_service,request.agents,
      request.policy_families);
}

NativeInitialAgentIdentitiesResult IssueNativeInitialAgentIdentities(
    std::string_view policy_seed_pack_root,
    const std::function<std::optional<core::platform::Uuid>()>& issue) noexcept {
  NativeInitialAgentIdentitiesResult out;
  try {
    if(policy_seed_pack_root.empty()||!issue)return out;
    const auto loaded=LoadSelectedPolicySeedPack(std::string(policy_seed_pack_root));
    if(!loaded.ok()){out.error=NativeInitialPolicyError::source_invalid;out.source_diagnostic=loaded.diagnostic;return out;}
    const auto next=[&]()->std::optional<Uuid> {
      auto id=issue();
      if(!id||!IsEngineIdentityUuid(*id))return std::nullopt;
      return id;
    };
    out.agents.reserve(loaded.pack.agent_types.size());
    for(const auto& type:loaded.pack.agent_types) {
      NativeInitialAgentIdentity agent;agent.agent_type_id=type.agent_type_id;
      const auto principal=next(),membership=next();
      if(!principal||!membership)return out;
      agent.principal_uuid=*principal;agent.membership_uuid=*membership;
      for(const auto& candidate:loaded.pack.agent_authority)if(candidate.agent_type_id==type.agent_type_id) {
        for(std::size_t r=0;r<candidate.rights.size();++r) {
          const auto grant=next();if(!grant)return out;agent.grant_uuids.push_back(*grant);
        }
        break;
      }
      out.agents.push_back(std::move(agent));
    }
    out.error=NativeInitialPolicyError::none;
  }catch(const std::bad_alloc&){out.error=NativeInitialPolicyError::resource_exhausted;out.agents.clear();}
   catch(...){out.error=NativeInitialPolicyError::invalid_request;out.agents.clear();}
  return out;
}

NativeInitialPolicyFamilyIdentitiesResult IssueNativeInitialPolicyFamilyIdentities(
    std::string_view policy_seed_pack_root,
    const std::function<std::optional<core::platform::Uuid>()>& issue) noexcept {
  NativeInitialPolicyFamilyIdentitiesResult out;
  try {
    if(policy_seed_pack_root.empty()||!issue)return out;
    const auto loaded=LoadSelectedPolicySeedPack(std::string(policy_seed_pack_root));
    if(!loaded.ok()){out.error=NativeInitialPolicyError::source_invalid;out.source_diagnostic=loaded.diagnostic;return out;}
    if(!loaded.pack.native_families){out.error=NativeInitialPolicyError::source_invalid;return out;}
    const auto& s=*loaded.pack.native_families;
    NativeInitialPolicyFamilyIdentities ids;
    bool issued=true;
    const auto next=[&]()->Uuid {
      const auto id=issue();
      if(!id||!IsEngineIdentityUuid(*id)){issued=false;return {};}
      return *id;
    };
    const auto descriptors=[&](std::size_t count,std::vector<NativePolicyFamilyDescriptorIdentity>& into) {
      for(std::size_t i=0;i<count;++i){const auto policy=next();into.push_back({policy,next()});}
    };
    const auto fill=[&](std::size_t count,std::vector<Uuid>& into){for(std::size_t i=0;i<count;++i)into.push_back(next());};
    descriptors(s.verification_descriptors.size(),ids.verification_descriptors);
    descriptors(s.transaction_descriptors.size(),ids.transaction_descriptors);
    descriptors(s.collision_policies.size(),ids.collision_descriptors);
    fill(s.verification_bodies.size(),ids.verification_bodies);fill(s.evidence_bodies.size(),ids.evidence_bodies);
    fill(s.authorization_bodies.size(),ids.authorization_bodies);fill(s.transaction_bodies.size(),ids.transaction_bodies);
    fill(s.lock_bodies.size(),ids.lock_bodies);fill(s.isolation_profiles.size(),ids.isolation_profiles);
    fill(s.management_profiles.size(),ids.management_profiles);fill(s.management_descriptors.size(),ids.management_descriptors);
    fill(s.identifier_profiles.size(),ids.identifier_profiles);fill(s.dialect_profiles.size(),ids.dialect_profiles);
    fill(s.collision_groups.size(),ids.collision_groups);fill(s.collision_policies.size(),ids.collision_bodies);
    if(!issued)return out;
    out.identities=std::move(ids);
    out.error=NativeInitialPolicyError::none;
  }catch(const std::bad_alloc&){out.error=NativeInitialPolicyError::resource_exhausted;out.identities.reset();}
   catch(...){out.error=NativeInitialPolicyError::invalid_request;out.identities.reset();}
  return out;
}

NativeInitialMembershipIdentitiesResult IssueNativeInitialMembershipIdentities(
    std::string_view policy_seed_pack_root,
    const std::function<std::optional<core::platform::Uuid>()>& issue) noexcept {
  NativeInitialMembershipIdentitiesResult out;
  try {
    if(policy_seed_pack_root.empty()||!issue)return out;
    const auto loaded=LoadSelectedPolicySeedPack(std::string(policy_seed_pack_root));
    if(!loaded.ok()){out.error=NativeInitialPolicyError::source_invalid;out.source_diagnostic=loaded.diagnostic;return out;}
    out.memberships.reserve(loaded.pack.memberships.size());
    for(const auto& membership:loaded.pack.memberships) {
      const auto id=issue();
      if(!id||!IsEngineIdentityUuid(*id)){out.memberships.clear();return out;}
      out.memberships.push_back({*id,membership.member_uuid,membership.parent_uuid});
    }
    out.error=NativeInitialPolicyError::none;
  }catch(const std::bad_alloc&){out.error=NativeInitialPolicyError::resource_exhausted;out.memberships.clear();}
   catch(...){out.error=NativeInitialPolicyError::invalid_request;out.memberships.clear();}
  return out;
}

NativeInitialLocalServiceIdentityResult IssueNativeInitialLocalServiceIdentity(
    std::string_view policy_seed_pack_root,std::string_view principal_name,std::string_view credential_fingerprint,
    const std::function<std::optional<core::platform::Uuid>()>& issue,
    std::array<core::platform::byte,16> password_seed) noexcept {
  namespace c=scratchbird::core::catalog;
  NativeInitialLocalServiceIdentityResult out;
  try {
    if(policy_seed_pack_root.empty()||!issue)return out;
    const auto loaded=LoadSelectedPolicySeedPack(std::string(policy_seed_pack_root));
    if(!loaded.ok()){out.error=NativeInitialPolicyError::source_invalid;out.source_diagnostic=loaded.diagnostic;return out;}
    const auto& pack=loaded.pack;
    // The same admission the assembler applies to a supplied service.
    const auto provider=std::find_if(pack.providers.begin(),pack.providers.end(),[](const auto& p){
      return p.family==c::BootstrapProviderFamily::local_password&&p.enabled_by_default&&!p.external_provider&&
          p.authority==c::BootstrapProviderAuthority::durable_catalog&&
          p.verifier_policy==c::BootstrapVerifierPolicy::local_password_verifier_required;});
    const auto policy=std::find_if(pack.profiles.begin(),pack.profiles.end(),[](const auto& p){
      return p.area==c::BootstrapPolicyArea::default_security_posture&&p.mode==c::BootstrapPolicyMode::deny_by_default;});
    if(provider==pack.providers.end()||policy==pack.profiles.end()){out.error=NativeInitialPolicyError::source_invalid;return out;}
    std::array<Uuid,9> ids{};
    for(auto& id:ids){const auto issued=issue();if(!issued||!IsEngineIdentityUuid(*issued))return out;id=*issued;}
    out.service=NativeInitialLocalServiceIdentity{ids[0],ids[1],ids[2],provider->provider_uuid,policy->profile_uuid,
        {ids[3],ids[4],ids[5],ids[6],ids[7]},principal_name,credential_fingerprint,ids[8],password_seed};
    out.error=NativeInitialPolicyError::none;
  }catch(const std::bad_alloc&){out.error=NativeInitialPolicyError::resource_exhausted;out.service.reset();}
   catch(...){out.error=NativeInitialPolicyError::invalid_request;out.service.reset();}
  return out;
}

// SEARCH_KEY: SB_NATIVE_DATABASE_CREATE_PRODUCER (native_database_create.hpp).
// SEARCH_KEY: SB_NATIVE_CREATE_NAMES_UNDER_PACK_PROFILE (owner Q130 = 2,
// 2026-11-14). One body for the create and its plan: with no device
// (PlanNativeDatabaseCreate) it runs every step before the first write and
// stops there, writing nothing; with a device it is the create, unchanged.
// Update 2026-11-14 (Q134 = 1, SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN): the
// body is the plan only, and it no longer stops early: it runs the
// workspace's assembly as well and fills `out`, which the write consumes.
// No device reaches it. (Was: CreateNativeDatabaseImpl(FileDevice*), run
// twice per native create: once with no device, once with it.)
static NativeDatabaseCreateResult PlanNativeDatabaseCreateImpl(
    const NativeDatabaseCreateRequest& request,core::uuid::StandaloneUuidV7Issuer& issuer,
    NativeDatabaseCreatePlan& out,bool names_only=false) noexcept {  // SB_NATIVE_CREATE_PLANNED_NAMES: names_only (OLD: no such parameter)
  namespace c=scratchbird::core::catalog;namespace agent_catalog=scratchbird::core::catalog;
  using E=NativeDatabaseCreateError;
  NativeDatabaseCreateResult result;
  const auto fail=[&](E error){result.error=error;result.receipt.reset();return result;};
  // Q130: the kind of object the next named unit is for (set before each
  // stage below), reported when a name is longer than the profile allows.
  NativeCreateNameClass naming=NativeCreateNameClass::none;
  try {
    // SB_CATALOG_LANGUAGE_CONSTANTS: the request carries the language constant
    // itself (S2, owner Q92 = 1); one that is no language constant is
    // refused, never defaulted. (Was: the one place create turned a text tag
    // into the constant, CatalogLanguageForTag.)
    if(!c::IsKnownCatalogLanguage(request.database_default_language))return fail(E::invalid_request);
    const std::optional<Uuid> language=request.database_default_language;
    // Part B S6 (owner 2026-11-22/23): "" is a valid database name (data), so the empty-name test that stood here is gone;
    // the name text rule (AdmitCatalogIdentifierText) is applied by the name row's key derivation. (Was: ||request.database_name.empty().)
    if(request.policy_seed_pack_root.empty()||
        !request.page_size_bytes||!request.total_pages||!request.creation_utc_millis||
        !IsEngineIdentityUuid(request.engine_uuid)||!request.maximum_retained_image_bytes)return fail(E::invalid_request);
    // The L5 service credential is required (owner 2026-11-04), as is the
    // credentialed bootstrap principal. The assembler re-checks both.
    // Q135 = 1 (2026-11-14): the character rule only; the names' maximum
    // length is the pack's identifier profile's (NativeCreateLifecycle checks
    // it before the open, Q133; key derivation applies it to the name rows).
    // (Was: IsSafeBootstrapPrincipalName, which also capped them at 128 bytes.)
    if(!IsSafeBootstrapPrincipalNameCharacters(request.bootstrap_principal_name)||
        !IsSafeBootstrapPrincipalNameCharacters(request.service_principal_name)||
        request.bootstrap_credential_fingerprint.size()>256||!ParseBootstrapCredentialFingerprint(request.bootstrap_credential_fingerprint)||
        request.service_credential_fingerprint.size()>256||!ParseBootstrapCredentialFingerprint(request.service_credential_fingerprint))
      return fail(E::invalid_principal);

    // Every identity below comes from the caller's issuer.
    bool identities_ok=true;
    const auto issue_kind=[&](UuidKind kind)->Uuid {
      const auto id=issuer.Issue(kind);
      if(!id.ok()||!id.value){identities_ok=false;return {};}
      return id.value->value;
    };
    const std::function<std::optional<Uuid>()> issue=[&]()->std::optional<Uuid> {
      const auto id=issue_kind(UuidKind::object);if(!identities_ok)return std::nullopt;return id;};
    // The issuer is bound to the database being created: its binding is the
    // database and policy-snapshot identity, which the construction intent
    // requires to match (AcquireNativeConstructionIntent).
    const Uuid database=issuer.binding().database_uuid;
    if(!IsEngineIdentityUuid(database)||!IsEngineIdentityUuid(issuer.binding().policy_snapshot_uuid))
      return fail(E::invalid_request);
    const Uuid filespace=issue_kind(UuidKind::filespace);
    NativeFilespaceInitializationRequest construction;
    construction.bootstrap={database,filespace,request.page_size_profile_uuid,disk::kNativeBootstrapIntegrityProfile,{},
        request.page_size_bytes,1,0,1,7};
    construction.operation_uuid=issue_kind(UuidKind::object);construction.writer_uuid=issue_kind(UuidKind::object);
    construction.policy_snapshot_uuid=issuer.binding().policy_snapshot_uuid;
    construction.creator.transaction_uuid={UuidKind::transaction,issue_kind(UuidKind::transaction)};
    construction.creator.local_id=transaction::mga::MakeLocalTransactionId(1);
    construction.creator.scope=transaction::mga::TransactionScope::local_node;
    construction.total_pages=request.total_pages;construction.creation_utc_millis=request.creation_utc_millis;
    // The create always writes the in-place inventory (W4d-3: the legacy
    // SBTINV01 format and the request's choice of format were removed).
    // SB_TRANSITIONAL_CHECKPOINT_GRAPH: production create writes the fixed-root
    // genesis graph and can never choose the drift-era checkpoint graph.
    construction.genesis_graph=NativeCreationGenesisGraph::fixed_roots;
    const bool write_policy_snapshot=request.policy_snapshot_row;
    construction.policy_snapshot_row=write_policy_snapshot;  // SB_NATIVE_POLICY_SNAPSHOT
    if(!identities_ok)return fail(E::identity_failure);
    const auto tx=construction.creator.transaction_uuid;

    // The construction intent is the audit object every catalog row cites.
    const auto audit=AcquireNativeConstructionIntent(construction,request.engine_uuid,issuer);
    if(!audit.ok())return fail(E::audit_failure);
    const Uuid audit_object=audit.event->event_uuid;

    // The system schema tree (bootstrap_schema_roots.hpp), as legacy create
    // lays it down, with two owner corrections (2026-11-04):
    //  - the MGA catalog schema is sys.catalog.mga (legacy writes sys.mga,
    //    superseded by SB_SPEC_MGA_CATALOG_NAMESPACE_NORMALIZATION);
    //  - the cluster schema and its canonical children (cluster.sys,
    //    cluster.sys.security, cluster.sys.metrics, cluster.application,
    //    cluster.user) exist in every database, standalone included, as local
    //    objects; the cluster library brings the code that uses them
    //    (SB_DRIFT_CLUSTER_SCHEMA_IN_EVERY_DATABASE). All are cluster-type.
    // sys.information_schema is a synonym, not a schema.
    using T=c::CatalogSchemaType;
    struct SchemaPlan {std::string_view label;int parent;T type;};
    // Labels repeat across scopes (sys.security, cluster.sys.security): the
    // name index is scoped by the parent schema. schema_at finds the sys ones.
    const std::array<SchemaPlan,28> tree{{
        {"sys",-1,T::system},{"catalog",0,T::system},{"mga",1,T::system},{"metrics",0,T::system},
        {"agents",0,T::system},{"security",0,T::system},{"configuration",0,T::system},{"management",0,T::system},
        {"fn",0,T::system},{"udr",0,T::system},{"parser",0,T::system},{"storage",0,T::system},{"audit",0,T::system},
        {"compatibility",0,T::system},{"information",0,T::system},{"catalog_readable",0,T::system},
        {"diagnostics",0,T::system},{"cluster",-1,T::cluster},{"sys",17,T::cluster},{"security",18,T::cluster},
        {"metrics",18,T::cluster},{"application",17,T::cluster},{"user",17,T::cluster},
        {"users",-1,T::user_home},{"public",23,T::public_compat},
        {"remote",-1,T::remote_native},{"emulated",-1,T::remote_emulated},{"app",-1,T::application}}};
    std::array<Uuid,28> schema_objects{};
    for(auto& id:schema_objects)id=issue_kind(UuidKind::object);
    const auto schema_at=[&](std::string_view label){
      for(std::size_t i=0;i<tree.size();++i)if(tree[i].label==label)return schema_objects[i];return Uuid{};};
    const Uuid sys_catalog=schema_at("catalog"),sys_agents=schema_at("agents"),sys_security=schema_at("security"),
        sys_configuration=schema_at("configuration"),sys_management=schema_at("management"),sys_audit=schema_at("audit");
    // SEARCH_KEY: SB_ONE_DATABASE_UUID (owner Q111 = 1, 2026-11-13). A database
    // has ONE identity: the UUIDv7 minted when its file is created (page zero,
    // the issuer's binding). It is the database catalog object's key, the
    // parent of every root schema and the scope of the database's name rows;
    // the name can change, the UUID does not. (Was: a second, object-kind
    // UUID minted here as the catalog object's key and schema-tree root.)
    const Uuid filespace_object=issue_kind(UuidKind::object);
    const Uuid memory_configuration=issue_kind(UuidKind::object);
    if(!identities_ok)return fail(E::identity_failure);

    // The pack's security cohort and its policy families.
    auto memberships=IssueNativeInitialMembershipIdentities(request.policy_seed_pack_root,issue);
    auto service=IssueNativeInitialLocalServiceIdentity(request.policy_seed_pack_root,request.service_principal_name,
        request.service_credential_fingerprint,issue,request.service_password_seed);  // SB_AGENT_PASSWORD_SEED (Q274)
    auto agents=IssueNativeInitialAgentIdentities(request.policy_seed_pack_root,issue);
    auto families=IssueNativeInitialPolicyFamilyIdentities(request.policy_seed_pack_root,issue);
    for(const auto* error:{&memberships.error,&service.error,&agents.error,&families.error})
      if(*error!=NativeInitialPolicyError::none){result.policy_error=*error;return fail(E::policy_assembly);}
    if(!service.ok()||!families.ok())return fail(E::policy_assembly);
    families.identities->primary_filespace_uuid=filespace;families.identities->security_schema_uuid=sys_security;
    const NativeInitialBootstrapIdentity bootstrap{issue_kind(UuidKind::object),issue_kind(UuidKind::object),
        request.bootstrap_principal_name,request.bootstrap_credential_fingerprint};
    const auto& service_identity=*service.service;

    // The default agent bootstrap declarations, and each agent type's link to
    // its primary policy (SB_AGENT_PRINCIPAL_BINDING_BY_UUID, as legacy).
    const auto declarations=scratchbird::core::agents::DefaultAgentBootstrapDeclarations();
    std::vector<Uuid> declaration_ids(declarations.size());
    for(auto& id:declaration_ids)id=issue_kind(UuidKind::object);
    // SB_CATALOG_NATIVE_AGENT_RECORDS (3c-3): the builder's and the pack's agent
    // type text is mapped to its constant once, here at the boundary; the link
    // compares constants.
    std::vector<c::CatalogAgentType> declaration_types(declarations.size());
    for(std::size_t i=0;i<declarations.size();++i){
      const auto type=c::CatalogAgentTypeForTag(declarations[i].agent_type);
      if(!type)return fail(E::agent_assembly);
      declaration_types[i]=*type;
    }
    for(auto& agent:agents.agents){
      // The pack also lists worker and reader agent types (principals only);
      // they have no constant and no bootstrap declaration, so no policy link.
      const auto type=c::CatalogAgentTypeForTag(agent.agent_type_id);
      if(!type)continue;
      for(std::size_t i=0;i<declarations.size();++i)
        if(declarations[i].kind==agent_catalog::AgentBootstrapDefinitionKind::policy&&declarations[i].primary_policy_index==i&&
            declaration_types[i]==*type){agent.policy_uuid=declaration_ids[i];agent.link_uuid=issue_kind(UuidKind::object);break;}
      // SEARCH_KEY: SB_AGENT_WORKER_TYPE_BINDING (filespace catalog P4a, plan 12.2, 2026-12-10). A WORKER type with its own catalog constant (the L4
      // filespace_capacity_growth_worker, constant 33) has no policy declaration of its own: its binding row targets the worker TYPE's constant UUID
      // (UUID to UUID, no text), so the serving open finds its principal by UUID. OLD: no binding row (the worker acted under FCMA's principal).
      if(agent.link_uuid.is_nil()){
        if(const auto type_uuid=c::CatalogAgentTypeIdentityOf(*type)){agent.policy_uuid=*type_uuid;agent.link_uuid=issue_kind(UuidKind::object);}
      }
    }
    if(!identities_ok)return fail(E::identity_failure);

    NativeInitialPolicySecurityRequest policy;
    policy.policy={request.policy_seed_pack_root,database,tx,memory_configuration,*language,{},
        {8192,64ull*1024*1024}};
    policy.group_memberships=memberships.memberships;policy.bootstrap=bootstrap;policy.local_service=service_identity;
    policy.agents=agents.agents;policy.policy_families=*families.identities;
    const auto listed=EnumerateNativeInitialPolicySecurityDefinitions(policy);
    if(!listed.ok()){result.policy_error=listed.error;result.source_diagnostic=listed.source_diagnostic;return fail(E::policy_assembly);}
    // Placement: security records and providers under sys.security, as legacy
    // create places them; management definitions under sys.management; the
    // pack's configuration and policy objects under sys.configuration.
    std::vector<NativeInitialDefinitionName> names;names.reserve(listed.definitions.size());
    std::vector<Uuid> fresh;fresh.reserve(5*listed.definitions.size());
    for(const auto& definition:listed.definitions) {
      const bool security=c::IsCatalogSecurityRecordKind(definition.kind)||definition.object_subtype==scratchbird::core::catalog::CatalogObjectSubtype::agent_runtime_authority||
          definition.object_subtype==scratchbird::core::catalog::CatalogObjectSubtype::bootstrap_security_provider;
      const auto schema=security?sys_security:definition.kind==c::CatalogRecordKind::management_operation?sys_management:sys_configuration;
      names.push_back({definition.object_uuid,schema,{}});
      for(unsigned n=0;n<5;++n)fresh.push_back(issue_kind(UuidKind::object));
    }
    if(!identities_ok)return fail(E::identity_failure);
    NativeInitialGeneratedDefinitions generated;
    generated.owner_principal_uuid=bootstrap.principal_uuid;generated.audit_object_uuid=audit_object;
    generated.security_policy_uuid=service_identity.policy_uuid;
    generated.name_collision_policy_uuid=families.identities->collision_descriptors.front().policy_uuid;
    generated.dialect_profile_uuid=families.identities->dialect_profiles.front();
    generated.fresh_identities=fresh;generated.names=names;
    policy.policy.generated_definitions=generated;
    auto catalogs=AssembleNativeInitialPolicySecurityCatalogs(policy);
    if(!catalogs.ok()){result.policy_error=catalogs.source_error;result.name_error=catalogs.name_error;
      result.source_diagnostic=catalogs.source_diagnostic;
      // Q130: a generated policy-cohort name longer than its profile allows.
      switch(catalogs.name_over_profile_maximum) {
        case NativeInitialNameOverProfileMaximum::none:break;
        case NativeInitialNameOverProfileMaximum::pack_or_engine_name:
          result.name_over_profile_maximum=NativeCreateNameClass::policy_cohort;break;
        case NativeInitialNameOverProfileMaximum::bootstrap_principal_name:
          result.name_over_profile_maximum=NativeCreateNameClass::bootstrap_principal;break;
        case NativeInitialNameOverProfileMaximum::service_principal_name:
          result.name_over_profile_maximum=NativeCreateNameClass::service_principal;break;
      }
      return fail(E::policy_assembly);}
    auto& seed=catalogs.plan->catalogs;

    // The pack's own identifier profile names everything else, too.
    std::optional<c::CatalogIdentifierResolutionProfile> profile;
    for(const auto& row:seed[4])
      if(row.metadata.record.header.object_uuid.value==families.identities->identifier_profiles.front()) {
        auto decoded=c::DecodeCatalogIdentifierProfile(row.metadata.record.payload);
        if(decoded.ok())profile=std::move(*decoded.record);break;
      }
    if(!profile)return fail(E::policy_assembly);

    // One named unit per object, built by the same builder the assembler uses.
    std::deque<BootstrapNamedCreationUnit> units;
    bool units_ok=true;
    const auto unit=[&](const Uuid& object,CatalogRecordKind kind,scratchbird::core::catalog::CatalogObjectSubtype subtype,const Uuid& owning_schema,
        std::optional<Uuid> root_parent,std::string name)->BootstrapNamedCreationUnit* {
      BootstrapNamedCreationUnitInput input;
      auto& d=input.definition;
      d.object_uuid=object;d.row_uuid=issue_kind(UuidKind::row);
      d.name_vector_uuid=issue_kind(UuidKind::object);d.default_name_entry_uuid=issue_kind(UuidKind::object);
      input.name_vector_row_uuid=issue_kind(UuidKind::row);input.name_entry_row_uuid=issue_kind(UuidKind::row);
      d.kind=kind;d.object_subtype=subtype;
      d.owner_principal_uuid=bootstrap.principal_uuid;d.audit_object_uuid=audit_object;
      d.security_policy_uuid=service_identity.policy_uuid;d.owning_schema_uuid=owning_schema;d.creator_transaction_uuid=tx;
      if(root_parent){d.root_placement=true;d.root_parent_uuid=*root_parent;}
      input.language_uuid=*language;
      input.name_text=std::move(name);
      input.name_collision_policy_uuid=generated.name_collision_policy_uuid;input.dialect_profile_uuid=generated.dialect_profile_uuid;
      input.identifier_profile=&*profile;
      if(!identities_ok){units_ok=false;return nullptr;}
      // Q130 (SB_NATIVE_CREATE_NAMES_UNDER_PACK_PROFILE): the builder refuses
      // a name longer than the profile's maximum (unchanged); say which kind.
      // Part B S6: over the ENGINE name capacity (4096 bytes), not the profile's maximum (no longer enforced).
      if(c::AdmitCatalogIdentifierText(input.name_text)==c::CatalogIdentifierKeyError::text_too_long)
        result.name_over_profile_maximum=naming;
      auto built=BuildBootstrapNamedCreationUnit(input);
      if(!built.ok()){units_ok=false;return nullptr;}
      units.push_back(std::move(built.unit));return &units.back();
    };
    const auto uuid_text=[](const Uuid& id){return scratchbird::core::uuid::UuidToString(id);};

    // SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, owner decisions 2026-12-02 Q1 a). The creation policy
    // provisions UTF-8 and that charset's REGISTERED default collation from the initial resource pack (spec chapter 12,
    // "Node creation charset and collation selection", standalone path). The pack is read once, here; only the pair is
    // kept: two name-less definition rows (subtypes 60 / 61, relation role 1, under sys.catalog) whose identities this create issues,
    // their names (the pack's canonical names, data, in the database's default language) and the database record V3
    // `text_defaults` that cites them (source: creation_policy, source object: the policy pack row, generation: the pack's
    // generation: NOT YET CONFIRMED by the owner). Nothing here is a name: the pack's text is looked up as DATA to find the
    // pair; the rows hold UUIDs and constants. (Was: a native image held no charset or collation row.)
    struct TextDefaultsPlan {
      Uuid charset_uuid,collation_uuid;
      c::CatalogTextCharsetDefinition charset;
      c::CatalogTextCollationDefinition collation;
      std::string charset_name,collation_name;
      c::CatalogDatabaseTextDefaults defaults;
    };
    std::optional<TextDefaultsPlan> text_plan;
    // SB_NATIVE_RESOURCE_ARTIFACTS (owner 2026-12-15 Q1): the WHOLE pack, kept from the one load here, is stored in the database below.
    std::vector<ResourceSeedArtifact> pack_artifacts;
    std::string pack_name,pack_version,pack_content_hash;
    if(request.text_defaults_row) {
      if(request.resource_seed_pack_root.empty())return fail(E::text_defaults_assembly);
      ResourceSeedLoadConfig resource_config;
      resource_config.seed_pack_root=std::string(request.resource_seed_pack_root);
      auto loaded=LoadResourceSeedPack(resource_config);
      if(!loaded.ok()||!loaded.image.active||loaded.image.minimal_bootstrap||!loaded.image.resource_epoch)
        return fail(E::text_defaults_assembly);
      const auto& image=loaded.image;
      constexpr std::string_view kCreationPolicyCharset="UTF-8";  // the creation policy's provision (owner question: pack-declared)
      const ResourceSeedCharsetDescriptor* chosen_charset=nullptr;
      for(const auto& cs:image.charsets)if(cs.canonical_name==kCreationPolicyCharset){
        if(chosen_charset)return fail(E::text_defaults_assembly);chosen_charset=&cs;}
      if(!chosen_charset)return fail(E::text_defaults_assembly);
      // SEARCH_KEY: SB_NATIVE_UTF8_DEFAULT_UCA_TERTIARY (owner ruling B1, 2026-12-16). OLD: the charset's REGISTERED pack default
      // (`default_for_charset` and the name the pack's `default_collations` gives UTF-8, i.e. the Firebird-compatible `UTF8`
      // collation, binary order). NEW: native create selects SB_UCA_17_TERTIARY (comparison profile 4, UCA 17 root tertiary) as the
      // database's UTF-8 default; a deliberate divergence from Firebird's binary UTF8 default. The pack itself is unchanged (it still
      // names `UTF8` as UTF-8's registered default and still carries that row). Name storage and lookup never consult this
      // collation (they are byte-exact, checked 2026-12-16), so this choice changes data comparison only.
      constexpr std::string_view kCreationPolicyUtf8Collation="SB_UCA_17_TERTIARY";
      const ResourceSeedCollationDescriptor* chosen_collation=nullptr;
      for(const auto& co:image.collations)
        if(co.charset_name==chosen_charset->canonical_name&&co.canonical_name==kCreationPolicyUtf8Collation){
          if(chosen_collation)return fail(E::text_defaults_assembly);chosen_collation=&co;}
      if(!chosen_collation||!chosen_charset->family_epoch||!chosen_collation->family_epoch)return fail(E::text_defaults_assembly);
      c::CatalogTextEncodingClass encoding;
      if(chosen_charset->encoding_type=="unicode")encoding=c::CatalogTextEncodingClass::unicode;
      else if(chosen_charset->encoding_type=="multi_byte")encoding=c::CatalogTextEncodingClass::multi_byte;
      else if(chosen_charset->encoding_type=="single_byte")encoding=c::CatalogTextEncodingClass::single_byte;
      else return fail(E::text_defaults_assembly);
      std::optional<c::CatalogBootstrapPolicyPack> pack;
      for(const auto& row:seed[4])
        if(!row.name&&row.metadata.object_subtype==c::CatalogObjectSubtype::bootstrap_policy_pack) {
          const auto decoded=c::DecodeCatalogBootstrapPolicyPack(row.metadata.record.payload);
          if(!decoded.ok()||pack)return fail(E::text_defaults_assembly);
          pack=*decoded.record;
        }
      if(!pack)return fail(E::text_defaults_assembly);
      TextDefaultsPlan plan;
      plan.charset_uuid=issue_kind(UuidKind::object);plan.collation_uuid=issue_kind(UuidKind::object);
      if(!identities_ok)return fail(E::identity_failure);
      plan.charset_name=chosen_charset->canonical_name;plan.collation_name=chosen_collation->canonical_name;
      auto& cs=plan.charset;
      cs.charset_uuid=plan.charset_uuid;cs.database_uuid=database;cs.min_bytes=chosen_charset->min_bytes;
      cs.max_bytes=chosen_charset->max_bytes;cs.variable_width=chosen_charset->variable_width;cs.encoding=encoding;
      cs.default_collation_uuid=plan.collation_uuid;cs.resource_epoch=image.resource_epoch;cs.family_epoch=chosen_charset->family_epoch;
      cs.origin_transaction_uuid=tx;cs.origin_local_transaction_id=1;
      auto& co=plan.collation;
      co.collation_uuid=plan.collation_uuid;co.database_uuid=database;co.charset_uuid=plan.charset_uuid;
      co.comparison_profile=chosen_collation->comparison_profile;co.default_for_charset=true;
      // SB_NATIVE_UTF8_DEFAULT_UCA_TERTIARY: `default_for_charset` is THIS DATABASE's claim (the charset row's default collation is this
      // row; the charset-only lookup requires both), not the pack's flag. OLD: copied from the pack (true only for the pack default).
      co.case_insensitive=chosen_collation->case_insensitive;co.accent_insensitive=chosen_collation->accent_insensitive;
      co.resource_epoch=image.resource_epoch;co.family_epoch=chosen_collation->family_epoch;
      co.origin_transaction_uuid=tx;co.origin_local_transaction_id=1;
      auto& d=plan.defaults;
      d.charset_uuid={UuidKind::object,plan.charset_uuid};d.collation_uuid={UuidKind::object,plan.collation_uuid};
      d.resource_activation_epoch=image.resource_epoch;d.charset_family_epoch=chosen_charset->family_epoch;
      d.collation_family_epoch=chosen_collation->family_epoch;
      d.source=c::CatalogDatabaseTextDefaultSource::creation_policy;
      d.source_object_uuid={UuidKind::object,pack->policy_pack_uuid};d.source_generation=pack->generation;
      text_plan=std::move(plan);
      pack_name=image.seed_pack_name;pack_version=image.seed_pack_version;pack_content_hash=image.content_hash;
      pack_artifacts=std::move(loaded.image.artifacts);
    }

    // Database and primary filespace (filespace_0, owner 2026-10-30).
    // SB_ONE_DATABASE_UUID: the database row's key is the database UUID.
    naming=NativeCreateNameClass::database;
    auto* database_unit=unit(database,CatalogRecordKind::database,c::CatalogObjectSubtype::database,{},Uuid{},std::string(request.database_name));
    naming=NativeCreateNameClass::filespace;
    auto* filespace_unit=unit(filespace_object,CatalogRecordKind::filespace,c::CatalogObjectSubtype::filespace,{},database,"filespace_0");
    if(!units_ok)return fail(E::database_assembly);
    database_unit->Bind();filespace_unit->Bind();
    NativeInitialDatabaseRequest database_request{&construction,request.datatype_cohort,*language,
        database_unit->Input(),{6,1024*1024}};
    if(text_plan)database_request.text_defaults=text_plan->defaults;  // SB_NATIVE_TEXT_DEFAULTS
    const auto database_records=AssembleNativeInitialDatabaseFilespaceRecords({database_request,filespace_unit->Input()});
    if(!database_records.ok()){result.database_error=database_records.error;result.name_error=database_records.name_error;
      return fail(E::database_assembly);}
    for(const auto& row:database_records.records->definitions)seed[0].push_back(row);
    for(const auto& row:database_records.records->names)seed[1].push_back(row);
    const auto database_definition=std::find_if(database_records.records->definitions.begin(),database_records.records->definitions.end(),
        [](const auto& row){return row.metadata.record.header.kind==CatalogRecordKind::database;});
    if(database_definition==database_records.records->definitions.end())return fail(E::database_assembly);

    // The schema tree.
    naming=NativeCreateNameClass::schema;
    std::array<c::CatalogSchemaDefinition,28> schema_definitions{};
    std::array<BootstrapNamedCreationUnit*,28> schema_units{};
    for(std::size_t i=0;i<tree.size();++i) {
      const auto& node=tree[i];
      const bool root=node.parent<0;
      schema_units[i]=unit(schema_objects[i],CatalogRecordKind::schema,c::CatalogSchemaSubtype(node.type),
          root?Uuid{}:schema_objects[node.parent],root?std::optional<Uuid>{database}:std::nullopt,std::string(node.label));
      if(!units_ok)return fail(E::schema_assembly);
      auto& s=schema_definitions[i];
      s.schema_object_uuid={UuidKind::object,schema_objects[i]};
      s.database_catalog_object_uuid={UuidKind::object,database};  // SB_ONE_DATABASE_UUID
      if(!root)s.parent_schema_uuid={UuidKind::object,schema_objects[node.parent]};
      s.schema_type=node.type;s.permissions_policy_uuid={UuidKind::object,service_identity.policy_uuid};
      s.origin_transaction_uuid=tx;s.origin_local_transaction_id=1;
    }
    std::array<c::CatalogInitialSchemaInput,28> schema_inputs{};
    for(std::size_t i=0;i<tree.size();++i){
      auto& u=*schema_units[i];u.Bind();const auto in=u.Input();
      schema_inputs[i]={&schema_definitions[i],in.definition,in.vector_metadata,in.vector,in.entries};
    }
    const auto schema_records=c::AssembleLocalInitialSchemaRecords(database,database_definition->metadata,tx,
        *language,schema_inputs,{3*28,1024*1024});
    if(!schema_records.ok()){result.schema_error=schema_records.error;result.name_error=schema_records.name_error;
      return fail(E::schema_assembly);}
    for(const auto& row:schema_records.records->definitions)seed[0].push_back(row);
    for(const auto& row:schema_records.records->names)seed[1].push_back(row);

    // SB_CATALOG_NATIVE_AGENT_RECORDS (3c-3): the agent bootstrap declarations
    // under sys.agents as typed records, never the text record (65824, legacy
    // create only). The builder's key=value text is read once, here, by the
    // boundary adapters. Each policy is two objects: the policy record (named
    // by its policy_name) and its family's config record (its own identity,
    // named by its UUID text, as other unaddressed rows); each registration is
    // one object named by its profile_name.
    std::vector<c::CatalogNamedCreationInput> named;
    naming=NativeCreateNameClass::agent;
    {
      std::vector<BootstrapNamedCreationUnit*> agent_units;agent_units.reserve(2*declarations.size());
      const auto& verification=families.identities->verification_descriptors;
      if(verification.size()<4)return fail(E::agent_assembly);
      for(std::size_t i=0;i<declarations.size();++i) {
        const auto& declaration=declarations[i];
        std::vector<c::NativeAgentPropertyTag> top,config;
        for(std::string_view body=declaration.properties;!body.empty();){
          const auto end=body.find('\n');if(end==body.npos)return fail(E::agent_assembly);
          const auto line=body.substr(0,end);const auto equal=line.find('=');
          if(!equal||equal==line.npos)return fail(E::agent_assembly);
          const auto key=line.substr(0,equal),value=line.substr(equal+1);
          if(key.starts_with("config."))config.push_back({key.substr(7),value});else top.push_back({key,value});
          body.remove_prefix(end+1);
        }
        const auto text=[&](std::string_view key)->std::string{
          for(const auto& t:top)if(t.key==key)return std::string(t.value);return {};};
        const bool is_policy=declaration.kind==agent_catalog::AgentBootstrapDefinitionKind::policy;
        std::vector<scratchbird::core::platform::byte> payload;
        if(is_policy){
          auto adapted=c::NativeAgentPolicyFromTags(top);
          if(!adapted.ok()||adapted.record->agent_type!=declaration_types[i]||declaration.primary_policy_index!=i)
            return fail(E::agent_assembly);
          auto r=*adapted.record;
          r.definition_uuid=r.policy_uuid=declaration_ids[i];r.database_uuid=database;
          r.origin_transaction_uuid=tx;r.origin_local_transaction_id=1;r.generation=1;
          // The coordinator's startup verification: the pack's repair,
          // quarantine and salvage policies and its evidence policy, in that
          // declared order (native_verification_policies.json), all three levels.
          if(r.agent_type==c::CatalogAgentType::agent_coordinator)
            r.startup_verification=c::CatalogAgentStartupVerificationSelection{
                verification[0].policy_uuid,verification[1].policy_uuid,verification[2].policy_uuid,verification[3].policy_uuid,3};
          auto encoded=c::EncodeNativeAgentPolicy(r);
          const auto configured=c::EncodeNativeAgentConfigFromTags(config,r);
          if(!encoded.ok()||!configured.ok())return fail(E::agent_assembly);
          payload=std::move(encoded.bytes);
          const auto config_id=issue_kind(UuidKind::object);
          // Owner Q75 = 1 (2026-11-12): named from its policy, "<policy_name> config".
          auto* cu=unit(config_id,CatalogRecordKind::policy,c::CatalogObjectSubtype::agent_policy_config,sys_agents,
              std::nullopt,text("policy_name")+" config");
          if(!units_ok)return fail(E::agent_assembly);
          cu->definition.record.payload.assign(configured.bytes.begin(),configured.bytes.end());
          agent_units.push_back(cu);
        }else{
          if(!config.empty())return fail(E::agent_assembly);
          auto adapted=c::NativeAgentRegistrationFromTags(top);
          if(!adapted.ok()||adapted.record->agent_type!=declaration_types[i])return fail(E::agent_assembly);
          auto r=*adapted.record;
          r.definition_uuid=declaration_ids[i];r.database_uuid=database;
          r.policy_uuid=declaration_ids.at(declaration.primary_policy_index);
          r.origin_transaction_uuid=tx;r.origin_local_transaction_id=1;r.generation=1;
          auto encoded=c::EncodeNativeAgentRegistration(r);
          if(!encoded.ok())return fail(E::agent_assembly);
          payload=std::move(encoded.bytes);
        }
        // Reference names (3c-3, like 3a/3b): the builder's policy_name and
        // profile_name text, carried to the names table and nowhere else.
        auto name=text(is_policy?"policy_name":"profile_name");
        if(name.empty())return fail(E::agent_assembly);
        auto* u=unit(declaration_ids[i],is_policy?CatalogRecordKind::policy:CatalogRecordKind::config_profile,
            is_policy?c::CatalogObjectSubtype::agent_policy:c::CatalogObjectSubtype::agent_registration,sys_agents,std::nullopt,std::move(name));
        if(!units_ok)return fail(E::agent_assembly);
        u->definition.record.payload.assign(payload.begin(),payload.end());
        agent_units.push_back(u);
      }
      if(!identities_ok)return fail(E::identity_failure);
      for(auto* u:agent_units){u->Bind();named.push_back(u->Input());}
      auto agent_records=c::AssembleLocalNamedCreationRecords(database,tx,*language,named,
          {3*agent_units.size(),8*1024*1024});
      if(!agent_records.ok()){result.name_error=agent_records.error;return fail(E::agent_assembly);}
      for(auto& row:agent_records.records->definitions)seed[4].push_back(std::move(row));
      for(auto& row:agent_records.records->names)seed[1].push_back(std::move(row));
    }

    // SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT (plan 32, owner rulings 2026-11-14 Q116-Q121 and 2026-11-29). The GENESIS
    // policy snapshot: an immutable subtype-59 row, keyed by the policy-snapshot UUID this create minted and bound into
    // its issuer (so the issuer's binding and the stored row agree), written in the same image as the policy rows it
    // digests and as transaction 1's header, which cites it at +112 (durable before cited: the row and the header
    // are one create image). "Policy generation" is the policy PACK generation. The row-set digest covers the seeded
    // policy-family rows (IsCatalogPolicySnapshotSeededSubtype) by (object UUID, row UUID); open verification
    // recomputes it. (Was: the snapshot UUID was minted and bound, never stored.)
    if(write_policy_snapshot) {
      std::optional<c::CatalogBootstrapPolicyPack> snapshot_pack;
      std::vector<std::pair<Uuid,Uuid>> snapshot_rows;
      for(const auto& row:seed[4]) {
        const auto& m=row.metadata;
        if(row.name||m.record.header.kind!=CatalogRecordKind::policy||!c::IsCatalogPolicySnapshotSeededSubtype(m.object_subtype))continue;
        snapshot_rows.emplace_back(m.record.header.object_uuid.value,m.record.header.row_uuid.value);
        if(m.object_subtype==c::CatalogObjectSubtype::bootstrap_policy_pack) {
          const auto decoded=c::DecodeCatalogBootstrapPolicyPack(m.record.payload);
          if(!decoded.ok()||snapshot_pack)return fail(E::policy_assembly);
          snapshot_pack=*decoded.record;
        }
      }
      if(!snapshot_pack)return fail(E::policy_assembly);
      const auto digest=c::DigestCatalogPolicySnapshotRowSet(snapshot_rows);
      if(!digest.ok)return fail(E::policy_assembly);
      c::CatalogPolicySnapshot snapshot;
      snapshot.snapshot_uuid=issuer.binding().policy_snapshot_uuid;snapshot.database_uuid=database;
      snapshot.policy_generation=snapshot_pack->generation;snapshot.policy_pack_uuid=snapshot_pack->policy_pack_uuid;
      snapshot.pack_content_sha256=snapshot_pack->content_sha256;
      snapshot.policy_row_count=digest.count;snapshot.policy_rows_sha256=digest.sha256;
      snapshot.origin_transaction_uuid=tx;snapshot.origin_local_transaction_id=1;
      std::array<scratchbird::core::platform::byte,512> snapshot_backing;
      const auto snapshot_payload=c::EncodeCatalogPolicySnapshotInto(snapshot,snapshot_backing);
      if(!snapshot_payload.ok())return fail(E::policy_assembly);
      naming=NativeCreateNameClass::policy_cohort;
      auto* snapshot_unit=unit(snapshot.snapshot_uuid,CatalogRecordKind::policy,c::CatalogObjectSubtype::policy_snapshot,
          sys_configuration,std::nullopt,uuid_text(snapshot.snapshot_uuid));
      if(!units_ok)return fail(E::policy_assembly);
      snapshot_unit->definition.record.payload.assign(snapshot_payload.bytes.begin(),snapshot_payload.bytes.end());
      snapshot_unit->Bind();
      named.clear();named.push_back(snapshot_unit->Input());
      auto snapshot_records=c::AssembleLocalNamedCreationRecords(database,tx,*language,named,{3,1024*1024});
      if(!snapshot_records.ok()){result.name_error=snapshot_records.error;return fail(E::policy_assembly);}
      for(auto& row:snapshot_records.records->definitions)seed[4].push_back(std::move(row));
      for(auto& row:snapshot_records.records->names)seed[1].push_back(std::move(row));
    }

    // SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS: the two definition rows and their names, in the same image as the database record
    // that cites them (durable before cited). Relation role 1, under sys.catalog, as the datatype rows; owned by the bootstrap principal.
    if(text_plan) {
      naming=NativeCreateNameClass::text_resource;
      std::array<scratchbird::core::platform::byte,256> charset_backing,collation_backing;
      const auto charset_payload=c::EncodeCatalogTextCharsetDefinitionInto(text_plan->charset,charset_backing);
      const auto collation_payload=c::EncodeCatalogTextCollationDefinitionInto(text_plan->collation,collation_backing);
      if(!charset_payload.ok()||!collation_payload.ok())return fail(E::text_defaults_assembly);
      auto* charset_unit=unit(text_plan->charset_uuid,CatalogRecordKind::charset,c::CatalogObjectSubtype::text_charset_definition,
          sys_catalog,std::nullopt,text_plan->charset_name);
      auto* collation_unit=unit(text_plan->collation_uuid,CatalogRecordKind::collation,c::CatalogObjectSubtype::text_collation_definition,
          sys_catalog,std::nullopt,text_plan->collation_name);
      if(!units_ok||!charset_unit||!collation_unit)return fail(E::text_defaults_assembly);
      charset_unit->definition.record.payload.assign(charset_payload.bytes.begin(),charset_payload.bytes.end());
      collation_unit->definition.record.payload.assign(collation_payload.bytes.begin(),collation_payload.bytes.end());
      charset_unit->Bind();collation_unit->Bind();
      named.clear();named.push_back(charset_unit->Input());named.push_back(collation_unit->Input());
      auto text_records=c::AssembleLocalNamedCreationRecords(database,tx,*language,named,{6,1024*1024});
      if(!text_records.ok()){result.name_error=text_records.error;return fail(E::text_defaults_assembly);}
      for(auto& row:text_records.records->definitions)seed[0].push_back(std::move(row));
      for(auto& row:text_records.records->names)seed[1].push_back(std::move(row));
    }

    naming=NativeCreateNameClass::datatype;  // Q130
    // SB_NATIVE_BUILTIN_DATATYPE_DOMAIN_ROWS (content parity, 2026-11-05): one
    // row per built-in datatype and one per system domain, under sys.catalog,
    // in the relation that holds the database, filespace and schemas. Fixed
    // values: the object identities are constants (the manifest's descriptor
    // UUID; SystemDomainUuid of the type code); only the row, name-vector and
    // name-entry identities are issued. Addressed by name, so each carries its
    // real name (legacy create's spellings), in the default language.
    {
      namespace dt=scratchbird::core::datatypes;
      const auto manifest=dt::LoadCurrentCoreDatatypeCatalogManifest();
      const auto& builtins=dt::BuiltinDatatypeDescriptors();
      if(!manifest.ok()||manifest.manifest.descriptor_rows.size()!=builtins.size())return fail(E::datatype_assembly);
      named.clear();std::vector<BootstrapNamedCreationUnit*> type_units;type_units.reserve(2*builtins.size());
      using Flag=c::BuiltinDatatypeFlag;
      for(std::size_t i=0;i<builtins.size();++i) {
        const auto& b=builtins[i];const auto& row=manifest.manifest.descriptor_rows[i];
        if(row.type_id!=b.type_id||row.descriptor_uuid.kind!=UuidKind::object)return fail(E::datatype_assembly);
        c::CatalogBuiltinDatatypeDescriptor d;
        d.descriptor_uuid=row.descriptor_uuid.value;d.database_uuid=database;d.generation=row.descriptor_epoch;
        d.catalog_epoch=manifest.manifest.catalog_epoch;d.type_code=static_cast<scratchbird::core::platform::u64>(b.type_id);
        d.family_code=static_cast<scratchbird::core::platform::u64>(b.family);
        d.width_class_code=static_cast<scratchbird::core::platform::u64>(b.width_class);
        d.bit_width=b.bit_width;d.default_precision=b.default_precision;d.default_scale=b.default_scale;
        d.flags=(b.nullable_allowed?static_cast<scratchbird::core::platform::u64>(Flag::nullable_allowed):0)|
            (b.descriptor_authoritative?static_cast<scratchbird::core::platform::u64>(Flag::descriptor_authoritative):0)|
            (b.reference_name_is_alias_only?static_cast<scratchbird::core::platform::u64>(Flag::reference_name_is_alias_only):0)|
            (b.requires_mandatory_library?static_cast<scratchbird::core::platform::u64>(Flag::requires_mandatory_library):0);
        d.origin_transaction_uuid=d.creating_transaction_uuid=tx;d.origin_local_transaction_id=d.creating_local_transaction_id=1;
        c::CatalogSystemDomain s;
        s.domain_uuid=c::SystemDomainUuid(static_cast<scratchbird::core::platform::u32>(b.type_id));s.database_uuid=database;
        s.generation=1;s.kind=c::SystemDomainKind::system_domain;s.base_descriptor_uuid=d.descriptor_uuid;
        s.base_descriptor_generation=d.generation;
        s.flags=static_cast<scratchbird::core::platform::u64>(c::SystemDomainFlag::descriptor_authoritative);
        s.origin_transaction_uuid=s.creating_transaction_uuid=tx;s.origin_local_transaction_id=s.creating_local_transaction_id=1;
        const auto datatype_payload=c::EncodeCatalogBuiltinDatatypeDescriptor(d);
        const auto domain_payload=c::EncodeCatalogSystemDomain(s);
        if(!datatype_payload.ok()||!domain_payload.ok())return fail(E::datatype_assembly);
        auto* du=unit(d.descriptor_uuid,CatalogRecordKind::datatype_descriptor,c::kBuiltinDatatypeDescriptorSubtype,
            sys_catalog,std::nullopt,b.stable_name);
        if(!units_ok)return fail(E::datatype_assembly);
        du->definition.record.payload.assign(datatype_payload.bytes.begin(),datatype_payload.bytes.end());
        auto* su=unit(s.domain_uuid,CatalogRecordKind::domain,c::kSystemDomainSubtype,sys_catalog,std::nullopt,
            std::string("SYS_DOMAIN_")+dt::CanonicalTypeName(b.type_id));
        if(!units_ok)return fail(E::datatype_assembly);
        su->definition.record.payload.assign(domain_payload.bytes.begin(),domain_payload.bytes.end());
        type_units.push_back(du);type_units.push_back(su);
      }
      for(auto* u:type_units){u->Bind();named.push_back(u->Input());}
      auto type_records=c::AssembleLocalNamedCreationRecords(database,tx,*language,named,
          {3*type_units.size(),2*1024*1024});
      if(!type_records.ok()){result.name_error=type_records.error;return fail(E::datatype_assembly);}
      for(auto& row:type_records.records->definitions)seed[0].push_back(std::move(row));
      for(auto& row:type_records.records->names)seed[1].push_back(std::move(row));
    }

    // The construction intent record (role 6, unnamed by its family's rule).
    {
      std::array<scratchbird::core::platform::byte,c::kCatalogConstructionIntentMaxBytes> bytes;
      const auto encoded=c::EncodeCatalogConstructionIntentInto(*audit.event,bytes);
      if(!encoded.ok())return fail(E::audit_failure);
      c::CatalogMetadataVersion m=database_definition->metadata;
      m.record.header.kind=CatalogRecordKind::audit_evidence;
      m.record.header.object_uuid={UuidKind::object,audit_object};m.record.header.row_uuid=audit.row_uuid;
      m.record.header.parent_uuid={UuidKind::object,sys_audit};m.owning_schema_uuid={UuidKind::schema,sys_audit};
      // SB_CATALOG_NO_NAME_REFERENCE (owner Q248 = 1, 2026-11-16; Q261(b) = 1, 2026-11-18): (was: default_name_uuid, then name_vector_uuid, cleared here).
      m.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::node_construction_intent;
      m.audit_uuid=m.record.header.object_uuid;
      m.record.payload.assign(reinterpret_cast<const char*>(encoded.bytes.data()),encoded.bytes.size());
      seed[5].push_back({std::move(m),{}});
    }

    // SB_AUDIT_CHAIN_ANCHOR / SB_AUDIT_CHAIN_GENESIS_PAGE (durable writers P2, owner 2026-12-04): the audit chain's identity, its
    // genesis entry (ordinal 0, kind genesis, no predecessor, citing the construction transaction) and the ONE anchor row, role 6,
    // unnamed, written at create. The anchor's first_page is a provisional value the workspace replaces with the planned page.
    std::optional<NativeCreationAuditChainSeed> chain_seed;
    {
      const auto chain_uuid=issue_kind(UuidKind::object),genesis_uuid=issue_kind(UuidKind::object),anchor_row=issue_kind(UuidKind::row);
      if(!identities_ok)return fail(E::identity_failure);
      page::AuditEntry genesis;
      genesis.kind=static_cast<std::uint16_t>(page::AuditEntryKind::genesis);genesis.ordinal=0;genesis.entry_uuid=genesis_uuid;
      genesis.event_time_utc_us=audit.event->event_time_utc_us;genesis.flags=page::kAuditFlagFinalInTxn;
      genesis.transaction_uuid=tx.value;genesis.transaction_order=1;
      genesis.subject_a_uuid=database;genesis.subject_b_uuid=filespace;genesis.agent_instance_uuid=request.engine_uuid;
      NativeCreationAuditChainSeed seed_value;seed_value.chain_uuid=chain_uuid;
      if(page::EncodeAuditEntry(genesis,std::span<std::uint8_t,512>(seed_value.genesis_entry.data(),512))!=page::AuditChainCode::none)
        return fail(E::audit_failure);
      c::CatalogAuditChainAnchor anchor;
      anchor.chain_uuid=chain_uuid;anchor.database_uuid=database;anchor.filespace_uuid=filespace;anchor.genesis_entry_uuid=genesis_uuid;
      anchor.origin_transaction_uuid=tx;anchor.first_page=1;  // provisional (replaced by the workspace), see above
      anchor.page_size=request.page_size_bytes;anchor.hash_algorithm_id=page::kAuditHashAlgorithmSha256;
      anchor.geometry_id=page::kAuditGeometryV1;anchor.genesis_time_utc_us=genesis.event_time_utc_us;
      std::copy_n(seed_value.genesis_entry.begin()+416,32,anchor.genesis_entry_hash.begin());
      std::array<scratchbird::core::platform::byte,c::kCatalogAuditChainAnchorMaxBytes> anchor_bytes;
      const auto anchor_encoded=c::EncodeCatalogAuditChainAnchorInto(anchor,anchor_bytes);
      if(!anchor_encoded.ok())return fail(E::audit_failure);
      c::CatalogMetadataVersion m=database_definition->metadata;
      m.record.header.kind=CatalogRecordKind::audit_evidence;
      m.record.header.object_uuid={UuidKind::object,chain_uuid};m.record.header.row_uuid={UuidKind::row,anchor_row};
      m.record.header.parent_uuid={UuidKind::object,sys_audit};m.owning_schema_uuid={UuidKind::schema,sys_audit};
      m.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::audit_chain_anchor;
      m.audit_uuid={UuidKind::object,audit_object};
      m.record.payload.assign(reinterpret_cast<const char*>(anchor_encoded.bytes.data()),anchor_encoded.bytes.size());
      seed[5].push_back({std::move(m),{}});
      chain_seed=std::move(seed_value);
    }

    // SEARCH_KEY: SB_NATIVE_RESOURCE_ARTIFACTS (collation in the database, owner 2026-12-15 Q1). The WHOLE initial resource pack is
    // stored in the database: per artifact (in the pack's order) its RSAC v1 fragments go to the workspace, which writes them to a
    // private chain of content pages (type 0x0014) right after the control block, and one 65577 row (kind resource_artifact 41,
    // subtype resource_artifact, role 3, unnamed) describes them; one 65578 bundle selection row (kind resource_bundle 40, subtype
    // resource_bundle_selection, role 3, unnamed) holds the order and the cohort SHA-256. The artifact rows' heads are provisional
    // here (page 1, one page): the workspace binds the actual head page, its SHA-256 and the page count before encoding the catalog.
    // The open loads the Unicode tables from these bytes and never reads the seed-pack path. The pack's text fields (paths, names,
    // versions) are DATA inside the RSAC body and the bundle row, never identifiers. Unnamed: NOT YET CONFIRMED by the owner (the subtype codes 64/65 are confirmed, 2026-12-16; namelessness is not).
    std::optional<NativeCreationResourceArtifacts> resource_input;
    if(text_plan) {
      if(pack_artifacts.empty()||pack_artifacts.size()>c::kCatalogResourceBundleMaximumArtifacts)return fail(E::text_defaults_assembly);
      const Uuid bundle_uuid=issue_kind(UuidKind::object);
      if(!identities_ok)return fail(E::identity_failure);
      NativeCreationResourceArtifacts input;input.reserve(pack_artifacts.size());
      std::vector<c::CatalogResourceCohortEntry> cohort;cohort.reserve(pack_artifacts.size());
      c::CatalogResourceBundleSelection bundle;
      bundle.bundle_uuid=bundle_uuid;bundle.database_uuid=database;bundle.package_name=pack_name;bundle.package_version=pack_version;
      bundle.content_hash=pack_content_hash;bundle.construction_transaction_uuid=tx;bundle.creator_transaction_number=1;
      bundle.resource_epoch=1;bundle.database_catalog_object_uuid=database;  // SB_ONE_DATABASE_UUID (owner Q111 = 1)
      const auto row_metadata=[&](CatalogRecordKind kind,c::CatalogObjectSubtype subtype,const Uuid& object,const Uuid& parent,
          std::span<const scratchbird::core::platform::byte> payload)->std::optional<c::CatalogMetadataVersion>{
        const Uuid row=issue_kind(UuidKind::row);
        if(!identities_ok)return std::nullopt;
        c::CatalogMetadataVersion m=database_definition->metadata;
        m.record.header.kind=kind;
        m.record.header.object_uuid={UuidKind::object,object};m.record.header.row_uuid={UuidKind::row,row};
        m.record.header.parent_uuid={UuidKind::object,parent};m.owning_schema_uuid={UuidKind::schema,sys_catalog};
        m.object_subtype=subtype;m.audit_uuid={UuidKind::object,audit_object};m.resource_epoch=1;
        m.record.payload.assign(reinterpret_cast<const char*>(payload.data()),payload.size());
        return m;
      };
      for(auto& artifact:pack_artifacts) {
        artifact.artifact_uuid=issue_kind(UuidKind::object);
        if(!identities_ok)return fail(E::identity_failure);
        NativeCreationResourceArtifact placed;placed.artifact_uuid=artifact.artifact_uuid;
        if(!artifact.content||!scratchbird::core::resources::EncodeResourceSeedArtifactContent(artifact,&placed.fragments)||
            placed.fragments.empty())return fail(E::text_defaults_assembly);
        std::vector<scratchbird::core::hash::HashDigestSegment> body_parts;body_parts.reserve(placed.fragments.size());
        u64 body_bytes=0;
        for(const auto& fragment:placed.fragments){
          body_parts.push_back({reinterpret_cast<const scratchbird::core::platform::byte*>(fragment.data())+48,fragment.size()-48});
          body_bytes+=fragment.size()-48;
        }
        const auto body_sha=scratchbird::core::hash::ComputeSha256DigestPartsNative(body_parts.data(),body_parts.size());
        const auto content_sha=scratchbird::core::hash::ComputeSha256DigestNative(
            reinterpret_cast<const scratchbird::core::platform::byte*>(artifact.content->data()),artifact.content->size());
        if(!body_sha.ok()||!content_sha.ok())return fail(E::text_defaults_assembly);
        c::CatalogResourceArtifact r;
        r.artifact_uuid=artifact.artifact_uuid;r.bundle_uuid=bundle_uuid;r.family=static_cast<u64>(artifact.family);
        r.content_bytes=artifact.content->size();r.content_sha256=content_sha.digest;r.resource_epoch=1;r.creator_transaction_number=1;
        r.filespace_uuid=filespace;r.page_size_profile_uuid=request.page_size_profile_uuid;
        r.head_page_number=1;r.head_page_generation=1;r.page_count=1;  // provisional: bound by the workspace
        r.fragment_count=placed.fragments.size();r.body_bytes=body_bytes;r.body_sha256=body_sha.digest;
        std::array<scratchbird::core::platform::byte,c::kCatalogResourceArtifactPayloadBytes> payload;
        const auto encoded=c::EncodeCatalogResourceArtifactInto(r,payload);
        if(!encoded.ok())return fail(E::text_defaults_assembly);
        auto m=row_metadata(CatalogRecordKind::resource_artifact,c::CatalogObjectSubtype::resource_artifact,r.artifact_uuid,bundle_uuid,encoded.bytes);
        if(!m)return fail(E::identity_failure);
        seed[2].push_back({std::move(*m),{}});
        cohort.push_back({r.artifact_uuid,r.content_sha256,r.body_sha256,r.family,r.body_bytes,r.content_bytes});
        bundle.ordered_artifacts.push_back(r.artifact_uuid);
        input.push_back(std::move(placed));
        // The fragments carry the bytes now; the pack's copy is released.
        artifact.content.reset();
      }
      const auto cohort_sha=c::ComputeCatalogResourceCohortSha256(cohort);
      if(!cohort_sha)return fail(E::text_defaults_assembly);
      bundle.cohort_sha256=*cohort_sha;
      const auto bundle_payload=c::EncodeCatalogResourceBundleSelection(bundle);
      if(!bundle_payload)return fail(E::text_defaults_assembly);
      auto m=row_metadata(CatalogRecordKind::resource_bundle,c::CatalogObjectSubtype::resource_bundle_selection,bundle_uuid,database,*bundle_payload);
      if(!m)return fail(E::identity_failure);
      seed[2].push_back({std::move(*m),{}});
      std::vector<ResourceSeedArtifact>().swap(pack_artifacts);
      resource_input=std::move(input);
    }

    naming=NativeCreateNameClass::index;  // Q130
    // The catalog index profile and dependency-map rows (owner decision
    // 2026-11-04, option a), for every non-empty relation, under sys.catalog.
    // SB_NATIVE_COMMENT_RELATION (owner Q77 = 2): the comments relation (role
    // 7) is empty at create (no comments, owner 2026-11-13) and indexed all the
    // same, so a comment insert can grow it; it and the names relation take
    // their constant identities.
    NativeCatalogIndexRowsRequest index_request{database,tx,1,{}};
    for(unsigned i=0;i<page::kNativeCatalogRelationRoles;++i)if(!seed[i].empty()||i==4||i==6)
      index_request.roles[i]=NativeCatalogIndexRoleIdentities{i==1||i==6?Uuid{}:issue_kind(UuidKind::object),
          issue_kind(UuidKind::object),issue_kind(UuidKind::object)};
    // SB_NATIVE_NAME_TREES (owner 2026-11-09): every database has the two
    // name trees over its names relation; their indexes and maps are issued.
    index_request.name_trees=NativeCatalogNameTreeIdentities{issue_kind(UuidKind::object),issue_kind(UuidKind::object),
        issue_kind(UuidKind::object),issue_kind(UuidKind::object)};
    // SB_NATIVE_COMMENT_TREE (2026-11-13): and the comments relation's
    // (target, language) tree, empty at create; its index and map are issued.
    index_request.comment_tree=NativeCatalogCommentTreeIdentities{issue_kind(UuidKind::object),issue_kind(UuidKind::object)};
    if(!identities_ok)return fail(E::identity_failure);
    auto index_rows=BuildNativeCatalogIndexRows(index_request);
    if(!index_rows.ok())return fail(E::index_failure);
    {
      named.clear();std::vector<BootstrapNamedCreationUnit*> index_units;
      for(const auto& row:index_rows.rows) {
        auto* u=unit(row.object_uuid,CatalogRecordKind::config_profile,row.object_subtype,sys_catalog,std::nullopt,uuid_text(row.object_uuid));
        if(!units_ok)return fail(E::index_failure);
        u->definition.record.payload=row.payload;index_units.push_back(u);
      }
      for(auto* u:index_units){u->Bind();named.push_back(u->Input());}
      auto index_records=c::AssembleLocalNamedCreationRecords(database,tx,*language,named,{64,1024*1024});
      if(!index_records.ok()){result.name_error=index_records.error;return fail(E::index_failure);}
      for(auto& row:index_records.records->definitions)seed[4].push_back(std::move(row));
      for(auto& row:index_records.records->names)seed[1].push_back(std::move(row));
    }
    for(auto& relation:seed)for(auto& row:relation)row.metadata.audit_uuid={UuidKind::object,audit_object};
    // SEARCH_KEY: SB_NATIVE_CREATE_NAME_COLLISION (owner Q178 = 1,
    // 2026-11-14). The plan holds every name it writes to the collision
    // policy it writes, before the open: the one naming collision policy body
    // in the plan's rows, each active name entry bound by its object kind to
    // that body's group, and the entries of one group compared by
    // SB_NAME_COLLISION_ORDER under the group's lanes, as startup verification
    // (VerifyNativeCatalogNamingCollisions) and the catalog writer do. A
    // collision refuses name_collision and says whose name it was (the
    // database name, a principal name, else a built-in name); the pre-plan
    // principal check (Q152/Q153/Q176) is the first line, this the second.
    // (Was: the create workspace wrote the name rows with no collision check:
    // a database named sys, the schema's name in the same scope, created, and
    // the file was then refused at startup verification's duplicate_name.)
    {
      std::optional<c::CatalogNamingCollisionPolicyBody> body;
      for(const auto& relation:seed)for(const auto& row:relation) {
        if(row.name||row.metadata.object_subtype!=c::CatalogObjectSubtype::naming_collision_policy_body)continue;
        auto decoded=c::DecodeCatalogNamingCollisionPolicy(row.metadata.record.payload);
        if(!decoded.ok()||body)return fail(E::policy_assembly);
        body=std::move(*decoded.record);
      }
      if(!body)return fail(E::policy_assembly);
      const auto classes=std::span(body->classes).first(body->class_count);
      const auto groups=std::span(body->groups).first(body->group_count);
      // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): each entry's own lane derived
      // under its identifier profile, from the plan's own profile records.
      std::map<Uuid,c::CatalogIdentifierResolutionProfile> profiles;
      for(const auto& relation:seed)for(const auto& row:relation)
        if(!row.name&&c::IsCatalogIdentifierProfilePayload(row.metadata.record.payload))
          if(auto decoded=c::DecodeCatalogIdentifierProfile(row.metadata.record.payload);decoded.ok())
            profiles.emplace(decoded.record->profile_uuid,std::move(*decoded.record));
      std::vector<std::vector<c::CatalogNameEntryView>> grouped(groups.size());
      std::vector<std::vector<c::CatalogNameDerivedText>> lanes(groups.size());
      for(const auto& row:seed[1]) {
        if(!row.name)continue;
        const auto* entry=std::get_if<c::CatalogNameEntry>(&*row.name);
        if(!entry||entry->lifecycle_state!=c::CatalogNameLifecycle::active)continue;
        const auto binding=std::find_if(classes.begin(),classes.end(),[&](const auto& b){return b.kind==entry->object_kind;});
        if(binding==classes.end())continue;  // a kind the policy does not bind collides with nothing
        const auto group=std::find_if(groups.begin(),groups.end(),[&](const auto& g){return g.group_uuid==binding->group_uuid;});
        if(group==groups.end())return fail(E::policy_assembly);
        const auto view=c::BorrowCatalogNameEntry(*entry);
        const auto profile=profiles.find(entry->identifier_profile_uuid.value);
        if(profile==profiles.end())return fail(E::policy_assembly);
        const auto keys=c::DeriveCatalogNameEntryKeys(profile->second,view);
        if(!keys.ok())return fail(E::policy_assembly);
        grouped[static_cast<std::size_t>(group-groups.begin())].push_back(view);
        lanes[static_cast<std::size_t>(group-groups.begin())].push_back(keys.own);
      }
      for(std::size_t g=0;g<groups.size();++g) {
        const auto found=FindNativeCreateNameEntryCollision(grouped[g],lanes[g],groups[g].language_lane,groups[g].key_lane);
        if(!found)continue;
        const auto is=[&](const Uuid& id){
          return grouped[g][found->first].object_uuid.value==id||grouped[g][found->second].object_uuid.value==id;};
        using N=NativeCreateNameCollisionClass;
        result.name_collision=is(database)?N::database_name:is(bootstrap.principal_uuid)?N::bootstrap_principal_name:
            is(service_identity.principal_uuid)?N::service_principal_name:N::built_in_name;
        return fail(E::name_collision);
      }
    }
    // SB_NATIVE_NAME_PATH: every name entry's path walks (SB_NATIVE_NAME_ROW_V4,
    // owner Q157 = 1: derived at read, not stored). (Was: every entry carried
    // its full path, FillNativeCreationNamePaths, before the plan sized rows.)
    if(!CheckNativeCreationNamePaths(seed))return fail(E::name_path);
    // SEARCH_KEY: SB_NATIVE_CREATE_PLANNED_NAMES (owner 2026-12-18, Q2 = option 1). The names are final here: every live
    // name row of the plan's names relation, as data (bytes as given, the quoted datum as stored), with the caller's own
    // names marked. The same rows the write writes; nothing is folded or compared. A names-only plan stops here.
    {
      using O=NativeCreatePlannedNameOrigin;
      out.planned_names.clear();
      for(const auto& row:seed[1]) {
        if(!row.name)continue;
        const auto* entry=std::get_if<c::CatalogNameEntry>(&*row.name);
        if(!entry||entry->lifecycle_state!=c::CatalogNameLifecycle::active)continue;
        NativeCreatePlannedName n;
        n.object_uuid=entry->object_uuid.value;n.scope_uuid=entry->scope_uuid.value;n.language_uuid=entry->language_uuid.value;
        n.object_kind=static_cast<std::uint16_t>(entry->object_kind);n.name=entry->raw_name_text;n.was_quoted=entry->was_quoted;
        n.quote_style=static_cast<std::uint8_t>(entry->quote_style);n.name_class=static_cast<std::uint8_t>(entry->name_class);
        n.origin=n.object_uuid==database?O::database_name:n.object_uuid==bootstrap.principal_uuid?O::bootstrap_principal_name:
            n.object_uuid==service_identity.principal_uuid?O::service_principal_name:O::built_in;
        out.planned_names.push_back(std::move(n));
      }
      // SB_CREATE_RESERVED_ROOT_NAME (owner 2026-12-19, C = 1): "ROOT", the name the service-principal check above reserves,
      // as one more planned name: never written (nil object), in the service principal's own scope and language and of its
      // kind, so the parser can hold the service principal name to it under its rule. (Was: no reserved entry.)
      {
        std::optional<NativeCreatePlannedName> reserved;
        for(const auto& n:out.planned_names)
          if(n.origin==O::service_principal_name){reserved=n;break;}
        if(reserved) {
          reserved->object_uuid=Uuid{};reserved->name="ROOT";reserved->was_quoted=false;reserved->quote_style=0;
          reserved->origin=O::reserved_service_principal_name;
          out.planned_names.push_back(std::move(*reserved));
        }
      }
      if(names_only){result.error=E::none;result.receipt.reset();return result;}
    }

    // Refuse before any write unless the hosted reader can open what this
    // writes: the credential tier for the security and configuration
    // relations, the complete-scan tier for all (SB_NATIVE_HOSTED_CATALOG_ROW_BOUND).
    {
      const auto plan=detail::PlanNativeCreationCatalogLayout(request.page_size_bytes,0,request.total_pages,
          request.maximum_retained_image_bytes,seed,index_rows.indexes,true,index_rows.comment_tree.has_value(),true,true);
      // Q144 (SB_NATIVE_CREATE_CAPACITY_BOUND): the bound is carried out.
      if(!plan.ok()){result.capacity_bound=plan.bound;
        return fail(plan.error==detail::NativeCreationLayoutError::resource_exhausted?E::resource_exhausted:E::capacity_exceeded);}
      for(unsigned i=0;i<page::kNativeCatalogRelationRoles;++i) {
        const auto pages=plan.layout->relations[i].starts.size();
        const bool credential=i==3||i==4;
        if(seed[i].size()>(credential?kNativeHostedCatalogRelationMaximumRows:kNativeCatalogScanRelationMaximumRows)||
            pages>(credential?NativeHostedCatalogBasePages(request.page_size_bytes):NativeCatalogScanBasePages(request.page_size_bytes)))
          {result.capacity_bound=NativeCreationCapacityBound::relation_hosted_bound;return fail(E::capacity_exceeded);}
      }
    }

    // SEARCH_KEY: SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN (owner Q134 = 1,
    // 2026-11-14). The workspace's own assembly (its validation, capacity and
    // budget checks, layout, storage identities and every encoded page image)
    // runs here too, still without a device, so every refusal assembly can
    // produce is produced by the plan. The plan holds the result; the write
    // (WriteNativeDatabaseCreatePlan) consumes it and assembles nothing.
    // (Was, Q130: the plan stopped above this point, the workspace assembled
    // after the open, and the create ran this whole body a second time.)
    auto workspace=PlanIndexedNativeCreationWorkspace(construction,seed,index_rows.indexes,
        request.maximum_retained_image_bytes,issuer,index_rows.name_trees,index_rows.comment_tree,chain_seed,
        resource_input?&*resource_input:nullptr);
    if(!workspace.ok()){result.workspace_error=workspace.error;result.capacity_bound=workspace.capacity_bound;return fail(E::workspace_failure);}
    NativeDatabaseCreateReceipt receipt;
    // SB_ONE_DATABASE_UUID: no separate database-object UUID to return.
    receipt.database_uuid=database;receipt.filespace_uuid=filespace;
    receipt.construction_transaction=construction.creator;
    receipt.bootstrap_principal_uuid=bootstrap.principal_uuid;receipt.service_principal_uuid=service_identity.principal_uuid;
    receipt.service_credential_reference_uuid=service_identity.credential_reference_uuid;
    receipt.service_provider_uuid=service_identity.provider_uuid;receipt.service_policy_uuid=service_identity.policy_uuid;
    receipt.service_runtime_binding_uuid=service_identity.runtime_binding_uuid;
    out.receipt=std::move(receipt);out.workspace=std::move(workspace.plan);
    result.error=E::none;result.receipt.reset();return result;
  }catch(const std::bad_alloc&){return fail(E::resource_exhausted);}
   catch(const std::length_error&){return fail(E::resource_exhausted);}
}
NativeDatabaseCreatePlanResult PlanNativeDatabaseCreate(const NativeDatabaseCreateRequest& request,
    core::uuid::StandaloneUuidV7Issuer& issuer) noexcept {
  NativeDatabaseCreatePlanResult planned;
  NativeDatabaseCreatePlan plan;
  static_cast<NativeDatabaseCreateResult&>(planned)=PlanNativeDatabaseCreateImpl(request,issuer,plan);
  if(planned.error==NativeDatabaseCreateError::none)planned.plan=std::move(plan);
  return planned;
}
// SB_NATIVE_CREATE_PLANNED_NAMES (owner 2026-12-18, Q2 = option 1): the same assembly, stopped once the names are final.
NativeDatabaseCreatePlanResult PlanNativeDatabaseCreateNames(const NativeDatabaseCreateRequest& request,
    core::uuid::StandaloneUuidV7Issuer& issuer) noexcept {
  NativeDatabaseCreatePlanResult planned;
  NativeDatabaseCreatePlan plan;
  static_cast<NativeDatabaseCreateResult&>(planned)=PlanNativeDatabaseCreateImpl(request,issuer,plan,true);
  if(planned.error==NativeDatabaseCreateError::none)planned.plan.planned_names=std::move(plan.planned_names);
  return planned;
}
NativeDatabaseCreateResult WriteNativeDatabaseCreatePlan(disk::FileDevice& empty_owned,
    NativeDatabaseCreatePlan&& plan) noexcept {
  NativeDatabaseCreateResult result;
  // The plan is consumed whether or not the write succeeds.
  auto workspace=std::move(plan.workspace);auto receipt=std::move(plan.receipt);
  if(!workspace.ready()||!receipt){result.error=NativeDatabaseCreateError::invalid_request;
    result.write_progress=NativeCreationWriteProgress::no_write_issued;return result;}
  const auto written=WriteNativeCreationWorkspacePlanOnOpenDevice(empty_owned,std::move(workspace));
  result.write_progress=written.write_progress;  // Q140
  if(!written.ok()){result.workspace_error=written.error;result.error=NativeDatabaseCreateError::workspace_failure;return result;}
  try {
    receipt->workspace=*written.receipt;
    result.receipt=std::move(receipt);result.error=NativeDatabaseCreateError::none;
  }catch(const std::bad_alloc&){result.receipt.reset();result.error=NativeDatabaseCreateError::resource_exhausted;}
  return result;
}
// Q134: plan then write, one assembly, the same issuer throughout.
NativeDatabaseCreateResult CreateNativeDatabaseOnOpenDevice(disk::FileDevice& device,
    const NativeDatabaseCreateRequest& request,core::uuid::StandaloneUuidV7Issuer& issuer) noexcept {
  auto planned=PlanNativeDatabaseCreate(request,issuer);
  if(!planned.ok())return static_cast<NativeDatabaseCreateResult&&>(std::move(planned));
  return WriteNativeDatabaseCreatePlan(device,std::move(planned.plan));
}
const char* NativeCreateNameClassName(NativeCreateNameClass name_class) noexcept {
  using N=NativeCreateNameClass;
  switch(name_class) {
    case N::none:return "none";
    case N::policy_cohort:return "policy_cohort_name";
    case N::bootstrap_principal:return "bootstrap_principal_name";
    case N::service_principal:return "internal_service_principal_name";
    case N::database:return "database_name";
    case N::filespace:return "filespace_name";
    case N::schema:return "system_schema_name";
    case N::agent:return "agent_declaration_name";
    case N::datatype:return "builtin_datatype_or_domain_name";
    case N::index:return "catalog_index_name";
    case N::text_resource:return "text_resource_name";
  }
  return "unknown";
}

const char* NativeCreatePrincipalNameCollisionName(NativeCreatePrincipalNameCollision collision) noexcept {
  using C=NativeCreatePrincipalNameCollision;
  switch(collision) {
    case C::none:return "none";
    case C::bootstrap_is_service_principal:
      return "bootstrap_principal_name_collides_with_internal_service_principal_name";
    case C::bootstrap_is_agent_principal:return "bootstrap_principal_name_collides_with_agent_principal_name";
    case C::service_is_agent_principal:return "internal_service_principal_name_collides_with_agent_principal_name";
    case C::pack_unusable:return "policy_pack_naming_family_unusable_for_principal_names";
    // Q176 = 1 (owner 2026-11-14): roles and groups the create writes.
    case C::bootstrap_is_role:return "bootstrap_principal_name_collides_with_role_name";
    case C::bootstrap_is_group:return "bootstrap_principal_name_collides_with_group_name";
    case C::service_is_role:return "internal_service_principal_name_collides_with_role_name";
    case C::service_is_group:return "internal_service_principal_name_collides_with_group_name";
  }
  return "unknown";
}

const char* NativeCreateNameCollisionClassName(NativeCreateNameCollisionClass name_class) noexcept {
  using N=NativeCreateNameCollisionClass;
  switch(name_class) {
    case N::none:return "none";
    case N::database_name:return "database_name_collides_with_a_name_the_create_writes";
    case N::bootstrap_principal_name:return "bootstrap_principal_name_collides_with_a_name_the_create_writes";
    case N::service_principal_name:return "internal_service_principal_name_collides_with_a_name_the_create_writes";
    case N::built_in_name:return "built_in_names_collide";
  }
  return "unknown";
}

// SEARCH_KEY: SB_NATIVE_CREATE_NAME_COLLISION (owner Q178 = 1, 2026-11-14).
// The one collision order (SB_NAME_COLLISION_ORDER) over the entries the plan
// writes: sort by scope (and identifier profile), then by the group's lanes;
// a run of equal entries holding more than one object is a collision.
std::optional<std::pair<std::size_t,std::size_t>> FindNativeCreateNameEntryCollision(
    std::span<const core::catalog::CatalogNameEntryView> entries,
    std::span<const core::catalog::CatalogNameDerivedText> own_lanes,
    core::catalog::CatalogCollisionLanguageLane language_lane,core::catalog::CatalogCollisionKeyLane key_lane) {
  namespace c=scratchbird::core::catalog;
  if(own_lanes.size()!=entries.size())return std::nullopt;
  const auto compare=[&](std::size_t a,std::size_t b) {
    if(const auto scope=c::CompareCatalogNameCollisionScope(entries[a],entries[b]))return scope;
    return c::CompareCatalogNameCollisionLanes(entries[a],own_lanes[a],entries[b],own_lanes[b],language_lane,key_lane);
  };
  std::vector<std::size_t> order(entries.size());
  for(std::size_t i=0;i<order.size();++i)order[i]=i;
  std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){return compare(a,b)<0;});
  for(std::size_t run=0;run<order.size();) {
    std::size_t end=run+1;
    while(end<order.size()&&compare(order[run],order[end])==0)++end;
    for(std::size_t i=run+1;i<end;++i)
      if(entries[order[i]].object_uuid.value!=entries[order[run]].object_uuid.value)
        return std::pair{std::min(order[run],order[i]),std::max(order[run],order[i])};
    run=end;
  }
  return std::nullopt;
}

// SEARCH_KEY: SB_NATIVE_CREATE_PRINCIPAL_NAME_COLLISION (owner Q152 = 1,
// Q153 = 1, 2026-11-14). Why one name entry per principal, compared by
// SB_NAME_COLLISION_ORDER, is what the plan would hold to the collision
// policy (verified in PlanNativeDatabaseCreate / AssembleNativeInitialPolicyRecordsImpl,
// 2026-11-14):
//  - the bootstrap, service and every agent principal are user_account records
//    (NativeBootstrapPrincipalDefinition, NativeLocalServicePrincipalDefinition,
//    NativeAgentPrincipalDefinition), each named by its "principal_name"
//    (NativeSecurityReferenceName), the agent's being its pack agent_type_id;
//  - all are security records, placed under sys.security: one scope;
//  - all are named under the pack's first dialect profile's identifier
//    profile, in the database's default language, unquoted, with
//    requires_exact_match false (BuildBootstrapNamedCreationUnit);
//  - the pack's one collision policy binds every built-in record kind to its
//    record_kind_group (the loader admits only "all_built_in").
// The create workspace writes the name rows without the collision check the
// catalog writer applies to later inserts (found 2026-11-14: such a pair
// created), so this check is the create's.
// Update 2026-11-14 (owner Q178 = 1, SB_NATIVE_CREATE_NAME_COLLISION): the
// plan now checks every name it writes before the open as well; this check
// stays the first line for the caller's principal names (it names the class
// of collision before any identity is issued), the plan's is the second.
NativeCreatePrincipalNameCollision FindNativeCreatePrincipalNameCollision(
    const core::catalog::CatalogIdentifierResolutionProfile& profile,
    core::catalog::CatalogCollisionLanguageLane language_lane,core::catalog::CatalogCollisionKeyLane key_lane,
    bool user_accounts_bound,const Uuid& language,std::string_view bootstrap_principal_name,
    std::string_view service_principal_name,std::span<const std::string> agent_principal_names,
    std::span<const std::string> role_names,std::span<const std::string> group_names) noexcept {
  namespace c=scratchbird::core::catalog;
  using C=NativeCreatePrincipalNameCollision;
  try {
    const auto lane=static_cast<u64>(language_lane),keys=static_cast<u64>(key_lane);
    if(lane<1||lane>3||keys<1||keys>2)return C::pack_unusable;
    if(!user_accounts_bound)return C::none;
    struct Named {c::CatalogNameEntryView view;c::CatalogNameDerivedText own;};
    // The entry the plan would write for `text`, keys only; nullopt when the
    // text's keys cannot be derived (refused elsewhere). SB_NATIVE_NAME_ROW_V4:
    // the own lane is derived from the text (was: both lanes into a backing).
    const auto entry=[&](std::string_view text)->std::optional<Named> {
      Named out;
      out.view.object_kind=c::CatalogRecordKind::user_account;
      out.view.identifier_profile_uuid={core::platform::UuidKind::object,profile.profile_uuid};
      out.view.language_uuid=c::CatalogLanguageIdentity(language);
      out.view.raw_name_text=text;out.view.was_quoted=false;out.view.quote_style=c::CatalogNameQuoteStyle::none;
      out.view.requires_exact_match=false;
      const auto keys=c::DeriveCatalogNameEntryKeys(profile,out.view);
      if(!keys.ok())return std::nullopt;
      out.own=keys.own;
      return out;
    };
    const auto same=[&](const std::optional<Named>& x,const std::optional<Named>& y) {
      return x&&y&&c::CompareCatalogNameCollisionScope(x->view,y->view)==0&&
          c::CompareCatalogNameCollisionLanes(x->view,x->own,y->view,y->own,language_lane,key_lane)==0;
    };
    const auto bootstrap=entry(bootstrap_principal_name),service=entry(service_principal_name);
    if(same(bootstrap,service))return C::bootstrap_is_service_principal;
    std::vector<std::optional<Named>> agents;agents.reserve(agent_principal_names.size());
    for(const auto& name:agent_principal_names)agents.push_back(entry(name));
    for(const auto& agent:agents)if(same(bootstrap,agent))return C::bootstrap_is_agent_principal;
    for(const auto& agent:agents)if(same(service,agent))return C::service_is_agent_principal;
    // Q176 = 1 (owner 2026-11-14): the roles and groups the create writes in
    // sys.security, compared exactly as the principals are (the entry's kind
    // takes no part in SB_NAME_COLLISION_ORDER; the one group binds every
    // built-in kind). (Was: not compared; a bootstrap principal named like a
    // group or role created.)
    const auto named=[&](std::span<const std::string> names) {
      std::vector<std::optional<Named>> out;out.reserve(names.size());
      for(const auto& name:names)out.push_back(entry(name));
      return out;
    };
    const auto roles=named(role_names),groups=named(group_names);
    for(const auto& role:roles)if(same(bootstrap,role))return C::bootstrap_is_role;
    for(const auto& group:groups)if(same(bootstrap,group))return C::bootstrap_is_group;
    for(const auto& role:roles)if(same(service,role))return C::service_is_role;
    for(const auto& group:groups)if(same(service,group))return C::service_is_group;
    return C::none;
  }catch(...){return C::pack_unusable;}
}

NativeCreatePrincipalNameCollision CheckNativeCreatePrincipalNameCollisions(
    std::string_view policy_seed_pack_root,const Uuid& language,
    std::string_view bootstrap_principal_name,std::string_view service_principal_name) noexcept {
  namespace c=scratchbird::core::catalog;
  using C=NativeCreatePrincipalNameCollision;
  try {
    const auto loaded=LoadSelectedPolicySeedPack(std::string(policy_seed_pack_root));
    if(!loaded.ok()||!loaded.pack.native_families)return C::pack_unusable;
    const auto& s=*loaded.pack.native_families;
    // The principals' profile: the first dialect profile's identifier
    // profile, as the plan names the security cohort.
    if(s.dialect_profiles.empty()||s.collision_policies.size()!=1)return C::pack_unusable;
    const auto profile_seed=std::find_if(s.identifier_profiles.begin(),s.identifier_profiles.end(),
        [&](const auto& p){return p.key==s.dialect_profiles.front().identifier_profile;});
    const auto& policy=s.collision_policies.front();
    const auto group=std::find_if(s.collision_groups.begin(),s.collision_groups.end(),
        [&](const auto& g){return g.key==policy.record_kind_group;});
    if(profile_seed==s.identifier_profiles.end()||group==s.collision_groups.end())return C::pack_unusable;
    // The profile record needs engine identities to be admitted for key
    // derivation; these three fixed UUIDv7 values are local to this check,
    // never issued, written or returned (the plan issues the real ones).
    const auto fixed=[](core::platform::u8 tag) {
      Uuid id{};id.bytes={0x01,0x90,0x00,0x00,0x00,0x00,0x70,0x00,0x80,0x00,0x00,0x00,0x00,0x00,0x51,tag};
      return id;
    };
    const auto profile=NativeIdentifierProfileFromSeed(*profile_seed,fixed(0x52),fixed(0x53),
        TypedUuid{core::platform::UuidKind::transaction,fixed(0x54)});
    if(!c::CatalogIdentifierProfileEncodedBytes(profile))return C::pack_unusable;
    // Which kinds the body binds: every built-in kind, as the plan builds it.
    bool user_accounts_bound=false;
    if(policy.all_built_in_record_kinds)
      for(const auto& kind:c::BuiltinCatalogRecordDescriptorViews())
        if(kind.kind==c::CatalogRecordKind::user_account){user_accounts_bound=true;break;}
    std::vector<std::string> agents;agents.reserve(loaded.pack.agent_types.size());
    for(const auto& type:loaded.pack.agent_types)agents.push_back(type.agent_type_id);
    // Q176 = 1 (owner 2026-11-14): the role and group names the create
    // writes, from the loaded pack and the engine's own SYSARCH role, each
    // named by the record builder the plan uses and NativeSecurityReferenceName
    // (role_name else role_code; group_name else group_code), never a hand list.
    const TypedUuid origin{core::platform::UuidKind::transaction,fixed(0x54)};
    std::vector<std::string> roles,groups;
    const auto add=[](std::vector<std::string>& out,const std::optional<std::string>& name){if(name)out.push_back(*name);};
    for(const auto& role:loaded.pack.roles)add(roles,NativeSecurityReferenceName(NativeImportedRoleDefinition(loaded.pack,role,origin)));
    add(roles,NativeSecurityReferenceName(NativeBootstrapRoleDefinition(origin,loaded.pack.image.policy_generation)));
    for(const auto& seed:loaded.pack.groups)add(groups,NativeSecurityReferenceName(NativeImportedGroupDefinition(loaded.pack,seed,origin)));
    return FindNativeCreatePrincipalNameCollision(profile,group->language_lane,group->key_lane,user_accounts_bound,
        language,bootstrap_principal_name,service_principal_name,agents,roles,groups);
  }catch(...){return C::pack_unusable;}
}

DatabaseArtifactCompatibilityResult ClassifyDatabaseArtifactVersionCompatibility(
    const DatabaseArtifactVersionCompatibilityRequest& request) {
  const std::string detail = ArtifactVersionDetail(request);
  if (!request.identity_proven) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::ambiguous_identity_refused,
        "ENGINE.DBLC_MIGRATION_AMBIGUOUS_IDENTITY_REFUSED",
        "storage.database_lifecycle.migration_ambiguous_identity_refused",
        detail);
  }
  if (request.downgrade_requested) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::downgrade_refused,
        "ENGINE.DBLC_FORMAT_DOWNGRADE_REFUSED",
        "storage.database_lifecycle.format_downgrade_refused",
        detail);
  }
  if (request.migration_plan_required && request.migration_plan_id.empty()) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::missing_migration_plan_refused,
        "ENGINE.DBLC_MIGRATION_PLAN_MISSING",
        "storage.database_lifecycle.migration_plan_missing",
        detail);
  }

  if (CompareArtifactVersion(request.format_major,
                             request.format_minor,
                             request.min_supported_major,
                             request.min_supported_minor) < 0) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::unsupported_old,
        "ENGINE.DBLC_MIGRATION_UNSUPPORTED_OLD_ARTIFACT",
        "storage.database_lifecycle.migration_unsupported_old_artifact",
        detail);
  }
  if (CompareArtifactVersion(request.format_major,
                             request.format_minor,
                             request.max_supported_major,
                             request.max_supported_minor) > 0) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::newer_than_supported_refused,
        "ENGINE.DBLC_FORMAT_NEWER_THAN_SUPPORTED",
        "storage.database_lifecycle.format_newer_than_supported",
        detail);
  }
  const int current_comparison = CompareArtifactVersion(request.format_major,
                                                       request.format_minor,
                                                       request.current_major,
                                                       request.current_minor);
  if (current_comparison == 0) {
    return DatabaseArtifactCompatibilityOk(DatabaseOpenCompatibilityClass::current, false);
  }
  if (current_comparison > 0) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::unsupported_new,
        "ENGINE.DBLC_MIGRATION_UNSUPPORTED_NEW_ARTIFACT",
        "storage.database_lifecycle.migration_unsupported_new_artifact",
        detail);
  }
  if (request.migration_plan_id.empty()) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::migration_required_without_plan_refused,
        "ENGINE.DBLC_MIGRATION_REQUIRED_WITHOUT_PLAN",
        "storage.database_lifecycle.migration_required_without_plan",
        detail);
  }
  if (!IsSupportedDatabaseMigrationPlan(request)) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::missing_migration_plan_refused,
        "ENGINE.DBLC_MIGRATION_PLAN_MISSING",
        "storage.database_lifecycle.migration_plan_missing",
        detail + " plan=" + request.migration_plan_id);
  }
  return DatabaseArtifactCompatibilityOk(DatabaseOpenCompatibilityClass::supported_migration, true);
}

DatabaseArtifactCompatibilityResult ClassifyDatabaseCatalogMigrationEvidence(
    const DatabaseCatalogMigrationEvidence& evidence) {
  if (evidence.database_catalog_record_count != 1 ||
      evidence.active_primary_filespace_record_count != 1 ||
      !evidence.database_uuid_matches_header ||
      !evidence.filespace_uuid_matches_startup) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::ambiguous_identity_refused,
        "ENGINE.DBLC_MIGRATION_AMBIGUOUS_IDENTITY_REFUSED",
        "storage.database_lifecycle.migration_ambiguous_identity_refused",
        "database_records=" + std::to_string(evidence.database_catalog_record_count) +
            " active_primary_filespaces=" +
            std::to_string(evidence.active_primary_filespace_record_count));
  }

  const std::array<std::pair<const char*, u32>, 4> versions = {{
      {"database_catalog_manifest", evidence.database_catalog_manifest_format_version},
      {"filespace_catalog_manifest", evidence.filespace_catalog_manifest_format_version},
      {"filespace_resource_seed_manifest", evidence.filespace_resource_seed_manifest_format_version},
      {"resource_seed_manifest", evidence.resource_seed_manifest_format_version},
  }};
  bool migration_required = false;
  for (const auto& version : versions) {
    DatabaseArtifactVersionCompatibilityRequest request;
    request.artifact_kind = version.first;
    request.format_major = version.second;
    request.format_minor = 0;
    request.min_supported_major = 0;
    request.min_supported_minor = 0;
    request.current_major = 1;
    request.current_minor = 0;
    request.max_supported_major = 1;
    request.max_supported_minor = 0;
    request.migration_plan_id = evidence.migration_plan_id;
    const auto classified = ClassifyDatabaseArtifactVersionCompatibility(request);
    if (!classified.ok()) {
      return classified;
    }
    migration_required = migration_required || classified.migration_required;
  }

  return DatabaseArtifactCompatibilityOk(
      migration_required ? DatabaseOpenCompatibilityClass::supported_migration
                         : DatabaseOpenCompatibilityClass::current,
      migration_required);
}

DatabaseArtifactCompatibilityResult CheckClusterCatalogCompatibilityEvidence(
    const ClusterCatalogCompatibilityEvidence& evidence) {
  // CLUSTER_CATALOG_COMPATIBILITY_CHECK
  if (!evidence.cluster_structures_present && evidence.entries.empty()) {
    return DatabaseArtifactCompatibilityOk(
        DatabaseOpenCompatibilityClass::current, false);
  }
  if (!evidence.external_provider_available) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::unsupported,
        "ENGINE.DBLC_CLUSTER_CATALOG_EXTERNAL_PROVIDER_REQUIRED",
        "storage.database_lifecycle.cluster_catalog_external_provider_required",
        "cluster catalog compatibility requires external provider evidence");
  }
  if (evidence.cluster_structures_present && evidence.entries.empty()) {
    return DatabaseArtifactCompatibilityError(
        DatabaseOpenCompatibilityClass::ambiguous_identity_refused,
        "ENGINE.DBLC_CLUSTER_CATALOG_COMPATIBILITY_MISSING",
        "storage.database_lifecycle.cluster_catalog_compatibility_missing",
        "cluster structures present without catalog version evidence");
  }

  for (const auto& entry : evidence.entries) {
    ClusterCatalogCompatibilityRequest request;
    request.table_path = entry.table_path;
    request.schema_version = entry.schema_version;
    request.codec_version = entry.codec_version;
    request.external_provider_available = evidence.external_provider_available;
    request.identity_proven = entry.identity_proven;
    request.downgrade_requested = entry.downgrade_requested;
    const auto classified = EvaluateClusterCatalogCompatibility(request);
    if (!classified.ok()) {
      DatabaseOpenCompatibilityClass compatibility_class =
          DatabaseOpenCompatibilityClass::unsupported;
      if (classified.compatibility_class ==
          ClusterCatalogCompatibilityClass::unsupported_old_schema) {
        compatibility_class = DatabaseOpenCompatibilityClass::unsupported_old;
      } else if (
          classified.compatibility_class ==
          ClusterCatalogCompatibilityClass::unsupported_new_schema) {
        compatibility_class = DatabaseOpenCompatibilityClass::unsupported_new;
      } else if (
          classified.compatibility_class ==
          ClusterCatalogCompatibilityClass::unsupported_codec) {
        compatibility_class =
            DatabaseOpenCompatibilityClass::newer_than_supported_refused;
      } else if (
          classified.compatibility_class ==
          ClusterCatalogCompatibilityClass::ambiguous_identity_refused) {
        compatibility_class =
            DatabaseOpenCompatibilityClass::ambiguous_identity_refused;
      } else if (
          classified.compatibility_class ==
          ClusterCatalogCompatibilityClass::downgrade_refused) {
        compatibility_class = DatabaseOpenCompatibilityClass::downgrade_refused;
      }
      return DatabaseArtifactCompatibilityError(
          compatibility_class,
          classified.diagnostic.diagnostic_code,
          classified.diagnostic.message_key,
          entry.table_path);
    }
  }

  (void)evidence.migration_plan_id;
  return DatabaseArtifactCompatibilityOk(
      DatabaseOpenCompatibilityClass::current, false);
}

DatabaseOpenCompatibilityClass ClassifyDatabaseOpenCompatibility(
    const DatabaseHeader& header,
    bool read_only_requested,
    const std::string& migration_plan_id) {
  DatabaseArtifactVersionCompatibilityRequest request;
  request.artifact_kind = "database_header";
  request.format_major = header.format_major;
  request.format_minor = header.format_minor;
  request.min_supported_major = scratchbird::storage::disk::kScratchBirdDatabaseFormatMajor;
  request.min_supported_minor = 0;
  request.current_major = scratchbird::storage::disk::kScratchBirdDatabaseFormatMajor;
  request.current_minor = scratchbird::storage::disk::kScratchBirdDatabaseFormatMinor;
  request.max_supported_major = scratchbird::storage::disk::kScratchBirdDatabaseFormatMajor;
  request.max_supported_minor = scratchbird::storage::disk::kScratchBirdDatabaseFormatMinor;
  request.migration_plan_id = migration_plan_id;

  const auto classified = ClassifyDatabaseArtifactVersionCompatibility(request);
  if (classified.ok()) {
    if (classified.compatibility_class == DatabaseOpenCompatibilityClass::supported_migration) {
      return read_only_requested ? DatabaseOpenCompatibilityClass::read_only_compatible
                                 : DatabaseOpenCompatibilityClass::upgrade_required;
    }
    return classified.compatibility_class;
  }
  if (classified.compatibility_class ==
          DatabaseOpenCompatibilityClass::migration_required_without_plan_refused &&
      read_only_requested) {
    return DatabaseOpenCompatibilityClass::read_only_compatible;
  }
  return classified.compatibility_class;
}

PolicySeedPackDescriptor DefaultPolicyPackDescriptor() {
  // SEARCH_KEY: DEFAULT_POLICY_PACK_IMPORT
  // PCR-128 exposes the public default pack identity. PCR-129 owns validation
  // and materialization inside the create transaction.
  PolicySeedPackDescriptor descriptor;
  descriptor.policy_pack_id = "default-local-password";
  descriptor.policy_pack_uuid = "018f7a10-1280-7000-8000-000000000001";
  descriptor.policy_pack_version = "1.0.0";
  descriptor.manifest_relative_path =
      "resources/policy-packs/default-local-password/POLICY_PACK_MANIFEST.json";
  // Pinned aggregate identity of the public default pack. This is a
  // supply-chain control, not a cache: it must be updated deliberately
  // whenever the pack's content changes, and the loader independently
  // recomputes the aggregate from content_manifest (see :2048), so a stale
  // value here refuses the pack rather than accepting the wrong one.
  // Updated 2026-10-23 when policies/agent_authority.json joined the pack,
  // taking content_manifest from nine entries to ten.
  // Previous: 4aeaf3bbda57d933f94a083ad792287e13cddfae88a0c7a02ee5e39b802a26f5
  // Updated 2026-10-29 when ARCHIVE_CONTROL was granted to archive_manager
  // and cleanup_archive_manager in policies/agent_authority.json.
  // Previous: bf7ca367edbf43b2b0d55fdf72db82e2bf5d9fad11fb3b168b09cf99be4d3b42
  // Updated 2026-10-29: 44 agent task-group roles, 198 role grants and the
  // agent_types map added (appendix-agent-security-roles.md).
  // Previous: 9986ce1990b5ab56667525bb6d5acd78349edc89e04c9fb0a7c31b45ae2f70c6
  // Owner direction 2026-10-30: the pack grants CONNECT to its PUBLIC group (OS users and groups map to pack groups).
  // Previous: 20645e55e0a45dff2bf69fa9d2988a75b6064324fb7986afc2d3e6e722ae7056
  // Owner direction 2026-10-30: transaction_pressure_manager's role is granted OBS_AGENT_CONTROL_INTERNAL, its own-action right.
  // Previous: 460cb8cda9e4964dfc0365fcfd3d7fd4691d0e65207480a83a9786233e6e1f93
  // Owner direction 2026-11-04: the four native policy family files
  // (policies/native_*.json, SB_NATIVE_POLICY_FAMILY_SEEDS) join the pack,
  // taking content_manifest from ten entries to fourteen.
  // Previous: 37b4752368cca6385632fde2faa22f685041cc6710fcf87396aa2c8758f15f5f
  // Owner direction 2026-11-04: transaction and lock limits default to 0, no
  // limit (SB_DRIFT_TRANSACTION_POLICY_ZERO_IS_NO_LIMIT, ..._LOCK_...).
  // Previous: 990b8bd8991e0d5666e5ba1242f5ce00f53c3568a105adb990e49ab5866d32af
  // Owner direction 2026-11-04: the deadlock-detection interval defaults to
  // Firebird's 10 s DeadlockTimeout (native_transaction_policies.json).
  // Previous: 3c96d65ed3847aa45652a9ed1f168738161bbedf9b6ced4c4bf4960013f5e110
  // Owner ruling Q127 = 3 (2026-11-14): the default identifier profile carries
  // maximum_identifier_length 1024 (encoded_octets) in
  // policies/native_naming_profiles.json (SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE).
  // Previous: 3efd36aba950983c93d8dae9a6571e59be31729c552a3e7f5f4b4f65ecdce52a
  // Owner ruling Q131 (2026-11-14): 1024 octets confirmed for the default
  // pack; the Q127 review flag on that value is removed from
  // policies/native_naming_profiles.json (the value is unchanged).
  // Previous: 6ef052c62763142d7270ee5cd69ac9ae5b0dd52071f08892812216223dbae84b
  // Owner ruling Q139 = 1 (2026-11-14): the default pack's identifier profile
  // is maximum_identifier_length 512 in unicode_scalar_values (the length of
  // the unqualified name, the name row's text; a policy value, not an engine
  // constant). Supersedes Q131's 1024 encoded octets.
  // Previous: 261c56c6fd47b98dc78c1ba8d9424cfb35d3a1292d47e46ee44db860d78b14fd
  // Owner rulings Q177, Q180-Q183 (2026-11-14, SB_CATALOG_IDENTIFIER_CASE_FOLD):
  // the default identifier profile in policies/native_naming_profiles.json
  // folds unquoted names to upper ASCII (unquoted_fold_mode upper_ascii,
  // comparison folded), admits double quotes (doubled-delimiter escape),
  // keeps a quoted name's case, and its collision group shares one key lane.
  // Previous: 9c610876d2671c4b8d1cd65cd80a7481e7ddd6e80fc9cb57737c73e418019d81
  // Previous: a75c1f49626d2025b1315761415ef784dfd879a10ffa0e975f3f711605799456 (before filespace P4a manifest change 3a: FCMA authority_class
  // request_action -> direct_bounded_action in policies/agent_authority.json, owner 2026-12-10)
  // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17, Q2): review flag added to
  // policies/native_naming_profiles.json recording its upper_ascii fold as a
  // storage-fold drift (the engine keys names by their bytes as given).
  // Previous: 2967f6c28970a5babbbc6363beaef0951d8dbbcfbc02845d0078e60174c7d6a1
  descriptor.content_sha256 =
      "924bb3f0468e7d11254b676bc289b21bf798e4102713650ffbcc9f2d3dfc14f1";
  descriptor.create_time_only = true;
  descriptor.post_create_filesystem_authority = false;
  descriptor.local_password_only = true;
  return descriptor;
}

std::string ResolveCreatePolicySeedPackRoot(const DatabaseCreateConfig& config) {
  if (!config.policy_seed_pack_root.empty()) {
    return config.policy_seed_pack_root;
  }
  if (config.resource_seed_pack_root.empty()) {
    return {};
  }

  const std::filesystem::path resource_root(config.resource_seed_pack_root);
  const std::filesystem::path resources_root = resource_root.parent_path().parent_path();
  const std::filesystem::path candidate =
      resources_root / "policy-packs" / "default-local-password";
  if (std::filesystem::is_regular_file(candidate / "POLICY_PACK_MANIFEST.json")) {
    return candidate.string();
  }
  return {};
}

const char* DatabaseLifecyclePhaseName(DatabaseLifecyclePhase phase) {
  switch (phase) {
    case DatabaseLifecyclePhase::none: return "none";
    case DatabaseLifecyclePhase::created: return "created";
    case DatabaseLifecyclePhase::opened: return "opened";
    case DatabaseLifecyclePhase::closed: return "closed";
    case DatabaseLifecyclePhase::maintenance: return "maintenance";
    case DatabaseLifecyclePhase::restricted_open: return "restricted_open";
    case DatabaseLifecyclePhase::inspected: return "inspected";
    case DatabaseLifecyclePhase::verified: return "verified";
    case DatabaseLifecyclePhase::repaired: return "repaired";
    case DatabaseLifecyclePhase::dropped: return "dropped";
    case DatabaseLifecyclePhase::quarantined: return "quarantined";
    case DatabaseLifecyclePhase::failed: return "failed";
  }
  return "failed";
}

const char* DatabaseOpenCompatibilityClassName(DatabaseOpenCompatibilityClass compatibility_class) {
  switch (compatibility_class) {
    case DatabaseOpenCompatibilityClass::current: return "current";
    case DatabaseOpenCompatibilityClass::supported_migration: return "supported-migration";
    case DatabaseOpenCompatibilityClass::upgrade_required: return "upgrade-required";
    case DatabaseOpenCompatibilityClass::read_only_compatible: return "read-only-compatible";
    case DatabaseOpenCompatibilityClass::unsupported: return "unsupported";
    case DatabaseOpenCompatibilityClass::unsupported_old: return "unsupported-old";
    case DatabaseOpenCompatibilityClass::unsupported_new: return "unsupported-new";
    case DatabaseOpenCompatibilityClass::downgrade_refused: return "downgrade-refused";
    case DatabaseOpenCompatibilityClass::newer_than_supported_refused: return "newer-than-supported-refused";
    case DatabaseOpenCompatibilityClass::ambiguous_identity_refused: return "ambiguous-identity-refused";
    case DatabaseOpenCompatibilityClass::missing_migration_plan_refused: return "missing-migration-plan-refused";
    case DatabaseOpenCompatibilityClass::migration_required_without_plan_refused: return "migration-required-without-plan-refused";
  }
  return "unsupported";
}

DatabaseLifecycleResult CreateDatabaseFile(const DatabaseCreateConfig& config) {
  const auto config_result = ValidateCreateConfig(config);
  if (!config_result.ok()) {
    return config_result;
  }
  std::optional<scratchbird::core::config::MetricPolicyConfig> metric_configuration;
  if (config.metric_policy_defaults_path.empty() != config.metric_policy_families_path.empty() ||
      config.metric_policy_defaults_path.find('\0') != std::string::npos ||
      config.metric_policy_families_path.find('\0') != std::string::npos)
    return LifecycleError("CATALOG.INVALID_INPUT", "catalog.metric_config.invalid", config.path,
                          "both_explicit_metric_policy_paths_required");
  if (!config.metric_policy_defaults_path.empty()) {
    auto loaded = scratchbird::core::config::LoadMetricPolicyConfig(
        config.metric_policy_defaults_path, config.metric_policy_families_path);
    if (!loaded.ok())
      return LifecycleError("CATALOG.INVALID_INPUT", "catalog.metric_config.invalid", config.path,
                            loaded.validation.diagnostic_code + ":" + loaded.validation.detail);
    metric_configuration = std::move(*loaded.config);
    const auto definitions = scratchbird::core::metrics::BuiltinMetricDescriptorDefinitions();
    for (const auto& [family, selection] : metric_configuration->families) {
      const auto found = std::find_if(definitions.begin(), definitions.end(),
          [&](const auto& definition) { return definition.family == family; });
      if (found == definitions.end() || found->cluster_only ||
          selection.read_right != found->security_family)
        return LifecycleError("CATALOG.INVALID_INPUT", "catalog.metric_config.invalid", config.path,
                              "unknown_nonlocal_or_security_mismatched_metric_family");
    }
  }
  const auto artifact_admission = CheckCreateArtifactAbsence(config.path);
  if (!artifact_admission.ok()) return artifact_admission;

  if (config.allow_minimal_resource_bootstrap &&
      !DefaultMemoryManagerState().initialized) {
    auto policy = DefaultLocalEngineMemoryPolicy();
    policy.policy_name = "database_lifecycle_minimal_resource_bootstrap";
    const auto configured = ConfigureDefaultMemoryManagerForFixture(
        policy, "database_lifecycle_minimal_resource_bootstrap");
    if (!configured.ok()) {
      return PropagateDiagnostic(configured.status, configured.diagnostic);
    }
  }

  LoadedPolicySeedPack policy_seed_pack;
  const std::string effective_policy_seed_pack_root = ResolveCreatePolicySeedPackRoot(config);
  if (!effective_policy_seed_pack_root.empty()) {
    const auto loaded_policy_pack = LoadSelectedPolicySeedPack(effective_policy_seed_pack_root);
    if (!loaded_policy_pack.ok()) {
      return PropagateDiagnostic(loaded_policy_pack.status, loaded_policy_pack.diagnostic);
    }
    policy_seed_pack = loaded_policy_pack.pack;
  } else if (config.require_policy_seed_pack) {
    return LifecycleError("SB-POLICY-PACK-ROOT-REQUIRED",
                          "storage.database_lifecycle.policy_pack_required",
                          config.path);
  }

  auto bootstrap_memory = DefaultMemoryManager().AllocateScoped(
      config.page_size,
      alignof(std::max_align_t),
      MemoryTag{Subsystem::storage_disk,
                "database_create_bootstrap_scratch",
                MemoryCategory::catalog_bootstrap,
                MemoryLifetime::database,
                "storage.database.lifecycle",
                "create"});
  if (!bootstrap_memory.ok()) {
    return PropagateDiagnostic(bootstrap_memory.status, bootstrap_memory.diagnostic);
  }

  auto header_result = MakeDatabaseHeader(config.database_uuid.value,
                                          config.page_size,
                                          config.creation_unix_epoch_millis,
                                          config.feature_flags,
                                          config.compatibility_flags);
  if (!header_result.ok()) {
    return PropagateDiagnostic(header_result.status, header_result.diagnostic);
  }

  const auto serialized = SerializeDatabaseHeader(header_result.header);
  if (!serialized.ok()) {
    return PropagateDiagnostic(serialized.status, serialized.diagnostic);
  }

  FileDevice device;
  struct CreateArtifactGuard {
    FileDevice* device = nullptr;
    std::string path;
    bool armed = false;
    bool committed_by_inventory = false;

    ~CreateArtifactGuard() {
      if (!armed || committed_by_inventory || path.empty() || device == nullptr ||
          !device->is_open()) {
        return;
      }
      // Remove only the main file this attempt exclusively created, while its
      // ownership locks are held. Auxiliary suffixes are not ownership proof.
      // Failure leaves partial bytes for recovery; never rename/delete after
      // releasing the device, and never throw from cleanup.
      try {
        std::error_code error;
        std::filesystem::remove(path, error);
        (void)device->Close();
      } catch (...) {}
    }
  } create_guard{&device, config.path, false, false};

  // CREATE DATABASE is replay-refusing.  allow_overwrite is retained only for
  // source compatibility; it never authorizes truncating an admitted database.
  const auto open = device.Open(config.path, FileOpenMode::create_new);
  if (!open.ok()) {
    return PropagateDiagnostic(open.status, open.diagnostic);
  }
  create_guard.armed = true;
  const auto owned_artifact_admission = CheckCreateArtifactAbsence(config.path);
  if (!owned_artifact_admission.ok()) return owned_artifact_admission;
  const auto create_health = CheckDiskDeviceHealth(device,
                                                   LifecycleDiskPolicy(config.page_size, false, false));
  if (!create_health.ok()) {
    return PropagateStorageFailure(create_health.status,
                                   create_health.diagnostic,
                                   config.path,
                                   "create.open",
                                   false);
  }

  const auto write_header = device.WriteAt(0, serialized.serialized.data(), serialized.serialized.size());
  if (!write_header.ok()) {
    return PropagateStorageFailure(write_header.status,
                                   write_header.diagnostic,
                                   config.path,
                                   "create.database_header",
                                   true);
  }

  PageManagerContext page_context;
  page_context.page_size = config.page_size;
  page_context.database_uuid = config.database_uuid;
  page_context.filespace_uuid = config.filespace_uuid;
  page_context.cluster_authority_active = false;

  const std::array<std::pair<PageType, u64>, 5> initial_pages = {{
      {PageType::system_state, kSystemStatePageNumber},
      {PageType::catalog, kCatalogPageNumber},
      {PageType::allocation_map, kAllocationMapPageNumber},
      {PageType::transaction_inventory, kTransactionInventoryPageNumber},
      {PageType::security_root, kBootstrapReservedPageNumber},
  }};

  for (const auto& entry : initial_pages) {
    const auto page_result = WriteInitialPageHeader(&device,
                                                    page_context,
                                                    entry.first,
                                                    entry.second,
                                                    config.creation_unix_epoch_millis);
    if (!page_result.ok()) {
      return MarkStoragePartial(page_result, config.path, "create.page_headers");
    }
  }

  DatabaseLocalPrivateSecurityLocatorInitializeRequestV1 locator_request;
  locator_request.device = &device;
  locator_request.database_uuid = config.database_uuid;
  locator_request.page_size = config.page_size;
  locator_request.bootstrap_security_context_generation = 1;
  locator_request.creation_unix_epoch_millis =
      config.creation_unix_epoch_millis;
  const auto locator_initialized =
      InitializeFreshDatabaseLocalPrivateSecurityLocatorV1(locator_request);
  if (!locator_initialized.ok()) {
    return MarkStoragePartial(
        PropagateDiagnostic(locator_initialized.status,
                            locator_initialized.diagnostic),
        config.path,
        "create.private_security_locator");
  }
  static_assert(
      scratchbird::storage::disk::kDatabaseHeaderOpaqueMarkerBytes ==
      kDatabaseLocalPrivateSecurityMarkerBytesV1);
  std::copy(locator_initialized.marker_bytes.begin(),
            locator_initialized.marker_bytes.end(),
            header_result.header
                .database_local_private_relation_locator_marker.begin());
  const auto sealed_header = SerializeDatabaseHeader(header_result.header);
  if (!sealed_header.ok()) {
    return MarkStoragePartial(
        PropagateDiagnostic(sealed_header.status, sealed_header.diagnostic),
        config.path,
        "create.private_security_marker_encode");
  }
  const auto write_sealed_header = device.WriteAt(
      0, sealed_header.serialized.data(), sealed_header.serialized.size());
  if (!write_sealed_header.ok()) {
    return PropagateStorageFailure(write_sealed_header.status,
                                   write_sealed_header.diagnostic,
                                   config.path,
                                   "create.private_security_marker",
                                   true);
  }

  StartupStateRecord initial_startup_state =
      MakeInitialStartupState(config.database_uuid, config.filespace_uuid, config.page_size);
  LifecycleTransactionEvidence bootstrap_evidence;
  const auto prepare_txn_inventory = PrepareInitialTransactionInventory(
      page_context,
      config.creation_unix_epoch_millis,
      &bootstrap_evidence);
  if (!prepare_txn_inventory.ok()) {
    return MarkStoragePartial(prepare_txn_inventory,
                              config.path,
                              "create.transaction_inventory_prepare");
  }
  if (config.create_fault_injection_point == "before_catalog") {
    return LifecycleError(
        "SB-DB-LIFECYCLE-CREATE-FAULT-BEFORE-CATALOG",
        "storage.database_lifecycle.create_fault_before_catalog",
        config.path,
        "injected_prepublication_failure");
  }

  ResourceSeedCatalogImage resource_seed_catalog;
  if (!config.resource_seed_pack_root.empty()) {
    ResourceSeedLoadConfig resource_config;
    resource_config.seed_pack_root = config.resource_seed_pack_root;
    resource_config.allow_minimal_bootstrap = config.allow_minimal_resource_bootstrap;
    const auto loaded_resources = LoadResourceSeedPack(resource_config);
    if (!loaded_resources.ok()) {
      return PropagateDiagnostic(loaded_resources.status, loaded_resources.diagnostic);
    }
    resource_seed_catalog = loaded_resources.image;
  } else if (config.allow_minimal_resource_bootstrap) {
    resource_seed_catalog.seed_pack_name = "minimal-bootstrap";
    resource_seed_catalog.seed_pack_version = "0";
    resource_seed_catalog.seed_pack_root = "";
    resource_seed_catalog.manifest_path = "";
    resource_seed_catalog.content_hash = "";
    resource_seed_catalog.active = false;
    resource_seed_catalog.minimal_bootstrap = true;
  }

  if (policy_seed_pack.image.active &&
      !resource_seed_catalog.active &&
      !resource_seed_catalog.minimal_bootstrap) {
    resource_seed_catalog.seed_pack_name = "minimal-bootstrap";
    resource_seed_catalog.seed_pack_version = "0";
    resource_seed_catalog.seed_pack_root = "";
    resource_seed_catalog.manifest_path = "";
    resource_seed_catalog.content_hash = "";
    resource_seed_catalog.active = false;
    resource_seed_catalog.minimal_bootstrap = true;
  }

  if (config.require_resource_seed_pack && !resource_seed_catalog.active) {
    return LifecycleError("SB_RESOURCE_SEED_MISSING",
                          "storage.database_lifecycle.resource_seed_pack_required",
                          config.path);
  }
  if (resource_seed_catalog.active) {
    const auto identities = AssignResourceSeedCatalogIdentities(
        &resource_seed_catalog, config.creation_unix_epoch_millis);
    if (!identities.ok()) {
      return PropagateDiagnostic(identities.status, identities.diagnostic);
    }
  }

  DatabaseCatalogSummaryResult created_catalog_summary;
  created_catalog_summary.status = DatabaseLifecycleOkStatus();
  TypedUuid bootstrap_principal_uuid;
  TypedUuid bootstrap_sysarch_role_uuid;
  TypedUuid bootstrap_membership_uuid;
  TypedUuid internal_service_principal_uuid;
  std::vector<TypedUuid> internal_principal_uuids;
  // What create built, kept so the written file can be verified against it.
  std::vector<CatalogPageRow> expected_catalog_rows;
  {
    const auto bootstrap_transaction = scratchbird::transaction::mga::LookupLocalTransaction(
        bootstrap_evidence.inventory, MakeLocalTransactionId(kBootstrapCatalogTransactionId));
    if (!bootstrap_transaction.ok())
      return PropagateDiagnostic(bootstrap_transaction.status, bootstrap_transaction.diagnostic);
    const auto catalog_rows = BuildCreateCatalogRows(config,
                                                     resource_seed_catalog,
                                                     policy_seed_pack,
                                                     bootstrap_transaction.entry.identity.transaction_uuid,
                                                     metric_configuration ? &*metric_configuration : nullptr);
    if (!catalog_rows.ok()) {
      return PropagateDiagnostic(catalog_rows.status, catalog_rows.diagnostic);
    }
    const auto filespace_manifest = ValidateFilespaceCatalogManifest(catalog_rows.rows,
                                                                     config.database_uuid,
                                                                     config.filespace_uuid,
                                                                     config.page_size,
                                                                     config.path);
    if (!filespace_manifest.ok()) {
      return filespace_manifest;
    }
    created_catalog_summary = BuildTypedCatalogSummary(catalog_rows.rows);
    if (!created_catalog_summary.ok()) {
      return PropagateDiagnostic(created_catalog_summary.status, created_catalog_summary.diagnostic);
    }
    bootstrap_principal_uuid = catalog_rows.bootstrap_principal_uuid;
    bootstrap_sysarch_role_uuid = catalog_rows.bootstrap_sysarch_role_uuid;
    bootstrap_membership_uuid = catalog_rows.bootstrap_membership_uuid;
    internal_service_principal_uuid = catalog_rows.internal_service_principal_uuid;
    internal_principal_uuids = catalog_rows.internal_principal_uuids;
    expected_catalog_rows = catalog_rows.rows;
    const auto write_catalog = WriteCatalogPageBodies(&device,
                                                      page_context,
                                                      catalog_rows.rows,
                                                      config.creation_unix_epoch_millis);
    if (!write_catalog.ok()) {
      return MarkStoragePartial(write_catalog, config.path, "create.catalog_pages");
    }
    initial_startup_state.completed_phases.push_back("create.first_filespace_manifest_registered");
  }

  const auto write_startup_state = WriteStartupStatePageBody(&device, initial_startup_state);
  if (!write_startup_state.ok()) {
    return PropagateDiagnostic(write_startup_state.status, write_startup_state.diagnostic);
  }

  if (config.create_fault_injection_point == "corrupt_catalog_before_verify") {
    // Test only: damage the written catalog so verification must catch it.
    const auto offset = CheckedPageOffset(config.page_size, kCatalogPageNumber);
    if (!offset.ok()) return PropagateDiagnostic(offset.status, offset.diagnostic);
    const u64 at = offset.offset + kPageHeaderSerializedBytes + 64;
    scratchbird::core::platform::byte value{};
    if (!device.ReadAt(at, &value, 1).ok()) {
      return LifecycleError("SB-DB-LIFECYCLE-CREATE-FAULT-SETUP-FAILED",
                            "storage.database_lifecycle.create_fault_setup_failed",
                            config.path, "corrupt_catalog_read");
    }
    value = static_cast<scratchbird::core::platform::byte>(value ^ 0x5a);
    if (!device.WriteAt(at, &value, 1).ok()) {
      return LifecycleError("SB-DB-LIFECYCLE-CREATE-FAULT-SETUP-FAILED",
                            "storage.database_lifecycle.create_fault_setup_failed",
                            config.path, "corrupt_catalog_write");
    }
  }

  if (config.create_fault_injection_point ==
      "after_catalog_before_prepublish_sync") {
    return LifecycleError(
        "SB-DB-LIFECYCLE-CREATE-FAULT-AFTER-CATALOG",
        "storage.database_lifecycle.create_fault_after_catalog",
        config.path,
        "injected_prepublication_failure");
  }

  const auto prepublication_sync = SyncFileDeviceWithPolicy(
      &device,
      LifecycleDiskPolicy(config.page_size, false, true));
  if (!prepublication_sync.ok()) {
    return PropagateStorageFailure(prepublication_sync.status,
                                   prepublication_sync.diagnostic,
                                   config.path,
                                   "create.prepublication_sync",
                                   true);
  }

  // SEARCH_KEY: SB_CREATE_VERIFIES_EVERYTHING_WRITTEN (owner direction
  // 2026-10-30): during create the file is an output file, not a database, and
  // a file whose contents differ from what create built -- or that lacks any
  // permission, L5's included -- is corrupt. Everything is read back from the
  // owned device and checked BEFORE the inventory publish, which is the commit
  // point; any failure returns uncommitted and the create guard removes the
  // file.
  {
    const auto verify_failed = [&](std::string detail) {
      return LifecycleError("SB-DB-LIFECYCLE-CREATE-VERIFY-FAILED",
                            "storage.database_lifecycle.create_verify_failed",
                            config.path, std::move(detail));
    };
    // The header as last written: sealed with the private locator marker.
    std::vector<scratchbird::core::platform::byte> header_readback(
        sealed_header.serialized.size());
    if (!device.ReadAt(0, header_readback.data(), header_readback.size()).ok() ||
        !std::equal(header_readback.begin(), header_readback.end(),
                    sealed_header.serialized.begin())) {
      return verify_failed("database_header");
    }
    std::vector<CatalogPageRow> written_rows;
    const auto read_rows = ReadCatalogPageRows(&device, config.page_size, &written_rows,
                                               config.database_uuid.value,
                                               config.filespace_uuid.value);
    if (!read_rows.ok()) {
      return verify_failed("catalog_unreadable:" + read_rows.diagnostic.diagnostic_code);
    }
    if (written_rows.size() != expected_catalog_rows.size()) {
      return verify_failed("catalog_row_count:" + std::to_string(written_rows.size()) +
                           "!=" + std::to_string(expected_catalog_rows.size()));
    }
    for (std::size_t i = 0; i < written_rows.size(); ++i) {
      const auto& got = written_rows[i];
      const auto& want = expected_catalog_rows[i];
      if (got.kind != want.kind || got.ordinal != want.ordinal || got.payload != want.payload) {
        return verify_failed("catalog_row_mismatch:" + std::to_string(want.ordinal));
      }
    }
    if (!ReadStartupStatePageBody(&device, config.page_size).ok()) {
      return verify_failed("startup_state_unreadable");
    }
    // Permissions, read from the written rows: the bootstrap validator, then
    // the owner, L5 and every agent type the policy pack declares.
    std::vector<CatalogTypedRecord> security_records;
    std::optional<scratchbird::core::catalog::CatalogRuntimeAuthorityBinding> binding;
    // Agent type -> its committed primary policy UUIDs, read from the written
    // rows. A type can have more than one (canonical and runtime-lifecycle).
    std::multimap<std::string, scratchbird::core::platform::Uuid> primary_policy_by_type;
    for (const auto& row : written_rows) {
      if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
      auto decoded = DecodeCatalogTypedRecord(row);
      if (!decoded.ok()) return verify_failed("catalog_record_undecodable");
      if (scratchbird::core::catalog::CatalogAgentBootstrapMatchesHeader(
              scratchbird::core::catalog::BorrowCatalogTypedRecord(decoded.record))) {
        const auto agent = scratchbird::core::catalog::DecodeCatalogAgentBootstrapDefinition(
            decoded.record.payload);
        if (!agent.ok()) return verify_failed("agent_policy_undecodable");
        if (agent.record->kind == scratchbird::core::catalog::AgentBootstrapDefinitionKind::policy &&
            agent.record->definition_uuid == agent.record->policy_uuid)
          primary_policy_by_type.emplace(std::string(agent.record->agent_type),
                                         agent.record->definition_uuid);
        continue;
      }
      if (scratchbird::core::catalog::CatalogRuntimeAuthorityBindingMatchesHeader(decoded.record)) {
        const auto parsed = scratchbird::core::catalog::DecodeCatalogRuntimeAuthorityBinding(
            decoded.record.payload);
        if (!parsed.ok() || binding) return verify_failed("runtime_authority_binding");
        binding = parsed.record;
        continue;
      }
      if (scratchbird::core::catalog::IsCatalogSecurityRecordKind(decoded.record.header.kind))
        security_records.push_back(std::move(decoded.record));
    }
    const auto validated = ValidateBootstrapSecurityRecords(security_records, config.path);
    if (!validated.ok()) {
      return verify_failed("security:" + validated.diagnostic.diagnostic_code);
    }
    if (!config.bootstrap_principal_name.empty()) {
      if (!validated.state.present ||
          validated.state.principal_uuid.value != bootstrap_principal_uuid.value) {
        return verify_failed("bootstrap_owner");
      }
      if (validated.state.l5_principal_uuid.value.is_nil() ||
          validated.state.l5_principal_uuid.value != internal_service_principal_uuid.value) {
        return verify_failed("l5_principal_or_sysarch_membership");
      }
      if (!binding || binding->service_principal_uuid != internal_service_principal_uuid.value ||
          binding->database_uuid != config.database_uuid.value) {
        return verify_failed("l5_runtime_authority_binding");
      }
    }
    // Every grant and role the pack declares, and every agent type's
    // principal with exactly one membership in its pack role.
    std::set<scratchbird::core::platform::Uuid> object_uuids;
    std::map<std::string, scratchbird::core::platform::Uuid> principal_by_name;
    std::map<scratchbird::core::platform::Uuid,
             std::vector<scratchbird::core::platform::Uuid>> roles_of_member;
    // SB_AGENT_PRINCIPAL_BINDING_BY_UUID: policy UUID -> linked principals.
    std::map<scratchbird::core::platform::Uuid,
             std::vector<scratchbird::core::platform::Uuid>> links_by_policy;
    for (const auto& record : security_records) {
      object_uuids.insert(record.header.object_uuid.value);
      const auto security = scratchbird::core::catalog::DecodeCatalogSecurityRecord(
          record.header.kind, record.payload);
      if (!security.ok()) return verify_failed("security_record_undecodable");
      if (record.header.kind == CatalogRecordKind::user_account) {
        const auto name = security.record->Attribute("principal_name");
        if (name) principal_by_name.emplace(std::string(*name), record.header.object_uuid.value);
      } else if (record.header.kind == CatalogRecordKind::grant_record &&
                 security.record->Attribute("grant_class") ==
                     std::optional<std::string_view>("role_membership")) {
        roles_of_member[security.record->Identity("member_uuid")].push_back(
            security.record->Identity("role_uuid"));
      } else if (record.header.kind == CatalogRecordKind::grant_record &&
                 security.record->Attribute("grant_class") ==
                     std::optional<std::string_view>(kAgentPrincipalBindingClass)) {
        links_by_policy[security.record->Identity("target_uuid")].push_back(
            security.record->Identity("subject_uuid"));
      }
    }
    // SB_CREATE_REGISTERS_ALL_OBJECT_NAMES: every named SQL object has a name.
    {
      std::set<scratchbird::core::platform::Uuid> name_targets;
      for (const auto& row : written_rows) {
        if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
        const auto decoded = DecodeCatalogTypedRecord(row);
        if (!decoded.ok()) return verify_failed("catalog_record_undecodable");
        if (decoded.record.header.kind != CatalogRecordKind::localized_name) continue;
        const auto name = scratchbird::core::catalog::DecodeCatalogLocalizedName(
            decoded.record.payload);
        if (!name.ok()) return verify_failed("localized_name_undecodable");
        name_targets.insert(name.record->target_object_uuid.value);
      }
      for (const auto& row : written_rows) {
        if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
        const auto decoded = DecodeCatalogTypedRecord(row);
        if (!decoded.ok()) return verify_failed("catalog_record_undecodable");
        if (CreateObjectNameFor(decoded.record) &&
            !name_targets.contains(decoded.record.header.object_uuid.value))
          return verify_failed("object_name_missing");
      }
    }
    for (const auto& role : policy_seed_pack.roles)
      if (!object_uuids.contains(role.role_uuid)) return verify_failed("pack_role_missing");
    for (const auto& grant : policy_seed_pack.grants)
      if (!object_uuids.contains(grant.grant_uuid)) return verify_failed("pack_grant_missing");
    if (!config.bootstrap_principal_name.empty()) {
      for (const auto& agent : policy_seed_pack.agent_types) {
        const auto principal = principal_by_name.find(agent.agent_type_id);
        if (principal == principal_by_name.end())
          return verify_failed("agent_principal_missing:" + agent.agent_type_id);
        const auto roles = roles_of_member.find(principal->second);
        if (roles == roles_of_member.end() || roles->second.size() != 1 ||
            roles->second.front() != agent.role_uuid)
          return verify_failed("agent_role_membership:" + agent.agent_type_id);
        // Every committed primary policy of this type links to exactly this
        // principal.
        const auto [first, last] = primary_policy_by_type.equal_range(agent.agent_type_id);
        for (auto policy = first; policy != last; ++policy) {
          const auto links = links_by_policy.find(policy->second);
          if (links == links_by_policy.end() || links->second.size() != 1 ||
              links->second.front() != principal->second)
            return verify_failed("agent_principal_binding:" + agent.agent_type_id);
        }
      }
      // And no link names anything else: every link targets a committed
      // primary policy and an agent principal, never the owner or L5.
      std::set<scratchbird::core::platform::Uuid> primary_policies;
      for (const auto& [type, uuid] : primary_policy_by_type) primary_policies.insert(uuid);
      for (const auto& [policy, principals] : links_by_policy) {
        if (!primary_policies.contains(policy)) return verify_failed("agent_binding_unknown_policy");
        for (const auto& linked : principals)
          if (linked == bootstrap_principal_uuid.value ||
              linked == internal_service_principal_uuid.value ||
              !object_uuids.contains(linked))
            return verify_failed("agent_binding_principal_invalid");
      }
    }
  }

  if (config.create_fault_injection_point ==
      "after_prepublish_sync_before_inventory_publish") {
    return LifecycleError(
        "SB-DB-LIFECYCLE-CREATE-FAULT-BEFORE-INVENTORY-PUBLISH",
        "storage.database_lifecycle.create_fault_before_inventory_publish",
        config.path,
        "injected_prepublication_failure");
  }

  auto make_committed_result = [&](DatabaseCreateFinalityClass finality,
                                   DiskHealthSnapshot disk_health,
                                   std::string warning_code = {},
                                   std::string warning_detail = {}) {
    DatabaseLifecycleResult result;
    result.status = DatabaseLifecycleOkStatus();
    if (finality == DatabaseCreateFinalityClass::committed_with_warning) {
      result.status.severity = Severity::warning;
    }
    result.state = MakeState(config.path,
                             header_result.header,
                             config.database_uuid,
                             config.filespace_uuid,
                             DatabaseLifecyclePhase::created,
                             false,
                             false,
                             false,
                             std::move(disk_health),
                             resource_seed_catalog,
                             policy_seed_pack.image,
                             created_catalog_summary,
                             bootstrap_evidence.inventory,
                             bootstrap_evidence.horizons,
                             initial_startup_state);
    result.create_finality = finality;
    result.bootstrap_principal_uuid = bootstrap_principal_uuid;
    result.bootstrap_sysarch_role_uuid = bootstrap_sysarch_role_uuid;
    result.bootstrap_membership_uuid = bootstrap_membership_uuid;
    // Nil here is the documented value for "not requested", so a caller that
    // did request a service principal must receive its identity or it cannot
    // tell provisioning from a no-op.
    result.internal_service_principal_uuid = internal_service_principal_uuid;
    result.internal_principal_uuids = internal_principal_uuids;
    if (!warning_code.empty()) {
      result.diagnostic = MakeDatabaseLifecycleDiagnostic(
          result.status,
          std::move(warning_code),
          "storage.database_lifecycle.create_committed_with_warning",
          config.path,
          std::move(warning_detail));
    }
    return result;
  };

  auto persist_committed_startup_evidence = [&]() {
    StartupStateRecord committed_startup_state = initial_startup_state;
    committed_startup_state.bootstrap_local_transaction_id =
        bootstrap_evidence.committed_local_transaction_id;
    committed_startup_state = RecordStartupLifecycleEvidence(
        std::move(committed_startup_state),
        StartupLifecycleDurablePhase::create_tx1_committed,
        bootstrap_evidence.committed_local_transaction_id,
        config.creation_unix_epoch_millis,
        StartupLifecycleEvidenceFlag::bootstrap_tx1_committed);
    committed_startup_state.completed_phases.push_back(
        "create.bootstrap_transaction_committed");
    const auto written = WriteStartupStatePageBody(&device,
                                                   committed_startup_state);
    if (!written.ok()) {
      return PropagateDiagnostic(written.status, written.diagnostic);
    }
    const auto synced = SyncFileDeviceWithPolicy(
        &device,
        LifecycleDiskPolicy(config.page_size, false, true));
    if (!synced.ok()) {
      return PropagateDiagnostic(synced.status, synced.diagnostic);
    }
    initial_startup_state = std::move(committed_startup_state);
    DatabaseLifecycleResult result;
    result.status = DatabaseLifecycleOkStatus();
    return result;
  };

  const auto publish_txn_inventory = PublishInitialTransactionInventoryPage(
      &device,
      page_context,
      bootstrap_evidence,
      config.create_fault_injection_point);
  if (!publish_txn_inventory.ok()) {
    if (!publish_txn_inventory.database_sync_completed) {
      return MarkStoragePartial(publish_txn_inventory.lifecycle,
                                config.path,
                                "create.inventory_publish_sync");
    }
    LocalTransactionInventory inventory_readback;
    LocalTransactionHorizons horizons_readback;
    const auto direct_read = ReadTransactionInventoryPageWithoutJournal(
        &device,
        config.page_size,
        &inventory_readback,
        &horizons_readback,
        config.database_uuid.value,
        config.filespace_uuid.value);
    const auto committed_readback = direct_read.ok()
                                        ? ValidateCommittedLifecycleTransaction(
                                              inventory_readback,
                                              kBootstrapCatalogTransactionId,
                                              config.path,
                                              "SB-DB-LIFECYCLE-BOOTSTRAP-TX-MISSING",
                                              "SB-DB-LIFECYCLE-BOOTSTRAP-TX-INVALID-STATE")
                                        : direct_read;
    if (!committed_readback.ok()) {
      return MarkStoragePartial(publish_txn_inventory.lifecycle,
                                config.path,
                                "create.inventory_publish");
    }
    create_guard.committed_by_inventory = true;
    const auto startup_evidence = persist_committed_startup_evidence();
    const auto close_after_warning = device.Close();
    std::string detail =
        publish_txn_inventory.lifecycle.diagnostic.diagnostic_code;
    if (!startup_evidence.ok()) {
      detail += ";startup_evidence=" +
                startup_evidence.diagnostic.diagnostic_code;
    }
    if (!close_after_warning.ok()) {
      detail += ";close=" + close_after_warning.diagnostic.diagnostic_code;
    }
    return make_committed_result(
        DatabaseCreateFinalityClass::committed_with_warning,
        create_health.snapshot,
        "SB-DB-LIFECYCLE-CREATE-COMMITTED-SUBORDINATE-WARNING",
        detail);
  }
  create_guard.committed_by_inventory =
      publish_txn_inventory.database_sync_completed;

  LocalTransactionInventory authoritative_inventory;
  LocalTransactionHorizons authoritative_horizons;
  const auto authoritative_read = ReadTransactionInventoryPageWithoutJournal(
      &device,
      config.page_size,
      &authoritative_inventory,
      &authoritative_horizons,
      config.database_uuid.value,
      config.filespace_uuid.value);
  const auto authoritative_commit = authoritative_read.ok()
                                        ? ValidateCommittedLifecycleTransaction(
                                              authoritative_inventory,
                                              kBootstrapCatalogTransactionId,
                                              config.path,
                                              "SB-DB-LIFECYCLE-BOOTSTRAP-TX-MISSING",
                                              "SB-DB-LIFECYCLE-BOOTSTRAP-TX-INVALID-STATE")
                                        : authoritative_read;
  if (!authoritative_commit.ok()) {
    const auto close_after_warning = device.Close();
    std::string detail = authoritative_commit.diagnostic.diagnostic_code;
    if (!close_after_warning.ok()) {
      detail += ";close=" + close_after_warning.diagnostic.diagnostic_code;
    }
    return make_committed_result(
        DatabaseCreateFinalityClass::committed_with_warning,
        create_health.snapshot,
        "SB-DB-LIFECYCLE-CREATE-COMMITTED-READBACK-WARNING",
        detail);
  }

  const auto startup_evidence = persist_committed_startup_evidence();
  if (!startup_evidence.ok()) {
    const auto close_after_warning = device.Close();
    std::string detail = startup_evidence.diagnostic.diagnostic_code;
    if (!close_after_warning.ok()) {
      detail += ";close=" + close_after_warning.diagnostic.diagnostic_code;
    }
    return make_committed_result(
        DatabaseCreateFinalityClass::committed_with_warning,
        create_health.snapshot,
        "SB-DB-LIFECYCLE-CREATE-COMMITTED-STARTUP-EVIDENCE-WARNING",
        detail);
  }

  if (config.create_fault_injection_point ==
      "after_inventory_durable_before_readback") {
    const auto close_after_warning = device.Close();
    return make_committed_result(
        DatabaseCreateFinalityClass::committed_with_warning,
        create_health.snapshot,
        "SB-DB-LIFECYCLE-CREATE-COMMITTED-POSTPUBLICATION-WARNING",
        close_after_warning.ok()
            ? "injected_after_inventory_durable_before_readback"
            : "injected_after_inventory_durable_before_readback;close=" +
                  close_after_warning.diagnostic.diagnostic_code);
  }

  const auto final_create_health = CheckDiskDeviceHealth(device,
                                                         LifecycleDiskPolicy(config.page_size, false, true));
  if (!final_create_health.ok()) {
    const auto close_after_warning = device.Close();
    std::string detail = final_create_health.diagnostic.diagnostic_code;
    if (!close_after_warning.ok()) {
      detail += ";close=" + close_after_warning.diagnostic.diagnostic_code;
    }
    return make_committed_result(
        DatabaseCreateFinalityClass::committed_with_warning,
        final_create_health.snapshot,
        "SB-DB-LIFECYCLE-CREATE-COMMITTED-HEALTH-WARNING",
        detail);
  }
  // Keep the creator's original inode and exclusive locks through verification.
  // A pathname reopen here would release ownership before creation was finished.
  const auto bootstrap_security_readback = ReadBootstrapSecurityCatalogFromOwnedDevice(
      device, config.path, config.database_uuid.value, config.filespace_uuid.value);
  const bool bootstrap_matches = bootstrap_security_readback.ok() &&
      bootstrap_security_readback.state.principal_uuid.value == bootstrap_principal_uuid.value &&
      bootstrap_security_readback.state.sysarch_role_uuid.value == bootstrap_sysarch_role_uuid.value &&
      bootstrap_security_readback.state.membership_uuid.value == bootstrap_membership_uuid.value &&
      bootstrap_security_readback.state.principal_name == config.bootstrap_principal_name &&
      bootstrap_security_readback.state.credential_fingerprint == config.bootstrap_credential_fingerprint;
  if (!bootstrap_matches) {
    const auto closed = device.Close();
    auto detail = bootstrap_security_readback.ok()
        ? std::string("bootstrap_creation_identity_mismatch")
        : bootstrap_security_readback.diagnostic.diagnostic_code;
    if (!closed.ok()) detail += ";close=" + closed.diagnostic.diagnostic_code;
    return make_committed_result(
        DatabaseCreateFinalityClass::committed_with_warning,
        final_create_health.snapshot,
        "SB-DB-LIFECYCLE-CREATE-COMMITTED-CATALOG-READBACK-WARNING", detail);
  }
  const auto close = device.Close();
  if (!close.ok()) {
    return make_committed_result(
        DatabaseCreateFinalityClass::committed_with_warning,
        final_create_health.snapshot,
        "SB-DB-LIFECYCLE-CREATE-COMMITTED-CLOSE-WARNING",
        close.diagnostic.diagnostic_code);
  }

  auto result = make_committed_result(DatabaseCreateFinalityClass::committed,
                                      final_create_health.snapshot);
  result.create_handoff = DatabaseCreateHandoffState::verified_and_closed;
  result.bootstrap_policy_generation = bootstrap_security_readback.state.policy_generation;
  return result;
}

DatabaseCatalogIdentityReadResult ReadDatabaseCatalogIdentity(
    const std::string& path,
    const scratchbird::core::platform::Uuid& expected_database_uuid) {
  return ReadDatabaseCatalogIdentity(path, expected_database_uuid, {});
}

DatabaseCatalogIdentityReadResult ReadDatabaseCatalogIdentity(
    const std::string& path,
    const scratchbird::core::platform::Uuid& expected_database_uuid,
    const std::shared_ptr<disk::RouteOwnershipLease>& served_owner) {
  const auto propagate = [](Status status, DiagnosticRecord diagnostic) {
    DatabaseCatalogIdentityReadResult result;
    result.status = status;
    result.diagnostic = std::move(diagnostic);
    return result;
  };
  const auto refuse = [&](const char* detail) {
    const auto error = LifecycleError("DATATYPE.DESCRIPTOR.INVALID",
        "storage.database_lifecycle.datatype_catalog_binding_invalid", path, detail);
    return propagate(error.status, error.diagnostic);
  };
  if (path.empty() || !scratchbird::core::uuid::IsEngineIdentityUuid(expected_database_uuid))
    return refuse("database_identity_required");

  // FileDevice retains the path serialization/ownership guard until Close.
  // Read the immutable bootstrap record and its owning committed inventory
  // through that one device, not a path-based cache or an unowned header hint.
  // SB_CLARIFY_CATALOG_CHAIN_MEMO (owner-approved 2026-11-02): the record may
  // come from CATALOG_CHAIN_MEMO, but only after every catalog chain page has
  // been re-read through this same device and found byte-identical to the
  // remembered walk, which was checked against these same database and
  // filespace identities. The header, pages, startup state, inventory and
  // commitment are still read fresh here; no header hint is trusted.
  FileDevice device;
  const auto opened = served_owner != nullptr
      ? device.OpenServed(served_owner, path, FileOpenMode::open_existing_read_only)
      : device.Open(path, FileOpenMode::open_existing_read_only);
  if (!opened.ok()) return propagate(opened.status, opened.diagnostic);
  SerializedDatabaseHeader bytes{};
  const auto read_header = device.ReadAt(0, bytes.data(), bytes.size());
  if (!read_header.ok()) return propagate(read_header.status, read_header.diagnostic);
  const auto header = ParseDatabaseHeader(bytes);
  if (!header.ok()) return propagate(header.status, header.diagnostic);
  if (header.header.database_uuid != expected_database_uuid)
    return refuse("database_header_identity_mismatch");
  // This reader has no decryption or cluster-provider authority. Such sources
  // must use their owning admitted reader, never a local raw-byte shortcut.
  if ((header.header.feature_flags &
       (disk::DatabaseFeatureFlag::encrypted_database |
        disk::DatabaseFeatureFlag::cluster_structures_present)) != 0 ||
      (header.header.compatibility_flags &
       (disk::DatabaseCompatibilityFlag::requires_decryption_password |
        disk::DatabaseCompatibilityFlag::requires_cluster_authority)) != 0)
    return refuse("database_requires_external_read_authority");
  const auto policy = LifecycleDiskPolicy(header.header.page_size, true, true);
  const auto health = CheckDiskDeviceHealth(device, policy);
  if (!health.ok()) return propagate(health.status, health.diagnostic);
  const auto pages = ValidateCorePageHeaders(
      &device, header.header.page_size, policy, PageType::security_root);
  if (!pages.ok()) return propagate(pages.status, pages.diagnostic);
  const auto startup = ReadStartupStatePageBody(&device, header.header.page_size);
  if (!startup.ok()) return propagate(startup.status, startup.diagnostic);
  if (startup.state.database_uuid.value != expected_database_uuid)
    return refuse("database_startup_identity_mismatch");
  const auto identities = ValidateStartupPageIdentities(
      &device, header.header.page_size, policy, startup.state.database_uuid,
      startup.state.first_filespace_uuid);
  if (!identities.ok()) return propagate(identities.status, identities.diagnostic);
  // The candidate check is the same for a remembered record and a fresh one.
  const auto owner_mismatch = [&](const scratchbird::core::catalog::CatalogDatabaseRecord& candidate) {
    return candidate.database_uuid.value != expected_database_uuid ||
           candidate.database_header_format_major != header.header.format_major ||
           candidate.database_header_format_minor != header.header.format_minor ||
           candidate.page_size != header.header.page_size ||
           candidate.creation_unix_epoch_millis != header.header.creation_unix_epoch_millis ||
           candidate.feature_flags != header.header.feature_flags ||
           candidate.compatibility_flags != header.header.compatibility_flags ||
           candidate.catalog_manifest_format_version != kDatabaseCatalogManifestFormatCurrent ||
           candidate.creator_transaction_number != kBootstrapCatalogTransactionId;
  };
  auto& memo = SharedCatalogChainMemo();
  const auto current = memo.FindCurrent(path, &device, header.header.page_size,
      expected_database_uuid, startup.state.first_filespace_uuid.value);
  const auto remembered = current ? current->Get(&CatalogChainMemo::Entry::identity) : nullptr;
  std::vector<CatalogPageRow> rows;
  CatalogChainImage chain;
  std::optional<scratchbird::core::catalog::CatalogDatabaseRecord> record;
  if (remembered) {
    if (owner_mismatch(remembered->record)) return refuse("database_catalog_owner_mismatch");
    record = remembered->record;
  } else {
  const auto read_rows = ReadCatalogPageRows(&device, header.header.page_size, &rows,
      expected_database_uuid, startup.state.first_filespace_uuid.value, &chain);
  if (!read_rows.ok()) return propagate(read_rows.status, read_rows.diagnostic);
  for (const auto& row : rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
    const auto typed = scratchbird::core::catalog::DecodeCatalogTypedRecordView(row.kind, row.payload);
    if (!typed.ok()) return propagate(typed.diagnostic.status,
        scratchbird::core::catalog::MaterializeCatalogRecordDiagnostic(typed.diagnostic));
    if (typed.record->header.kind != CatalogRecordKind::database) continue;
    if (record || typed.record->header.deleted || typed.record->header.record_version != 1)
      return refuse("database_catalog_record_ambiguous");
    const auto decoded = scratchbird::core::catalog::DecodeCatalogDatabaseRecord(
        typed.record->payload);
    if (!decoded.ok()) return refuse("database_catalog_payload_invalid");
    const auto& candidate = *decoded.record;
    if (owner_mismatch(candidate)) return refuse("database_catalog_owner_mismatch");
    record = candidate;
  }
  if (!record) return refuse("database_catalog_record_missing");
  }
  LocalTransactionInventory inventory;
  LocalTransactionHorizons horizons;
  const auto read_inventory = ReadTransactionInventoryPageWithoutJournal(
      &device, header.header.page_size, &inventory, &horizons,
      expected_database_uuid, startup.state.first_filespace_uuid.value);
  if (!read_inventory.ok()) return propagate(read_inventory.status, read_inventory.diagnostic);
  const auto committed = ValidateCommittedLifecycleTransaction(
      inventory, record->creator_transaction_number, path,
      "SB-DB-DATATYPE-CATALOG-TX-MISSING", "SB-DB-DATATYPE-CATALOG-TX-NOT-COMMITTED");
  if (!committed.ok()) return propagate(committed.status, committed.diagnostic);
  const auto closed = device.Close();
  if (!closed.ok()) return propagate(closed.status, closed.diagnostic);
  if (!remembered)
    memo.Remember(path, std::move(chain), &CatalogChainMemo::Entry::identity,
                  std::shared_ptr<const IdentityChainResult>(
                      std::make_shared<IdentityChainResult>(IdentityChainResult{*record})));
  DatabaseCatalogIdentityReadResult result;
  result.status = DatabaseLifecycleOkStatus();
  result.record = std::move(record);
  return result;
}

DatabaseBootstrapMetricCatalogReadResult ReadDatabaseBootstrapMetricCatalog(
    const std::string& path, const scratchbird::core::platform::Uuid& expected_database_uuid) {
  return ReadDatabaseBootstrapMetricCatalog(path, expected_database_uuid, {});
}

DatabaseBootstrapMetricCatalogReadResult ReadDatabaseBootstrapMetricCatalog(
    const std::string& path, const scratchbird::core::platform::Uuid& expected_database_uuid,
    const std::shared_ptr<disk::RouteOwnershipLease>& served_owner) {
  namespace catalog = scratchbird::core::catalog;
  const auto fail = [&](const char* detail) {
    const auto error = LifecycleError("CATALOG.INVALID_INPUT", "catalog.metric_catalog.invalid", path, detail);
    return DatabaseBootstrapMetricCatalogReadResult{error.status, error.diagnostic, {}};
  };
  const auto propagate = [](const auto& result) {
    return DatabaseBootstrapMetricCatalogReadResult{result.status, result.diagnostic, {}};
  };
  if (path.empty() || path.find('\0') != std::string::npos ||
      !scratchbird::core::uuid::IsEngineIdentityUuid(expected_database_uuid))
    return fail("node_identity_required");
  FileDevice device;
  const auto opened = served_owner != nullptr
      ? device.OpenServed(served_owner, path, FileOpenMode::open_existing_read_only)
      : device.Open(path, FileOpenMode::open_existing_read_only);
  if (!opened.ok()) return propagate(opened);
  SerializedDatabaseHeader bytes{};
  const auto io = device.ReadAt(0, bytes.data(), bytes.size());
  if (!io.ok()) return propagate(io);
  const auto header = ParseDatabaseHeader(bytes);
  if (!header.ok()) return propagate(header);
  if (header.header.database_uuid != expected_database_uuid) return fail("node_identity_mismatch");
  if ((header.header.feature_flags & (disk::DatabaseFeatureFlag::encrypted_database |
          disk::DatabaseFeatureFlag::cluster_structures_present)) ||
      (header.header.compatibility_flags & (disk::DatabaseCompatibilityFlag::requires_decryption_password |
          disk::DatabaseCompatibilityFlag::requires_cluster_authority)))
    return fail("node_requires_external_read_authority");
  const auto policy = LifecycleDiskPolicy(header.header.page_size, true, true);
  const auto health = CheckDiskDeviceHealth(device, policy);
  if (!health.ok()) return propagate(health);
  const auto startup = ReadStartupStatePageBody(&device, header.header.page_size);
  if (!startup.ok()) return propagate(startup);
  if (startup.state.database_uuid.value != expected_database_uuid) return fail("startup_identity_mismatch");
  const auto page_ids = ValidateStartupPageIdentities(&device, header.header.page_size, policy,
      startup.state.database_uuid, startup.state.first_filespace_uuid);
  if (!page_ids.ok()) return propagate(page_ids);
  LocalTransactionInventory inventory;
  LocalTransactionHorizons horizons;
  const auto loaded = ReadTransactionInventoryPageWithoutJournal(&device, header.header.page_size,
      &inventory, &horizons, expected_database_uuid, startup.state.first_filespace_uuid.value);
  if (!loaded.ok()) return propagate(loaded);
  const auto origin = scratchbird::transaction::mga::LookupLocalTransaction(
      inventory, MakeLocalTransactionId(kBootstrapCatalogTransactionId));
  if (!origin.ok() || !scratchbird::transaction::mga::HasCommittedInventoryOutcome(origin.entry))
    return fail("creation_transaction_not_committed");
  std::vector<CatalogPageRow> rows;
  const auto read = ReadCatalogPageRows(&device, header.header.page_size, &rows,
      expected_database_uuid, startup.state.first_filespace_uuid.value);
  if (!read.ok()) return propagate(read);
  std::map<scratchbird::core::platform::Uuid, CatalogTypedRecord> selected;
  std::optional<scratchbird::core::platform::Uuid> metrics_schema;
  std::set<scratchbird::core::platform::Uuid> object_identities;
  std::set<scratchbird::core::platform::Uuid> row_identities;
  std::vector<CatalogTypedRecord> schema_graph;
  bool database_record_found = false;
  for (const auto& row : rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
    const auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok()) return propagate(decoded);
    const auto& record = decoded.record;
    if (!row_identities.insert(record.header.row_uuid.value).second)
      return fail("duplicate_catalog_row_identity");
    if (!record.header.object_uuid.value.is_nil() &&
        !object_identities.insert(record.header.object_uuid.value).second)
      return fail("duplicate_catalog_object_identity");
    if (record.header.kind == CatalogRecordKind::database) {
      const auto database = catalog::DecodeCatalogDatabaseRecord(record.payload);
      if (!database.ok() || database_record_found || record.header.deleted || record.header.record_version != 1 ||
          database.record->database_uuid.value != expected_database_uuid ||
          database.record->creator_transaction_number != kBootstrapCatalogTransactionId ||
          database.record->page_size != header.header.page_size ||
          database.record->database_header_format_major != header.header.format_major ||
          database.record->database_header_format_minor != header.header.format_minor ||
          database.record->catalog_manifest_format_version != kDatabaseCatalogManifestFormatCurrent ||
          database.record->creation_unix_epoch_millis != header.header.creation_unix_epoch_millis ||
          database.record->feature_flags != header.header.feature_flags ||
          database.record->compatibility_flags != header.header.compatibility_flags)
        return fail("database_catalog_owner_mismatch");
      database_record_found = true;
      schema_graph.push_back(record);
    }
    if (record.header.kind == CatalogRecordKind::schema) {
      const auto schema = catalog::DecodeCatalogSchemaRecord(record.payload);
      if (!schema.ok() || !catalog::CatalogSchemaPayloadMatchesHeader(record)) return fail("invalid_schema_record");
      schema_graph.push_back(record);
      if (schema.record->path_cache == kLocalSysMetricsSchemaPath) {
        if (metrics_schema || record.header.deleted || schema.record->creator_transaction_number != kBootstrapCatalogTransactionId)
          return fail("invalid_metrics_schema");
        metrics_schema = record.header.object_uuid.value;
      }
    }
    if (record.header.kind != CatalogRecordKind::metric_descriptor &&
        record.header.kind != CatalogRecordKind::metric_label_schema &&
        !catalog::IsCatalogMetricRetentionPolicyPayload(record.payload) &&
        !catalog::IsCatalogMetricVisibilityPolicyPayload(record.payload)) continue;
    if (record.header.deleted || !selected.emplace(record.header.object_uuid.value, record).second)
      return fail("duplicate_or_deleted_metric_dependency");
  }
  if (!database_record_found || !catalog::ValidateCatalogSchemaGraph(schema_graph))
    return fail("invalid_catalog_schema_graph");
  DatabaseBootstrapMetricCatalogReadResult result;
  result.status = DatabaseLifecycleOkStatus();
  std::set<std::string> families;
  std::set<scratchbird::core::platform::Uuid> used;
  for (const auto& [id, record] : selected) {
    if (record.header.kind != CatalogRecordKind::metric_descriptor) continue;
    const auto descriptor = catalog::DecodeCatalogMetricDescriptor(record.payload);
    if (!descriptor.ok()) return fail("invalid_metric_descriptor");
    const auto& d = *descriptor.record;
    if (!metrics_schema || record.header.parent_uuid.value != *metrics_schema ||
        d.definition.cluster_only || d.binding.metric_uuid != id ||
        !families.insert(d.definition.family).second) return fail("invalid_or_duplicate_metric_family");
    if (!used.insert(id).second) return fail("reused_metric_identity");
    catalog::CatalogMetricDefinitionBundle bundle;
    bundle.descriptor = d;
    const auto dependency = [&](const auto& uuid) -> const CatalogTypedRecord* {
      const auto found = selected.find(uuid);
      return found != selected.end() &&
          used.insert(uuid).second &&
          found->second.header.parent_uuid.kind == record.header.parent_uuid.kind &&
          found->second.header.parent_uuid.value == record.header.parent_uuid.value
          ? &found->second : nullptr;
    };
    const auto* retention_row = dependency(d.binding.retention_policy_uuid);
    const auto* visibility_row = dependency(d.binding.visibility_policy_uuid);
    if (!retention_row || !visibility_row) return fail("metric_policy_dependency_missing");
    const auto retention = catalog::DecodeCatalogMetricRetentionPolicy(retention_row->payload);
    const auto visibility = catalog::DecodeCatalogMetricVisibilityPolicy(visibility_row->payload);
    if (!retention.ok() || !visibility.ok()) return fail("metric_policy_dependency_invalid");
    bundle.retention = *retention.record;
    bundle.visibility = *visibility.record;
    if (bundle.retention.policy.policy_uuid != d.binding.retention_policy_uuid ||
        bundle.retention.policy.generation != d.binding.retention_policy_generation ||
        bundle.visibility.policy_uuid != d.binding.visibility_policy_uuid ||
        bundle.visibility.generation != d.binding.visibility_policy_generation ||
        bundle.visibility.database_uuid != expected_database_uuid || bundle.visibility.metric_uuid != id ||
        bundle.visibility.read_right != d.definition.security_family ||
        bundle.retention.policy.scope == "cluster") return fail("metric_policy_binding_mismatch");
    if (!d.binding.label_schema_uuid.is_nil()) {
      const auto* label_row = dependency(d.binding.label_schema_uuid);
      if (!label_row) return fail("metric_label_dependency_missing");
      const auto labels = catalog::DecodeCatalogMetricLabelSchema(label_row->payload);
      if (!labels.ok() || labels.record->label_schema_uuid != d.binding.label_schema_uuid ||
          labels.record->generation != d.binding.label_schema_generation || labels.record->cluster_only ||
          labels.record->labels.size() != d.definition.labels.size()) return fail("metric_label_binding_mismatch");
      for (std::size_t n = 0; n < d.definition.labels.size(); ++n) {
        const auto& a = labels.record->labels[n]; const auto& b = d.definition.labels[n];
        if (a.key != b.key || a.required != b.required || a.sensitive != b.sensitive ||
            a.value_type != b.value_type) return fail("metric_label_schema_mismatch");
      }
      bundle.labels = *labels.record;
    } else if (!d.definition.labels.empty() || d.binding.label_schema_generation)
      return fail("metric_label_schema_missing");
    const auto committed_origin = [&](const auto& value) {
      return value.origin_transaction_uuid.kind == origin.entry.identity.transaction_uuid.kind &&
          value.origin_transaction_uuid.value == origin.entry.identity.transaction_uuid.value &&
          value.origin_local_transaction_id == kBootstrapCatalogTransactionId;
    };
    if (!committed_origin(d) || !committed_origin(bundle.retention) || !committed_origin(bundle.visibility) ||
        (bundle.labels && !committed_origin(*bundle.labels))) return fail("metric_origin_mismatch");
    result.definitions.push_back(std::move(bundle));
  }
  if (used.size() != selected.size()) return fail("orphan_metric_dependency");
  for (const auto& bundle : result.definitions) {
    const auto& descriptor = bundle.descriptor;
    if (descriptor.definition.type != scratchbird::core::metrics::MetricType::rate) continue;
    const auto source = std::find_if(result.definitions.begin(), result.definitions.end(),
        [&](const auto& candidate) {
          return candidate.descriptor.binding.metric_uuid == descriptor.binding.rate_source_counter_uuid &&
              candidate.descriptor.binding.descriptor_generation == descriptor.binding.rate_source_counter_generation;
        });
    if (source == result.definitions.end() ||
        source->descriptor.definition.type != scratchbird::core::metrics::MetricType::counter)
      return fail("rate_source_counter_binding_invalid");
  }
  const auto closed = device.Close();
  if (!closed.ok()) return propagate(closed);
  return result;
}

namespace {
DatabaseBootstrapSecurityCatalogReadResult ReadBootstrapSecurityCatalogFromOwnedDevice(
    FileDevice& device, const std::string& path,
    const core::platform::Uuid& expected_database,
    const core::platform::Uuid& expected_filespace) {
  auto fail = [&](std::string code,
                  std::string message_key,
                  std::string detail = {}) {
    const auto lifecycle = LifecycleError(std::move(code),
                                          std::move(message_key),
                                          path,
                                          std::move(detail));
    DatabaseBootstrapSecurityCatalogReadResult result;
    result.status = lifecycle.status;
    result.diagnostic = lifecycle.diagnostic;
    return result;
  };
  auto propagate = [&](Status status, DiagnosticRecord diagnostic) {
    DatabaseBootstrapSecurityCatalogReadResult result;
    result.status = status;
    result.diagnostic = std::move(diagnostic);
    return result;
  };

  if (path.empty()) {
    return fail("SB-DB-BOOTSTRAP-SECURITY-PATH-REQUIRED",
                "storage.database_lifecycle.bootstrap_security_path_required");
  }
  for (const char* suffix : {".sb.security_principal_events",
                             ".sb.local_password_auth"}) {
    std::error_code ec;
    if (std::filesystem::exists(path + suffix, ec) && !ec) {
      return fail(
          "SB-DB-BOOTSTRAP-SECURITY-SIDECAR-FORBIDDEN",
          "storage.database_lifecycle.bootstrap_security_sidecar_forbidden",
          suffix);
    }
  }

  SerializedDatabaseHeader serialized_header{};
  const auto read_header = device.ReadAt(0,
                                         serialized_header.data(),
                                         serialized_header.size());
  if (!read_header.ok()) {
    return propagate(read_header.status, read_header.diagnostic);
  }
  const auto parsed_header = ParseDatabaseHeader(serialized_header);
  if (!parsed_header.ok()) {
    return propagate(parsed_header.status, parsed_header.diagnostic);
  }
  const auto read_policy = LifecycleDiskPolicy(parsed_header.header.page_size,
                                               true,
                                               true);
  const auto health = CheckDiskDeviceHealth(device, read_policy);
  if (!health.ok()) {
    return propagate(health.status, health.diagnostic);
  }
  TypedUuid database_uuid;
  database_uuid.kind = UuidKind::database;
  database_uuid.value = parsed_header.header.database_uuid;
  if (!expected_database.is_nil() && expected_database != database_uuid.value) {
    return fail("SB-DB-BOOTSTRAP-SECURITY-DATABASE-UUID-MISMATCH",
                "storage.database_lifecycle.bootstrap_security_database_uuid_mismatch");
  }
  DatabaseLocalPrivateSecurityLocatorInspectRequestV1 locator_request;
  locator_request.device = &device;
  locator_request.marker_bytes = parsed_header.header
                                     .database_local_private_relation_locator_marker;
  locator_request.expected_database_uuid = database_uuid;
  locator_request.page_size = parsed_header.header.page_size;
  locator_request.admit_exact_legacy_absence = false;
  const auto locator_inspection =
      InspectDatabaseLocalPrivateSecurityLocatorV1(locator_request);
  if (!locator_inspection.ok()) {
    return propagate(locator_inspection.status,
                     locator_inspection.diagnostic);
  }
  const auto core_pages = ValidateCorePageHeaders(
      &device,
      parsed_header.header.page_size,
      read_policy,
      PageType::security_root);
  if (!core_pages.ok()) {
    return propagate(core_pages.status, core_pages.diagnostic);
  }
  const auto startup = ReadStartupStatePageBody(&device,
                                                parsed_header.header.page_size);
  if (!startup.ok()) {
    return propagate(startup.status, startup.diagnostic);
  }
  if (!(startup.state.database_uuid.value == database_uuid.value)) {
    return fail(
        "SB-DB-BOOTSTRAP-SECURITY-DATABASE-UUID-MISMATCH",
        "storage.database_lifecycle.bootstrap_security_database_uuid_mismatch");
  }
  if (!expected_filespace.is_nil() &&
      expected_filespace != startup.state.first_filespace_uuid.value) {
    return fail("SB-DB-BOOTSTRAP-SECURITY-FILESPACE-UUID-MISMATCH",
                "storage.database_lifecycle.bootstrap_security_filespace_uuid_mismatch");
  }
  const auto startup_identities = ValidateStartupPageIdentities(
      &device,
      parsed_header.header.page_size,
      read_policy,
      database_uuid,
      startup.state.first_filespace_uuid);
  if (!startup_identities.ok()) {
    return propagate(startup_identities.status,
                     startup_identities.diagnostic);
  }

  // SEARCH_KEY: BOOTSTRAP_SECURITY_RESULT_MEMO. A remembered result is used
  // only if the chain is byte-identical now; otherwise the full read runs.
  auto& memo = SharedCatalogChainMemo();
  const auto current = memo.FindCurrent(path, &device, parsed_header.header.page_size, {}, {});
  auto remembered = current ? current->Get(&CatalogChainMemo::Entry::security) : nullptr;
  if (remembered && remembered->database_uuid != database_uuid.value) remembered.reset();
  std::vector<CatalogPageRow> catalog_rows;
  CatalogChainImage chain;
  const auto read_catalog = [&] {
    return ReadCatalogPageRows(&device, parsed_header.header.page_size,
                               &catalog_rows, {}, {}, &chain);
  };
  if (!remembered) {
    const auto catalog_read = read_catalog();
    if (!catalog_read.ok()) {
      return propagate(catalog_read.status, catalog_read.diagnostic);
    }
  }

  LocalTransactionInventory inventory;
  LocalTransactionHorizons horizons;
  const auto inventory_read = ReadTransactionInventoryPageWithoutJournal(
      &device,
      parsed_header.header.page_size,
      &inventory,
      &horizons,
      database_uuid.value,
      startup.state.first_filespace_uuid.value);
  if (!inventory_read.ok()) {
    return propagate(inventory_read.status, inventory_read.diagnostic);
  }
  const auto tx1 = ValidateCommittedLifecycleTransaction(
      inventory,
      kBootstrapCatalogTransactionId,
      path,
      "SB-DB-BOOTSTRAP-SECURITY-TX1-MISSING",
      "SB-DB-BOOTSTRAP-SECURITY-TX1-NOT-COMMITTED");
  if (!tx1.ok()) {
    return propagate(tx1.status, tx1.diagnostic);
  }

  const auto committed_origin=LookupLocalTransaction(inventory,
      MakeLocalTransactionId(kBootstrapCatalogTransactionId));
  const auto origin_uuid = committed_origin.entry.identity.transaction_uuid.value;
  if (remembered) {
    if (remembered->origin_transaction_uuid == origin_uuid) return remembered->result;
    // The chain is unchanged but the committed origin is not: read it in full.
    const auto catalog_read = read_catalog();
    if (!catalog_read.ok()) {
      return propagate(catalog_read.status, catalog_read.diagnostic);
    }
  }
  std::vector<CatalogTypedRecord> records;
  // The runtime authority binding travels in this same scan. It is a
  // config_profile record rather than a security record, so it is recognized
  // separately, but it is held to the same standard: recognized by its own
  // self-consistent content, proven committed by the same bootstrap
  // transaction, and unique. Recognition alone proves shape, not commitment.
  std::optional<scratchbird::core::catalog::CatalogRuntimeAuthorityBinding>
      runtime_authority_binding;
  std::vector<DatabaseBootstrapSecurityCatalogState::CommittedAgentPolicy>
      committed_agent_policies;
  u32 committed_agent_registrations = 0;
  for (const auto& row : catalog_rows) {
    if (row.kind != CatalogPageRowKind::typed_catalog_record) continue;
    auto decoded = DecodeCatalogTypedRecord(row);
    if (!decoded.ok()) return propagate(decoded.status, decoded.diagnostic);
    if (scratchbird::core::catalog::IsCatalogSecurityRecordKind(decoded.record.header.kind)) {
      const auto security=scratchbird::core::catalog::DecodeCatalogSecurityRecordView(
          decoded.record.header.kind,decoded.record.payload);
      if (!security.ok() || security.record->Unsigned("creator_tx")!=kBootstrapCatalogTransactionId ||
          security.record->Identity("origin_transaction_uuid")!=committed_origin.entry.identity.transaction_uuid.value)
        return fail("CATALOG.INVALID_INPUT","catalog.security_record.invalid",
            "security_origin_not_committed_bootstrap");
      records.push_back(std::move(decoded.record));
      continue;
    }
    // SEARCH_KEY: DATABASE_COMMITTED_AGENT_POLICY_READ
    // Agent policy committed at creation, held to the same standard as the
    // rows above: recognized by its own self-consistent content and proven
    // committed by the same bootstrap transaction. Declarations only.
    // The agent matcher only takes a view; the authority-binding header happens
    // to carry both overloads. Borrow rather than widen the shared header.
    if (scratchbird::core::catalog::CatalogAgentBootstrapMatchesHeader(
            scratchbird::core::catalog::BorrowCatalogTypedRecord(decoded.record))) {
      const auto agent = scratchbird::core::catalog::
          DecodeCatalogAgentBootstrapDefinition(decoded.record.payload);
      if (!agent.ok())
        return fail("CATALOG.INVALID_INPUT","catalog.agent_bootstrap.invalid",
            "agent_bootstrap_undecodable");
      if (agent.record->origin_transaction_uuid.value !=
              committed_origin.entry.identity.transaction_uuid.value ||
          agent.record->origin_local_transaction_id !=
              MakeLocalTransactionId(kBootstrapCatalogTransactionId).value)
        return fail("CATALOG.INVALID_INPUT","catalog.agent_bootstrap.invalid",
            "agent_bootstrap_origin_not_committed_bootstrap");
      if (agent.record->database_uuid != database_uuid.value)
        return fail("CATALOG.INVALID_INPUT","catalog.agent_bootstrap.invalid",
            "agent_bootstrap_database_mismatch");
      if (agent.record->kind ==
          scratchbird::core::catalog::AgentBootstrapDefinitionKind::registration) {
        ++committed_agent_registrations;
        continue;
      }
      // `properties` is schema-defined `key=value` configuration text. Only the
      // two fields needed to report what was committed are read here; the full
      // text stays the owning policy reader's to interpret.
      const auto property = [&](std::string_view key) -> std::string_view {
        const std::string_view text = agent.record->properties;
        for (std::size_t at = 0; at < text.size();) {
          const auto end = text.find('\n', at);
          const auto line = text.substr(at, end == std::string_view::npos
              ? std::string_view::npos : end - at);
          const auto split = line.find('=');
          if (split != std::string_view::npos && line.substr(0, split) == key)
            return line.substr(split + 1);
          if (end == std::string_view::npos) break;
          at = end + 1;
        }
        return {};
      };
      DatabaseBootstrapSecurityCatalogState::CommittedAgentPolicy policy;
      policy.agent_type.assign(agent.record->agent_type);
      policy.enabled = property("enabled") == "1";
      policy.generation = agent.record->generation;
      policy.policy_uuid = agent.record->definition_uuid;
      policy.primary = agent.record->definition_uuid == agent.record->policy_uuid;
      committed_agent_policies.push_back(std::move(policy));
      continue;
    }
    if (!scratchbird::core::catalog::CatalogRuntimeAuthorityBindingMatchesHeader(
            decoded.record))
      continue;
    const auto binding = scratchbird::core::catalog::
        DecodeCatalogRuntimeAuthorityBinding(decoded.record.payload);
    if (!binding.ok())
      return fail("CATALOG.INVALID_INPUT","catalog.runtime_authority_binding.invalid",
          "runtime_authority_binding_undecodable");
    // Same commitment proof the security rows carry, through the fields this
    // record type stores it in.
    if (binding.record->origin_transaction_uuid.value !=
            committed_origin.entry.identity.transaction_uuid.value ||
        binding.record->origin_local_transaction_id !=
            MakeLocalTransactionId(kBootstrapCatalogTransactionId).value)
      return fail("CATALOG.INVALID_INPUT","catalog.runtime_authority_binding.invalid",
          "runtime_authority_binding_origin_not_committed_bootstrap");
    // A binding belonging to another database is never this database's
    // authority, however well formed it is.
    if (binding.record->database_uuid != database_uuid.value)
      return fail("CATALOG.INVALID_INPUT","catalog.runtime_authority_binding.invalid",
          "runtime_authority_binding_database_mismatch");
    // Ambiguity is a refusal. Selecting one of several committed authority
    // bindings would be choosing an authority rather than reading one.
    if (runtime_authority_binding)
      return fail("CATALOG.INVALID_INPUT","catalog.runtime_authority_binding.invalid",
          "runtime_authority_binding_ambiguous");
    runtime_authority_binding = binding.record;
  }
  auto validated = ValidateBootstrapSecurityRecords(records, path);
  if (!validated.ok()) return validated;
  if (runtime_authority_binding) {
    auto& state = validated.state;
    state.runtime_authority_binding_present = true;
    state.runtime_binding_uuid = runtime_authority_binding->binding_uuid;
    state.service_principal_uuid = runtime_authority_binding->service_principal_uuid;
    state.provider_uuid = runtime_authority_binding->provider_uuid;
    state.credential_reference_uuid = runtime_authority_binding->credential_reference_uuid;
    state.runtime_authority_generation = runtime_authority_binding->generation;
    // SEARCH_KEY: DATABASE_COMMITTED_STARTUP_AUTHORITY_MODE
    state.authority_mode = runtime_authority_binding->authority_mode;
  }
  // SEARCH_KEY: SB_LOADER_READS_CREATE_SECURITY_ROWS
  for (const auto& record : records) {
    const auto security = scratchbird::core::catalog::DecodeCatalogSecurityRecord(
        record.header.kind, record.payload);
    if (!security.ok())
      return fail("CATALOG.INVALID_INPUT", "catalog.security_record.invalid",
                  "security_binary_payload_invalid");
    const auto& r = *security.record;
    const auto text = [&](std::string_view key) {
      const auto value = r.Attribute(key);
      return value ? std::string(*value) : std::string{};
    };
    auto& state = validated.state;
    const auto object = record.header.object_uuid.value;
    switch (record.header.kind) {
      case CatalogRecordKind::user_account:
        state.committed_principals.push_back(
            {object, text("principal_name"), text("principal_kind"),
             text("credential_fingerprint")});
        break;
      case CatalogRecordKind::role_account:
        state.committed_roles.push_back({object, text("role_name")});
        break;
      case CatalogRecordKind::group_account:
        state.committed_groups.push_back({object, text("group_name")});
        break;
      case CatalogRecordKind::grant_record: {
        const auto grant_class = text("grant_class");
        if (grant_class == kAgentPrincipalBindingClass) {
          // A link, not authority: never loaded as a grant.
          state.committed_agent_principal_bindings.push_back(
              {r.Identity("target_uuid"), r.Identity("subject_uuid")});
          break;
        }
        if (grant_class == "role_membership" || grant_class == "group_membership") {
          const bool role = grant_class == "role_membership";
          state.committed_memberships.push_back(
              {object, r.Identity("member_uuid"),
               role ? r.Identity("role_uuid") : r.Identity("parent_uuid"),
               role ? std::string("role") : text("parent_kind")});
        } else {
          const auto subject = r.Identity("subject_uuid");
          if (subject.is_nil()) {
            // SEARCH_KEY: SB_SUBJECTLESS_GRANT_NOT_LOADED (owner direction
            // 2026-10-30). A grant with no subject confers nothing and is not
            // loaded. CONNECT is granted to the policy pack's PUBLIC group,
            // to which OS users and groups are mapped; without that mapping
            // every attempt is refused (SB_PUBLIC_DBA_GROUPS_FROM_POLICY_PACK).
            ++state.committed_subjectless_grants;
            break;
          }
          state.committed_grants.push_back(
              {object, subject, r.Identity("target_uuid"), text("subject_kind"),
               text("right"), text("effect")});
        }
        break;
      }
      default:
        break;
    }
  }
  // SEARCH_KEY: DATABASE_COMMITTED_AGENT_POLICY_READ
  validated.state.committed_agent_policies = std::move(committed_agent_policies);
  validated.state.committed_agent_registration_records = committed_agent_registrations;
  // The shared validator cannot prove commitment. Only the actual source
  // reader above has verified the owning inventory and bootstrap transaction.
  validated.state.committed_by_inventory = true;
  memo.Remember(path, std::move(chain), &CatalogChainMemo::Entry::security,
                std::shared_ptr<const SecurityChainResult>(std::make_shared<SecurityChainResult>(
                    SecurityChainResult{database_uuid.value, origin_uuid, validated})));
  return validated;
}

}  // namespace

DatabaseBootstrapSecurityCatalogReadResult
ReadDatabaseBootstrapSecurityCatalog(const std::string& path) {
  return ReadDatabaseBootstrapSecurityCatalog(path, {});
}

DatabaseBootstrapSecurityCatalogReadResult
ReadDatabaseBootstrapSecurityCatalog(
    const std::string& path,
    const std::shared_ptr<disk::RouteOwnershipLease>& served_owner) {
  FileDevice device;
  if (path.empty()) return ReadBootstrapSecurityCatalogFromOwnedDevice(device, path);
  const auto opened = served_owner != nullptr
      ? device.OpenServed(served_owner, path, FileOpenMode::open_existing_read_only)
      : device.Open(path, FileOpenMode::open_existing_read_only);
  if (!opened.ok()) {
    DatabaseBootstrapSecurityCatalogReadResult result;
    result.status = opened.status;
    result.diagnostic = opened.diagnostic;
    return result;
  }
  auto result = ReadBootstrapSecurityCatalogFromOwnedDevice(device, path);
  const auto closed = device.Close();
  if (result.ok() && !closed.ok()) {
    result.status = closed.status;
    result.diagnostic = closed.diagnostic;
  }
  return result;
}

DatabaseBootstrapSecurityCatalogReadResult ValidateBootstrapSecurityRecords(
    std::span<const CatalogTypedRecord> records, const std::string& path) {
  auto fail = [&](std::string code, std::string key, std::string detail = {}) {
    const auto lifecycle = LifecycleError(std::move(code), std::move(key), path,
                                          std::move(detail));
    DatabaseBootstrapSecurityCatalogReadResult result;
    result.status = lifecycle.status;
    result.diagnostic = lifecycle.diagnostic;
    return result;
  };
  auto propagate = [](Status status, DiagnosticRecord diagnostic) {
    DatabaseBootstrapSecurityCatalogReadResult result;
    result.status = status;
    result.diagnostic = std::move(diagnostic);
    return result;
  };
  const auto sysarch = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::object, kCanonicalSysarchRoleIdentity);
  if (!sysarch.ok()) return propagate(sysarch.status, sysarch.diagnostic);
  DatabaseBootstrapSecurityCatalogState state;
  std::set<std::string> principal_names;
  std::set<scratchbird::core::platform::Uuid> principal_uuids;
  std::set<scratchbird::core::platform::Uuid> membership_uuids;
  std::set<std::string> credential_salts;
  u32 sysarch_count = 0;
  u32 bootstrap_principal_count = 0;
  u32 bootstrap_membership_count = 0;
  TypedUuid membership_principal_uuid;
  u32 principal_policy_generation = 0;
  u64 principal_context_generation = 0;
  u32 membership_policy_generation = 0;
  u64 membership_context_generation = 0;
  std::optional<scratchbird::core::platform::Uuid> cohort_origin;
  // SEARCH_KEY: SB_L5_PRINCIPAL_ALWAYS_PROVISIONED. SYSARCH memberships are
  // classified after the loop, once both the owner and L5 are known.
  struct SysarchMembership {
    scratchbird::core::platform::Uuid membership_uuid, member_uuid;
    u32 policy_generation = 0;
    u64 context_generation = 0;
  };
  std::vector<SysarchMembership> sysarch_memberships;
  u32 l5_count = 0;
  scratchbird::core::platform::Uuid l5_principal_uuid{};

  // V2 native integer values must not narrow into a valid authority generation.
  using SecurityAttributes = decltype(scratchbird::core::catalog::CatalogSecurityRecord::attributes);
  const auto generation = []<typename T>(const SecurityAttributes& fields,
                                         const std::string& key) -> T {
    const auto found = fields.find(key);
    if (found == fields.end()) return 0;
    const auto* value = std::get_if<u64>(&found->second);
    return value && *value <= std::numeric_limits<T>::max() ? static_cast<T>(*value) : 0;
  };
  const auto read_u32 = [&](const auto& fields, const std::string& key) {
    return generation.operator()<u32>(fields, key);
  };
  const auto read_u64 = [&](const auto& fields, const std::string& key) {
    return generation.operator()<u64>(fields, key);
  };

  auto exact_field = [](const SecurityAttributes& fields,
                        const std::string& key,
                        scratchbird::core::catalog::CatalogSecurityRecord::AttributeValue value) {
    const auto found = fields.find(key);
    return found != fields.end() && found->second == value;
  };
  auto lower = [](std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](char ch) {
      return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    });
    return value;
  };

  for (const auto& record : records) {
    if (!scratchbird::core::catalog::IsCatalogSecurityRecordKind(record.header.kind)) continue;
    // This boundary also accepts in-memory records; do not assume their outer
    // header/identity binding was already checked by a physical row decoder.
    const auto decoded = EncodeCatalogTypedRecord(record, 0);
    if (!decoded.ok()) {
      return propagate(decoded.status, decoded.diagnostic);
    }
    if (decoded.record.header.deleted) {
      continue;
    }
    const auto security = scratchbird::core::catalog::DecodeCatalogSecurityRecord(
        decoded.record.header.kind, decoded.record.payload);
    if (!security.ok()) return fail("CATALOG.INVALID_INPUT",
        "catalog.security_record.invalid", "security_binary_payload_invalid");
    const auto origin=security.record->Identity("origin_transaction_uuid");
    if(cohort_origin && *cohort_origin!=origin)
      return fail("CATALOG.INVALID_INPUT","catalog.security_record.invalid","security_origin_cohort_mismatch");
    cohort_origin=origin;
    const auto& fields = security.record->attributes;

    if (decoded.record.header.kind == CatalogRecordKind::role_account) {
      const std::string role_code = fields.count("role_code") == 0
                                        ? std::string{}
                                        : std::string(security.record->Attribute("role_code").value_or(""));
      const auto role_uuid = security.record->Identity("role_uuid");
      const std::string role_name = fields.count("role_name") == 0
                                        ? std::string{}
                                        : std::string(security.record->Attribute("role_name").value_or(""));
      if (role_name == "ROOT_ROLE") {
        return fail(
            "SB-DB-BOOTSTRAP-SECURITY-LEGACY-ROLE-REFUSED",
            "storage.database_lifecycle.bootstrap_security_legacy_role_refused",
            role_name);
      }
      if (role_code != "ROLE_SYSARCH" &&
          role_uuid != sysarch.value.value &&
          (fields.count("authority_class") == 0 ||
           security.record->Attribute("authority_class") != "engine_owned_sysarch")) {
        continue;
      }
      ++sysarch_count;
      const auto header_uuid = decoded.record.header.object_uuid.value;
      if (header_uuid != sysarch.value.value ||
          role_uuid != sysarch.value.value ||
          role_code != "ROLE_SYSARCH" ||
          !exact_field(fields, "authority_class", "engine_owned_sysarch") ||
          !exact_field(fields, "engine_owned", true) ||
          !exact_field(fields, "identity_authority", "uuid") ||
          !exact_field(fields, "immutable", true) ||
          !exact_field(fields, "create_time_only", true) ||
          !exact_field(fields, "creator_tx", u64{1}) ||
          !exact_field(fields, "active", true) ||
          !exact_field(fields, "security_context_authority_version", u64{1}) ||
          read_u64(fields, "security_context_generation") == 0 ||
          read_u32(fields, "policy_generation") == 0) {
        return fail(
            "SB-DB-BOOTSTRAP-SECURITY-SYSARCH-PROVENANCE-INVALID",
            "storage.database_lifecycle.bootstrap_security_sysarch_provenance_invalid",
            role_code);
      }
      state.sysarch_role_uuid = decoded.record.header.object_uuid;
      state.creator_tx = read_u64(fields, "creator_tx");
      state.policy_generation = read_u32(fields, "policy_generation");
      state.security_context_generation =
          read_u64(fields, "security_context_generation");
      continue;
    }

    if (decoded.record.header.kind == CatalogRecordKind::user_account) {
      const std::string principal_name = fields.count("principal_name") == 0
                                             ? std::string{}
                                             : std::string(security.record->Attribute("principal_name").value_or(""));
      if (!principal_name.empty() &&
          !principal_names.insert(lower(principal_name)).second) {
        return fail(
            "SB-DB-BOOTSTRAP-SECURITY-PRINCIPAL-NAME-DUPLICATE",
            "storage.database_lifecycle.bootstrap_security_principal_name_duplicate",
            principal_name);
      }
      const bool bootstrap = exact_field(fields, "bootstrap_principal", true);
      if (principal_name == "ROOT" && !bootstrap) {
        return fail(
            "SB-DB-BOOTSTRAP-SECURITY-LEGACY-ROOT-REFUSED",
            "storage.database_lifecycle.bootstrap_security_legacy_root_refused",
            principal_name);
      }
      if (!bootstrap) {
        if (exact_field(fields, "authority_class", std::string(kL5AuthorityClass))) {
          ++l5_count;
          if (!exact_field(fields, "principal_kind", "service") ||
              !exact_field(fields, "kind", "service")) {
            return fail(
                "SB-DB-BOOTSTRAP-SECURITY-L5-PRINCIPAL-INVALID",
                "storage.database_lifecycle.bootstrap_security_l5_principal_invalid",
                principal_name);
          }
          l5_principal_uuid = decoded.record.header.object_uuid.value;
        }
        continue;
      }
      ++bootstrap_principal_count;
      const auto principal_uuid = security.record->Identity("principal_uuid");
      const std::string fingerprint =
          fields.count("credential_fingerprint") == 0
              ? std::string{}
              : std::string(security.record->Attribute("credential_fingerprint").value_or(""));
      const auto header_uuid = decoded.record.header.object_uuid.value;
      BootstrapCredentialFingerprintFields fingerprint_fields;
      const bool fingerprint_valid = ParseBootstrapCredentialFingerprint(
          fingerprint,
          &fingerprint_fields);
      if (!principal_uuids.insert(principal_uuid).second ||
          header_uuid != principal_uuid ||
          !IsSafeBootstrapPrincipalName(principal_name) ||
          !fingerprint_valid ||
          !credential_salts.insert(fingerprint_fields.salt_hex).second ||
          !exact_field(fields, "kind", "user") ||
          !exact_field(fields, "principal_kind", "user") ||
          !exact_field(fields, "active", true) ||
          !exact_field(fields, "security_generation", u64{1}) ||
          !exact_field(fields, "creator_tx", u64{1}) ||
          !exact_field(fields, "security_context_authority_version", u64{1}) ||
          read_u64(fields, "security_context_generation") == 0 ||
          !exact_field(fields, "identity_authority", "uuid") ||
          !exact_field(fields, "create_time_only", true) ||
          read_u32(fields, "policy_generation") == 0) {
        return fail(
            "SB-DB-BOOTSTRAP-SECURITY-PRINCIPAL-INVALID",
            "storage.database_lifecycle.bootstrap_security_principal_invalid",
            principal_name);
      }
      state.principal_uuid.kind = UuidKind::principal;
      state.principal_uuid.value = principal_uuid;
      state.principal_name = principal_name;
      state.credential_fingerprint = fingerprint;
      principal_policy_generation = read_u32(fields, "policy_generation");
      principal_context_generation = read_u64(fields, "security_context_generation");
      continue;
    }

    if (decoded.record.header.kind == CatalogRecordKind::grant_record &&
        (security.record->Identity("role_uuid") == sysarch.value.value ||
         security.record->Identity("parent_uuid") == sysarch.value.value)) {
      ++bootstrap_membership_count;
      const auto membership_uuid = security.record->Identity("membership_uuid");
      const auto member_uuid = security.record->Identity("member_uuid");
      const auto header_uuid = decoded.record.header.object_uuid.value;
      if (!membership_uuids.insert(membership_uuid).second ||
          header_uuid != membership_uuid ||
          security.record->Identity("grant_uuid") != membership_uuid ||
          !exact_field(fields, "grant_class", "role_membership") ||
          !exact_field(fields, "member_kind", "principal") ||
          security.record->Identity("parent_uuid") != sysarch.value.value ||
          !exact_field(fields, "parent_kind", "role") ||
          security.record->Identity("principal_uuid") != member_uuid ||
          security.record->Identity("role_uuid") != sysarch.value.value ||
          !exact_field(fields, "active", true) ||
          !exact_field(fields, "security_generation", u64{1}) ||
          !exact_field(fields, "creator_tx", u64{1}) ||
          !exact_field(fields, "security_context_authority_version", u64{1}) ||
          read_u64(fields, "security_context_generation") == 0 ||
          !exact_field(fields, "identity_authority", "uuid") ||
          !exact_field(fields, "create_time_only", true) ||
          read_u32(fields, "policy_generation") == 0) {
        return fail(
            "SB-DB-BOOTSTRAP-SECURITY-MEMBERSHIP-INVALID",
            "storage.database_lifecycle.bootstrap_security_membership_invalid",
            "bootstrap_membership");
      }
      sysarch_memberships.push_back({membership_uuid, member_uuid,
                                     read_u32(fields, "policy_generation"),
                                     read_u64(fields, "security_context_generation")});
    }
  }

  // The owner's membership is the bootstrap membership; L5's is the only other
  // SYSARCH membership permitted. Any other member of SYSARCH is corruption.
  if (l5_count > 1) {
    return fail("SB-DB-BOOTSTRAP-SECURITY-L5-CARDINALITY-INVALID",
                "storage.database_lifecycle.bootstrap_security_l5_cardinality_invalid",
                std::to_string(l5_count));
  }
  bootstrap_membership_count = 0;
  u32 l5_membership_count = 0;
  for (const auto& membership : sysarch_memberships) {
    if (bootstrap_principal_count == 1 &&
        membership.member_uuid == state.principal_uuid.value) {
      ++bootstrap_membership_count;
      state.membership_uuid.kind = UuidKind::object;
      state.membership_uuid.value = membership.membership_uuid;
      membership_principal_uuid.kind = UuidKind::principal;
      membership_principal_uuid.value = membership.member_uuid;
      membership_policy_generation = membership.policy_generation;
      membership_context_generation = membership.context_generation;
    } else if (l5_count == 1 && membership.member_uuid == l5_principal_uuid) {
      ++l5_membership_count;
    } else if (bootstrap_principal_count == 0 && l5_count == 0) {
      // Legacy shape with no principal row: keep the cardinality check below.
      ++bootstrap_membership_count;
    } else {
      return fail("SB-DB-BOOTSTRAP-SECURITY-MEMBERSHIP-INVALID",
                  "storage.database_lifecycle.bootstrap_security_membership_invalid",
                  "sysarch_membership_member_unknown");
    }
  }
  if (l5_count == 1 && l5_membership_count != 1) {
    return fail("SB-DB-BOOTSTRAP-SECURITY-L5-MEMBERSHIP-INVALID",
                "storage.database_lifecycle.bootstrap_security_l5_membership_invalid",
                "l5_sysarch_memberships=" + std::to_string(l5_membership_count));
  }
  if (l5_count == 1) {
    state.l5_principal_uuid.kind = UuidKind::principal;
    state.l5_principal_uuid.value = l5_principal_uuid;
  }

  if (sysarch_count != 1) {
    return fail(
        "SB-DB-BOOTSTRAP-SECURITY-SYSARCH-CARDINALITY-INVALID",
        "storage.database_lifecycle.bootstrap_security_sysarch_cardinality_invalid",
        std::to_string(sysarch_count));
  }
  if (bootstrap_principal_count == 0 && bootstrap_membership_count == 0) {
    state.present = false;
  } else if (bootstrap_principal_count != 1 ||
             bootstrap_membership_count != 1 ||
             !(state.principal_uuid.value ==
               membership_principal_uuid.value)) {
    return fail(
        "SB-DB-BOOTSTRAP-SECURITY-CARDINALITY-INVALID",
        "storage.database_lifecycle.bootstrap_security_cardinality_invalid",
        "principals=" + std::to_string(bootstrap_principal_count) +
            ";memberships=" + std::to_string(bootstrap_membership_count));
  } else {
    if (state.policy_generation != principal_policy_generation ||
        state.security_context_generation != principal_context_generation) {
      return fail("SB-DB-BOOTSTRAP-SECURITY-GENERATION-MISMATCH",
                  "storage.database_lifecycle.bootstrap_security_generation_mismatch",
                  state.principal_name);
    }
    if (state.policy_generation != membership_policy_generation ||
        state.security_context_generation != membership_context_generation) {
      return fail("SB-DB-BOOTSTRAP-SECURITY-GENERATION-MISMATCH",
                  "storage.database_lifecycle.bootstrap_security_generation_mismatch",
                  "bootstrap_membership");
    }
    state.present = true;
  }

  DatabaseBootstrapSecurityCatalogReadResult result;
  result.status = DatabaseLifecycleOkStatus();
  result.state = std::move(state);
  return result;
}

DatabaseLifecycleResult OpenDatabaseFile(const DatabaseOpenConfig& config) {
  if (config.path.empty()) {
    return LifecycleError("SB-DB-LIFECYCLE-OPEN-PATH-REQUIRED",
                          "storage.database_lifecycle.open_path_required");
  }
  static const std::set<std::string> kSecurityContextMigrationFaultPoints = {
      "", "after_copy_before_rewrite",
      "after_rewrite_sync_before_publish", "after_publish_before_ack"};
  if (!kSecurityContextMigrationFaultPoints.contains(
          config.security_context_migration_fault_injection_point)) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-CONTEXT-MIGRATION-FAULT-POINT-INVALID",
        "storage.database_lifecycle.bootstrap_security_context_migration_fault_point_invalid",
        config.path,
        config.security_context_migration_fault_injection_point);
  }
  static const std::set<std::string> kPrivateRelationLocatorFaultPoints = {
      "", "after_copy_before_temp_scan",
      "after_temp_sync_before_replace",
      "after_replace_directory_sync_before_reopen"};
  if (!kPrivateRelationLocatorFaultPoints.contains(
          config.private_relation_locator_migration_fault_injection_point)) {
    return LifecycleError(
        "SB-DB-PRIVATE-RELATION-LOCATOR-MIGRATION-FAULT-POINT-INVALID",
        "storage.database_lifecycle.private_relation_locator_migration_fault_point_invalid",
        config.path,
        config.private_relation_locator_migration_fault_injection_point);
  }

  FileDevice device;
  const auto open_mode =
      config.read_only ? FileOpenMode::open_existing_read_only : FileOpenMode::open_existing;
  const auto open = config.served_owner
      ? device.OpenServed(config.served_owner, config.path, open_mode)
      : device.Open(config.path, open_mode);
  if (!open.ok()) {
    return PropagateDiagnostic(open.status, open.diagnostic);
  }

  SerializedDatabaseHeader serialized{};
  const auto read = device.ReadAt(0, serialized.data(), serialized.size());
  if (!read.ok()) {
    return PropagateDiagnostic(read.status, read.diagnostic);
  }

  const auto parsed = ParseDatabaseHeader(serialized);
  if (!parsed.ok()) {
    return PropagateDiagnostic(parsed.status, parsed.diagnostic);
  }
  auto compatibility_class =
      ClassifyDatabaseOpenCompatibility(parsed.header, config.read_only, config.migration_plan_id);
  const std::string database_format_detail =
      "database_format=" + std::to_string(parsed.header.format_major) + "." +
      std::to_string(parsed.header.format_minor);
  if (compatibility_class == DatabaseOpenCompatibilityClass::unsupported ||
      compatibility_class == DatabaseOpenCompatibilityClass::unsupported_old ||
      compatibility_class == DatabaseOpenCompatibilityClass::unsupported_new ||
      compatibility_class == DatabaseOpenCompatibilityClass::downgrade_refused ||
      compatibility_class == DatabaseOpenCompatibilityClass::newer_than_supported_refused ||
      compatibility_class == DatabaseOpenCompatibilityClass::missing_migration_plan_refused ||
      compatibility_class == DatabaseOpenCompatibilityClass::migration_required_without_plan_refused ||
      compatibility_class == DatabaseOpenCompatibilityClass::ambiguous_identity_refused) {
    const char* code = "FORMAT.VERSION_UNSUPPORTED";
    const char* message_key = "storage.database_lifecycle.format_version_unsupported";
    if (compatibility_class == DatabaseOpenCompatibilityClass::unsupported_old) {
      code = "ENGINE.DBLC_MIGRATION_UNSUPPORTED_OLD_ARTIFACT";
      message_key = "storage.database_lifecycle.migration_unsupported_old_artifact";
    } else if (compatibility_class == DatabaseOpenCompatibilityClass::unsupported_new) {
      code = "ENGINE.DBLC_MIGRATION_UNSUPPORTED_NEW_ARTIFACT";
      message_key = "storage.database_lifecycle.migration_unsupported_new_artifact";
    } else if (compatibility_class == DatabaseOpenCompatibilityClass::downgrade_refused) {
      code = "ENGINE.DBLC_FORMAT_DOWNGRADE_REFUSED";
      message_key = "storage.database_lifecycle.format_downgrade_refused";
    } else if (compatibility_class == DatabaseOpenCompatibilityClass::newer_than_supported_refused) {
      code = "ENGINE.DBLC_FORMAT_NEWER_THAN_SUPPORTED";
      message_key = "storage.database_lifecycle.format_newer_than_supported";
    } else if (compatibility_class == DatabaseOpenCompatibilityClass::missing_migration_plan_refused) {
      code = "ENGINE.DBLC_MIGRATION_PLAN_MISSING";
      message_key = "storage.database_lifecycle.migration_plan_missing";
    } else if (compatibility_class ==
               DatabaseOpenCompatibilityClass::migration_required_without_plan_refused) {
      code = "ENGINE.DBLC_MIGRATION_REQUIRED_WITHOUT_PLAN";
      message_key = "storage.database_lifecycle.migration_required_without_plan";
    } else if (compatibility_class == DatabaseOpenCompatibilityClass::ambiguous_identity_refused) {
      code = "ENGINE.DBLC_MIGRATION_AMBIGUOUS_IDENTITY_REFUSED";
      message_key = "storage.database_lifecycle.migration_ambiguous_identity_refused";
    }
    return LifecycleError(code, message_key, config.path, database_format_detail);
  }
  if (compatibility_class == DatabaseOpenCompatibilityClass::upgrade_required && !config.read_only) {
    return LifecycleError("FORMAT.UPGRADE_REQUIRED",
                          "storage.database_lifecycle.format_upgrade_required",
                          config.path,
                          database_format_detail);
  }
  const bool cluster_authority_required =
      (parsed.header.compatibility_flags &
       scratchbird::storage::disk::DatabaseCompatibilityFlag::requires_cluster_authority) != 0 ||
      (parsed.header.feature_flags &
       scratchbird::storage::disk::DatabaseFeatureFlag::cluster_structures_present) != 0;
  if (cluster_authority_required) {
    if (!config.cluster_authority_available) {
      return LifecycleError("SB-DB-LIFECYCLE-CLUSTER-AUTHORITY-REQUIRED",
                            "storage.database_lifecycle.cluster_authority_required",
                            config.path);
    }
    return LifecycleError("SB-DB-LIFECYCLE-CLUSTER-MAPPING-UNAVAILABLE",
                          "storage.database_lifecycle.cluster_mapping_unavailable",
                          config.path);
  }
  if ((parsed.header.compatibility_flags &
       scratchbird::storage::disk::DatabaseCompatibilityFlag::requires_decryption_password) != 0 &&
      !config.decryption_available) {
    return LifecycleError("SB-DB-LIFECYCLE-DECRYPTION-REQUIRED",
                          "storage.database_lifecycle.decryption_required",
                          config.path);
  }

  const auto open_policy = LifecycleDiskPolicy(parsed.header.page_size, config.read_only, true);
  const auto open_health = CheckDiskDeviceHealth(device, open_policy);
  if (!open_health.ok()) {
    return PropagateStorageFailure(open_health.status,
                                   open_health.diagnostic,
                                   config.path,
                                   "open.health",
                                   false);
  }

  TypedUuid database_uuid;
  database_uuid.kind = UuidKind::database;
  database_uuid.value = parsed.header.database_uuid;
  DatabaseLocalPrivateSecurityLocatorInspectRequestV1 locator_request;
  locator_request.device = &device;
  locator_request.marker_bytes =
      parsed.header.database_local_private_relation_locator_marker;
  locator_request.expected_database_uuid = database_uuid;
  locator_request.page_size = parsed.header.page_size;
  locator_request.admit_exact_legacy_absence = true;
  const auto locator_inspection =
      InspectDatabaseLocalPrivateSecurityLocatorV1(locator_request);
  if (!locator_inspection.ok()) {
    return PropagateDiagnostic(locator_inspection.status,
                               locator_inspection.diagnostic);
  }
  const bool legacy_private_security_locator =
      locator_inspection.classification ==
      DatabaseLocalPrivateSecurityLocatorClassV1::exact_legacy_absence;
  if (legacy_private_security_locator && config.read_only) {
    return LifecycleError(
        "FORMAT.UPGRADE_REQUIRED",
        "storage.database_lifecycle.private_security_locator_upgrade_required",
        config.path);
  }
  const auto core_pages = ValidateCorePageHeaders(
      &device,
      parsed.header.page_size,
      open_policy,
      legacy_private_security_locator ? PageType::bootstrap_reserved
                                      : PageType::security_root);
  if (!core_pages.ok()) {
    return core_pages;
  }

  auto startup_state = ReadStartupStatePageBody(&device, parsed.header.page_size);
  if (!startup_state.ok()) {
    return PropagateDiagnostic(startup_state.status, startup_state.diagnostic);
  }
  if (!(startup_state.state.database_uuid.value == database_uuid.value)) {
    return LifecycleError("ENGINE.DBLC_MIGRATION_AMBIGUOUS_IDENTITY_REFUSED",
                          "storage.database_lifecycle.migration_ambiguous_identity_refused",
                          config.path);
  }
  const auto startup_identities = ValidateStartupPageIdentities(&device,
                                                               parsed.header.page_size,
                                                               open_policy,
                                                               database_uuid,
                                                               startup_state.state.first_filespace_uuid);
  if (!startup_identities.ok()) {
    return startup_identities;
  }
  StartupRecoveryClassification classification = ClassifyStartupStateForOpen(startup_state.state);
  startup_state.state.recovery_classification = classification;
  if (!config.read_only &&
      classification != StartupRecoveryClassification::clean_checkpoint_path &&
      classification != StartupRecoveryClassification::repaired_recovery) {
    return LifecycleError("SB-DB-LIFECYCLE-RESTRICTED-OPEN-REQUIRED",
                          "storage.database_lifecycle.restricted_open_required",
                          config.path,
                          StartupRecoveryClassificationName(classification));
  }

  std::vector<CatalogPageRow> catalog_rows;
  ResourceSeedCatalogImage resource_seed_catalog;
  PolicySeedPackCatalogImage policy_seed_catalog;
  // Read and validate the owning inventory before policy admission or dirty
  // publication. A definition's origin must match the actual committed TX1.
  LocalTransactionInventory local_transaction_inventory;
  LocalTransactionHorizons local_transaction_horizons;
  const auto read_txn_inventory = ReadTransactionInventoryPage(&device,
      parsed.header.page_size, &local_transaction_inventory, &local_transaction_horizons);
  if (!read_txn_inventory.ok()) return read_txn_inventory;
  const auto bootstrap_evidence = ValidateBootstrapLifecycleEvidence(
      startup_state.state, local_transaction_inventory, config.path);
  if (!bootstrap_evidence.ok()) return bootstrap_evidence;
  const auto policy_origin = LookupLocalTransaction(local_transaction_inventory,
      MakeLocalTransactionId(kBootstrapCatalogTransactionId));
  if (!policy_origin.ok() || !scratchbird::transaction::mga::HasCommittedInventoryOutcome(policy_origin.entry))
    return LifecycleError("SB-POLICY-PACK-CATALOG-INVALID",
        "storage.database_lifecycle.policy_pack_catalog_invalid", config.path, "creation_transaction_not_committed");
  // SEARCH_KEY: CATALOG_CHAIN_MEMO. Only a read-only open reuses or keeps
  // what it derives from the chain; a writable open always walks it.
  auto& chain_memo = SharedCatalogChainMemo();
  CatalogChainImage chain;
  std::shared_ptr<const OpenChainResult> remembered;
  if (config.read_only) {
    const auto current = chain_memo.FindCurrent(config.path, &device, parsed.header.page_size, {}, {});
    remembered = current ? current->Get(&CatalogChainMemo::Entry::open) : nullptr;
    if (remembered &&
        (remembered->database_uuid != database_uuid.value ||
         remembered->filespace_uuid != startup_state.state.first_filespace_uuid.value ||
         remembered->origin_transaction_uuid != policy_origin.entry.identity.transaction_uuid.value ||
         remembered->migration_plan_id != config.migration_plan_id))
      remembered.reset();
  }
  const auto seed_expectation_unmet = [&](bool seed_catalog_present) {
    const bool seed_expectation_present =
        !config.expected_resource_seed_pack_name.empty() ||
        !config.expected_resource_seed_pack_version.empty() ||
        !config.expected_resource_seed_pack_content_hash.empty();
    return seed_expectation_present && !seed_catalog_present;
  };
  bool seed_catalog_present = false;
  DatabaseCatalogSummaryResult catalog_summary;
  if (remembered) {
    seed_catalog_present = remembered->seed_catalog_present;
    if (seed_expectation_unmet(seed_catalog_present)) {
      return LifecycleError("SB_RESOURCE_SEED_MISSING",
                            "storage.database_lifecycle.resource_seed_pack_required",
                            config.path);
    }
    resource_seed_catalog = remembered->resource_seed_catalog;
    policy_seed_catalog = remembered->policy_seed_catalog;
    catalog_summary = remembered->catalog_summary;
  } else {
  const auto read_catalog_rows = ReadCatalogPageRows(&device, parsed.header.page_size, &catalog_rows,
      {}, {}, config.read_only ? &chain : nullptr);
  if (read_catalog_rows.ok()) {
    const auto catalog_migration =
        ValidateCatalogMigrationEvidence(catalog_rows,
                                         database_uuid,
                                         startup_state.state.first_filespace_uuid,
                                         config.migration_plan_id,
                                         config.path);
    if (!catalog_migration.ok()) {
      return catalog_migration;
    }
    auto resources = BuildResourceImageFromCatalogRows(catalog_rows);
    if (!resources) {
      return LifecycleError("SB-CATALOG-RECORD-CODEC-FIELDS-MISSING",
          "catalog.record_codec.fields_missing",config.path,"resource_binary_catalog_image_invalid");
    }
    resource_seed_catalog = std::move(*resources);
    policy_seed_catalog = BuildPolicyImageFromCatalogRows(catalog_rows,
        policy_origin.entry.identity.transaction_uuid);
  } else {
    return read_catalog_rows;
  }
  // Bind every security definition to actual committed construction evidence
  // before either an authorized legacy-context upgrade or activation effects.
  std::vector<CatalogTypedRecord> bootstrap_records;
  for (const auto& row:catalog_rows) {
    if(row.kind!=CatalogPageRowKind::typed_catalog_record)continue;
    auto decoded=DecodeCatalogTypedRecord(row);
    if(!decoded.ok())return PropagateDiagnostic(decoded.status,decoded.diagnostic);
    if(!scratchbird::core::catalog::IsCatalogSecurityRecordKind(decoded.record.header.kind))continue;
    const auto security=scratchbird::core::catalog::DecodeCatalogSecurityRecordView(
        decoded.record.header.kind,decoded.record.payload);
    if(!security.ok() || security.record->Unsigned("creator_tx")!=kBootstrapCatalogTransactionId ||
        security.record->Identity("origin_transaction_uuid")!=policy_origin.entry.identity.transaction_uuid.value)
      return LifecycleError("CATALOG.INVALID_INPUT","catalog.security_record.invalid",
          config.path,"security_origin_not_committed_bootstrap");
    bootstrap_records.push_back(std::move(decoded.record));
  }
  u64 security_context_generation = 0;
  const auto security_context_authority =
      InspectBootstrapSecurityContextAuthority(
          catalog_rows, &security_context_generation);
  if (security_context_authority ==
      BootstrapSecurityContextAuthorityClass::invalid) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-CONTEXT-AUTHORITY-INVALID",
        "storage.database_lifecycle.bootstrap_security_context_authority_invalid",
        config.path);
  }
  if (security_context_authority ==
      BootstrapSecurityContextAuthorityClass::legacy_missing) {
    if (config.read_only) {
      return LifecycleError(
          "FORMAT.UPGRADE_REQUIRED",
          "storage.database_lifecycle.bootstrap_security_context_migration_required",
          config.path);
    }
    const auto migrated =
        MigrateBootstrapSecurityContextAuthority(config, &device);
    if (!migrated.ok()) return migrated;
    DatabaseOpenConfig reopened = config;
    reopened.security_context_migration_fault_injection_point.clear();
    return OpenDatabaseFile(reopened);
  }
  if (security_context_generation == 0) {
    return LifecycleError(
        "SB-DB-BOOTSTRAP-SECURITY-CONTEXT-AUTHORITY-INVALID",
        "storage.database_lifecycle.bootstrap_security_context_authority_invalid",
        config.path, "generation_zero");
  }
  // Migration classification alone is not bootstrap security validation.
  // Check the same complete semantics as the security reader before locator
  // migration, dirty marking or activation effects. Inventory finality is
  // still established separately below, never by this in-memory validation.
  const auto bootstrap_security = ValidateBootstrapSecurityRecords(bootstrap_records, config.path);
  if (!bootstrap_security.ok())
    return PropagateDiagnostic(bootstrap_security.status, bootstrap_security.diagnostic);
  if (legacy_private_security_locator) {
    const auto migrated_locator =
        MigrateDatabaseLocalPrivateSecurityLocator(
            config,
            &device,
            database_uuid,
            parsed.header.page_size,
            security_context_generation);
    if (!migrated_locator.ok()) return migrated_locator;
    return OpenDatabaseFile(config);
  }
  const auto filespace_manifest = ValidateFilespaceCatalogManifest(catalog_rows,
                                                                  database_uuid,
                                                                  startup_state.state.first_filespace_uuid,
                                                                  parsed.header.page_size,
                                                                  config.path);
  if (!filespace_manifest.ok()) {
    return filespace_manifest;
  }
  seed_catalog_present =
      resource_seed_catalog.active ||
      resource_seed_catalog.minimal_bootstrap ||
      !resource_seed_catalog.artifacts.empty() ||
      !resource_seed_catalog.seed_pack_name.empty() ||
      !resource_seed_catalog.content_hash.empty();
  if (seed_expectation_unmet(seed_catalog_present)) {
    return LifecycleError("SB_RESOURCE_SEED_MISSING",
                          "storage.database_lifecycle.resource_seed_pack_required",
                          config.path);
  }
  if (seed_catalog_present) {
    auto resource_seed_validation =
        ValidateResourceSeedCatalogImage(resource_seed_catalog,
                                         resource_seed_catalog.minimal_bootstrap);
    if (!resource_seed_validation.ok()) {
      return PropagateDiagnostic(resource_seed_validation.status, resource_seed_validation.diagnostic);
    }
    // Admission also constructs immutable, node-owned derived resource tables.
    // Keep that admitted image, not the deserialized pre-validation snapshot.
    resource_seed_catalog = std::move(resource_seed_validation.image);
  }
  const auto policy_seed_validation =
      ValidatePolicySeedCatalogImage(policy_seed_catalog, config.path);
  if (!policy_seed_validation.ok()) {
    return policy_seed_validation;
  }
  catalog_summary = BuildTypedCatalogSummary(catalog_rows);
  if (!catalog_summary.ok()) {
    return PropagateDiagnostic(catalog_summary.status, catalog_summary.diagnostic);
  }
  }
  std::string seed_pack_mismatch_detail;
  if (ResourceSeedPackMismatch(resource_seed_catalog, config, &seed_pack_mismatch_detail)) {
    if (!config.read_only) {
      return LifecycleError("FORMAT.UPGRADE_REQUIRED",
                            "storage.database_lifecycle.seed_pack_upgrade_required",
                            config.path,
                            seed_pack_mismatch_detail);
    }
    compatibility_class = DatabaseOpenCompatibilityClass::read_only_compatible;
  }

  const auto dirty_manifest =
      ClassifyDirtyManifestSidecarForOpen(config.path, startup_state.state);
  if (!dirty_manifest.ok()) {
    return PropagateDiagnostic(dirty_manifest.status, dirty_manifest.diagnostic);
  }

  const bool stale_owner_evidence_present =
      startup_state.state.startup_dirty && !startup_state.state.owner_token.empty();
  if (!config.read_only) {
    const u64 dirty_mark_unix_epoch_millis = CurrentUnixEpochMillis();
    startup_state.state = MarkStartupDirty(startup_state.state,
                                           std::string("owner:") + config.path,
                                           classification);
    if (stale_owner_evidence_present) {
      startup_state.state.completed_phases.push_back("open.stale_owner_evidence_classified");
    }
    startup_state.state = RecordStartupLifecycleEvidence(
        std::move(startup_state.state),
        StartupLifecycleDurablePhase::open_dirty_marked,
        0,
        dirty_mark_unix_epoch_millis,
        StartupLifecycleEvidenceFlag::startup_owner_token_persisted);
    const auto dirty_mark = WriteStartupStatePageBody(&device, startup_state.state);
    if (!dirty_mark.ok()) {
      return PropagateDiagnostic(dirty_mark.status, dirty_mark.diagnostic);
    }
  }

  if (startup_state.state.first_open_activation_local_transaction_id != 0) {
    if (!StartupLifecycleEvidencePresent(startup_state.state,
                                         StartupLifecycleEvidenceFlag::first_open_tx2_committed)) {
      return LifecycleError("SB-DB-LIFECYCLE-ACTIVATION-EVIDENCE-MISSING",
                            "storage.database_lifecycle.activation_evidence_missing",
                            config.path,
                            "first_open_tx2_committed");
    }
    const auto activation_evidence = ValidateCommittedLifecycleTransaction(
        local_transaction_inventory,
        startup_state.state.first_open_activation_local_transaction_id,
        config.path,
        "SB-DB-LIFECYCLE-ACTIVATION-TXN-MISSING",
        "SB-DB-LIFECYCLE-ACTIVATION-TXN-INVALID-STATE");
    if (!activation_evidence.ok()) {
      return activation_evidence;
    }
  }
  if (startup_state.state.clean_shutdown_local_transaction_id != 0) {
    if (!StartupLifecycleEvidencePresent(startup_state.state,
                                         StartupLifecycleEvidenceFlag::clean_shutdown_tx_committed)) {
      return LifecycleError("SB-DB-LIFECYCLE-SHUTDOWN-EVIDENCE-MISSING",
                            "storage.database_lifecycle.shutdown_evidence_missing",
                            config.path,
                            "clean_shutdown_tx_committed");
    }
    const auto clean_shutdown_evidence = ValidateCommittedLifecycleTransaction(
        local_transaction_inventory,
        startup_state.state.clean_shutdown_local_transaction_id,
        config.path,
        "SB-DB-LIFECYCLE-SHUTDOWN-TXN-MISSING",
        "SB-DB-LIFECYCLE-SHUTDOWN-TXN-INVALID-STATE");
    if (!clean_shutdown_evidence.ok()) {
      return clean_shutdown_evidence;
    }
  }

  bool transaction_recovery_changed_inventory = false;
  bool transaction_recovery_requires_write_fence = false;
  bool first_open_activation_was_required = false;
  if (config.read_only) {
    const auto recovery_classification = ClassifyLocalTransactionInventoryForRecovery(local_transaction_inventory);
    if (!recovery_classification.ok()) {
      return PropagateDiagnostic(recovery_classification.status, recovery_classification.diagnostic);
    }
    transaction_recovery_requires_write_fence = recovery_classification.write_admission_must_remain_fenced;
  } else {
    const auto recovery = ApplyLocalTransactionInventoryRecovery(local_transaction_inventory, CurrentUnixEpochMillis());
    if (!recovery.ok()) {
      return PropagateDiagnostic(recovery.status, recovery.diagnostic);
    }
    transaction_recovery_changed_inventory = recovery.inventory_changed;
    transaction_recovery_requires_write_fence = recovery.write_admission_must_remain_fenced;
    local_transaction_inventory = recovery.recovered_inventory;
    const auto recovered_horizons = ComputeLocalTransactionHorizons(local_transaction_inventory);
    if (!recovered_horizons.ok()) {
      return PropagateDiagnostic(recovered_horizons.status, recovered_horizons.diagnostic);
    }
    local_transaction_horizons = recovered_horizons.horizons;
    if (transaction_recovery_requires_write_fence) {
      return LifecycleError("SB-MGA-RECOVERY-WRITE-FENCE-REQUIRED",
                            "transaction.recovery.write_fence_required",
                            config.path);
    }
    if (transaction_recovery_changed_inventory) {
      const auto write_recovered_inventory =
          WriteTransactionInventoryPage(&device, parsed.header.page_size, local_transaction_inventory);
      if (!write_recovered_inventory.ok()) {
        return write_recovered_inventory;
      }
    }
    const auto dirty_manifest_evidence =
        PersistDirtyManifestRecoveryEvidenceForOpen(config.path, dirty_manifest);
    if (!dirty_manifest_evidence.ok()) {
      return dirty_manifest_evidence;
    }
    scratchbird::core::platform::MaybeCrashAtWholeStoreRealDmlBoundary(
        "recovery_cleanup");
    first_open_activation_was_required =
        startup_state.state.first_open_activation_local_transaction_id == 0;
    const auto activation = EnsureFirstOpenActivationTransaction(&device,
                                                                parsed.header.page_size,
                                                                &startup_state.state,
                                                                &local_transaction_inventory,
                                                                &local_transaction_horizons,
                                                                config.path,
                                                                config.suppress_background_agents);
    if (!activation.ok()) {
      return activation;
    }
  }

  if (config.ipar_fault_injection_point == "restart_classification") {
    return LifecycleError(
        "SB-IPAR-P7-06-RESTART-CLASSIFICATION-INJECTED",
        "storage.database_lifecycle.ipar_fault.restart_classification",
        config.path,
        "authority=durable_mga_transaction_inventory;startup_classification=" +
            std::string(StartupRecoveryClassificationName(classification)) +
            ";transaction_inventory_recovery=" +
            (config.read_only ? "classified" : "applied_or_clean"));
  }

  if (!config.read_only) {
    startup_state.state.write_admission_fenced = false;
    startup_state.state.config_authority_loaded = true;
    startup_state.state.security_authority_loaded = true;
    startup_state.state.i18n_authority_loaded = true;
    startup_state.state.completed_phases.push_back("open.transaction_inventory_reconciled");
    if (transaction_recovery_changed_inventory) {
      startup_state.state.completed_phases.push_back("open.transaction_inventory_recovery_applied");
    }
    if (dirty_manifest.manifest_present) {
      startup_state.state.completed_phases.push_back("open.dirty_manifest_classified");
      if (dirty_manifest.recovery_evidence_required) {
        startup_state.state.completed_phases.push_back("open.dirty_manifest_recovery_evidence_persisted");
      }
    } else if (classification == StartupRecoveryClassification::repaired_recovery) {
      startup_state.state.completed_phases.push_back("open.dirty_manifest_absent_rebuild_by_scan");
    }
    startup_state.state.completed_phases.push_back("open.first_filespace_manifest_validated");
    startup_state.state.completed_phases.push_back("open.catalog_root_loaded");
    startup_state.state.completed_phases.push_back("open.config_security_i18n_loaded");
    startup_state.state.completed_phases.push_back("open.write_admission_fence_cleared");
    const auto cache_preload = RecordPageCachePreloadEvidence(&device,
                                                              parsed.header.page_size,
                                                              &startup_state.state,
                                                              database_uuid,
                                                              config.path);
    if (!cache_preload.ok()) {
      return cache_preload;
    }
    const u64 activation_local_transaction_id =
        first_open_activation_was_required
            ? startup_state.state.first_open_activation_local_transaction_id
            : 0;
    startup_state.state = RecordStartupLifecycleEvidence(
        std::move(startup_state.state),
        StartupLifecycleDurablePhase::open_ready,
        activation_local_transaction_id,
        CurrentUnixEpochMillis(),
        StartupLifecycleEvidenceFlag::authorities_ready |
            StartupLifecycleEvidenceFlag::first_open_tx2_committed |
            StartupLifecycleEvidenceFlag::cache_preload_completed);
    const auto fence_clear = WriteStartupStatePageBody(&device, startup_state.state);
    if (!fence_clear.ok()) {
      return PropagateDiagnostic(fence_clear.status, fence_clear.diagnostic);
    }
  }

  const auto close = device.Close();
  if (!close.ok()) {
    return PropagateDiagnostic(close.status, close.diagnostic);
  }

  if (config.read_only && !remembered && chain.complete) {
    auto derived = std::make_shared<OpenChainResult>();
    derived->manager = chain.manager;
    derived->database_uuid = database_uuid.value;
    derived->filespace_uuid = startup_state.state.first_filespace_uuid.value;
    derived->origin_transaction_uuid = policy_origin.entry.identity.transaction_uuid.value;
    derived->migration_plan_id = config.migration_plan_id;
    derived->seed_catalog_present = seed_catalog_present;
    derived->resource_seed_catalog = resource_seed_catalog;
    derived->policy_seed_catalog = policy_seed_catalog;
    derived->catalog_summary = catalog_summary;
    // Charged before it is kept; a refused admission leaves it unremembered.
    derived->charged_bytes = sizeof(OpenChainResult) +
        scratchbird::core::resources::ResourceSeedCatalogImageRetainedBytes(
            derived->resource_seed_catalog);
    auto charge = derived->manager->allocator()->ReserveCapacity(
        derived->charged_bytes,
        MemoryTag{Subsystem::storage_disk,
                  "catalog_chain_memo_open_result",
                  MemoryCategory::catalog_bootstrap,
                  MemoryLifetime::database,
                  "storage.database.lifecycle",
                  "open"});
    if (charge.ok()) {
      derived->charge = std::move(charge.reservation);
      chain_memo.Remember(config.path, std::move(chain), &CatalogChainMemo::Entry::open,
                          std::shared_ptr<const OpenChainResult>(std::move(derived)));
    }
  }

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  result.state = MakeState(config.path,
                           parsed.header,
                           database_uuid,
                           startup_state.state.first_filespace_uuid,
                           DatabaseLifecyclePhase::opened,
                           config.cluster_authority_available,
                           config.decryption_available,
                           config.read_only,
                           open_health.snapshot,
                           std::move(resource_seed_catalog),
                           policy_seed_catalog,
                           catalog_summary,
                           local_transaction_inventory,
                           local_transaction_horizons,
                           startup_state.state,
                           compatibility_class);
  return result;
}

DatabaseLifecycleResult EnterDatabaseMaintenanceMode(const DatabaseLifecycleOperationConfig& config) {
  auto classified = ClassifyReadOnlyLifecycle(ReadOnlyLifecycleOpenConfig(config),
                                              DatabaseLifecyclePhase::maintenance);
  if (!classified.ok() || !config.write_evidence) {
    return classified;
  }
  return RecordStartupEvidence(config,
                               DatabaseLifecyclePhase::maintenance,
                               StartupLifecycleDurablePhase::maintenance_entered,
                               StartupLifecycleEvidenceFlag::maintenance_evidence_recorded,
                               true,
                               false,
                               StartupRecoveryClassification::fence_writes_until_safe,
                               "maintenance.entered");
}

DatabaseLifecycleResult ExitDatabaseMaintenanceMode(const DatabaseLifecycleOperationConfig& config) {
  auto classified = ClassifyReadOnlyLifecycle(ReadOnlyLifecycleOpenConfig(config),
                                              DatabaseLifecyclePhase::maintenance);
  if (!classified.ok() || !config.write_evidence) {
    return classified;
  }
  if (classified.state.startup_state.startup_dirty) {
    return DblcLifecycleError("ENGINE.DBLC_REPAIR_REFUSED",
                              "storage.database_lifecycle.maintenance_exit_requires_clean_startup",
                              config.path,
                              "startup_dirty");
  }
  return RecordStartupEvidence(config,
                               DatabaseLifecyclePhase::opened,
                               StartupLifecycleDurablePhase::maintenance_exited,
                               StartupLifecycleEvidenceFlag::maintenance_evidence_recorded,
                               false,
                               true,
                               StartupRecoveryClassification::clean_checkpoint_path,
                               "maintenance.exited");
}

DatabaseLifecycleResult EnterDatabaseRestrictedOpenMode(const DatabaseLifecycleOperationConfig& config) {
  auto classified = ClassifyReadOnlyLifecycle(ReadOnlyLifecycleOpenConfig(config),
                                              DatabaseLifecyclePhase::restricted_open);
  if (!classified.ok() || !config.write_evidence) {
    return classified;
  }
  return RecordStartupEvidence(config,
                               DatabaseLifecyclePhase::restricted_open,
                               StartupLifecycleDurablePhase::restricted_open_entered,
                               StartupLifecycleEvidenceFlag::restricted_open_evidence_recorded,
                               true,
                               false,
                               StartupRecoveryClassification::restricted_open_required,
                               "restricted_open.entered");
}

DatabaseLifecycleResult ExitDatabaseRestrictedOpenMode(const DatabaseLifecycleOperationConfig& config) {
  auto classified = ClassifyReadOnlyLifecycle(ReadOnlyLifecycleOpenConfig(config),
                                              DatabaseLifecyclePhase::restricted_open);
  if (!classified.ok() || !config.write_evidence) {
    return classified;
  }
  if (classified.state.startup_state.startup_dirty) {
    return DblcLifecycleError("ENGINE.DBLC_REPAIR_REFUSED",
                              "storage.database_lifecycle.restricted_exit_requires_clean_startup",
                              config.path,
                              "startup_dirty");
  }
  return RecordStartupEvidence(config,
                               DatabaseLifecyclePhase::opened,
                               StartupLifecycleDurablePhase::restricted_open_exited,
                               StartupLifecycleEvidenceFlag::restricted_open_evidence_recorded,
                               false,
                               true,
                               StartupRecoveryClassification::clean_checkpoint_path,
                               "restricted_open.exited");
}

DatabaseLifecycleResult InspectDatabaseLifecycle(const DatabaseLifecycleOperationConfig& config) {
  return ClassifyReadOnlyLifecycle(ReadOnlyLifecycleOpenConfig(config),
                                   DatabaseLifecyclePhase::inspected);
}

DatabaseLifecycleResult VerifyDatabaseLifecycle(const DatabaseLifecycleOperationConfig& config) {
  auto verified = ClassifyReadOnlyLifecycle(ReadOnlyLifecycleOpenConfig(config),
                                            DatabaseLifecyclePhase::verified);
  if (!verified.ok() || !config.write_evidence) {
    return verified;
  }
  return RecordStartupEvidence(config,
                               DatabaseLifecyclePhase::verified,
                               StartupLifecycleDurablePhase::verify_completed,
                               StartupLifecycleEvidenceFlag::verify_evidence_recorded,
                               verified.state.startup_state.write_admission_fenced,
                               false,
                               verified.state.startup_state.recovery_classification,
                               "verify.completed");
}

DatabaseLifecycleResult RepairDatabaseLifecycle(const DatabaseLifecycleRepairConfig& config) {
  auto verified = ClassifyReadOnlyLifecycle(ReadOnlyRepairOpenConfig(config),
                                            DatabaseLifecyclePhase::verified);
  if (!verified.ok()) {
    if (verified.diagnostic.diagnostic_code.find("CLUSTER") != std::string::npos) {
      return DblcLifecycleError("ENGINE.DBLC_STANDALONE_CLUSTER_FAIL_CLOSED",
                                "storage.database_lifecycle.standalone_cluster_fail_closed",
                                config.path,
                                verified.diagnostic.diagnostic_code);
    }
    return DblcLifecycleError("ENGINE.DBLC_REPAIR_REFUSED",
                              "storage.database_lifecycle.repair_refused",
                              config.path,
                              verified.diagnostic.diagnostic_code.empty()
                                  ? "verify_failed"
                                  : verified.diagnostic.diagnostic_code);
  }
  if (!config.repair_admission_proven || !config.allow_mutation) {
    return DblcLifecycleError("ENGINE.DBLC_REPAIR_REFUSED",
                              "storage.database_lifecycle.repair_refused",
                              config.path,
                              "repair_requires_restricted_or_maintenance_admission_and_mutation_authority");
  }
  const bool identity_matches =
      ExpectedIdentityMatches(verified.state,
                              config.expected_database_uuid,
                              config.expected_filespace_uuid) ||
      config.engine_read_identity_proof;
  if (!identity_matches) {
    return DblcLifecycleError("ENGINE.DBLC_REPAIR_REFUSED",
                              "storage.database_lifecycle.repair_refused",
                              config.path,
                              "repair_requires_exact_database_and_filespace_uuid_proof");
  }
  if (config.repair_plan_id != "clear_verified_write_fence" &&
      config.repair_plan_id != "record_verified_repair_evidence") {
    return DblcLifecycleError("ENGINE.DBLC_REPAIR_REFUSED",
                              "storage.database_lifecycle.repair_refused",
                              config.path,
                              "unsupported_or_missing_repair_plan_id");
  }

  DatabaseLifecycleOperationConfig operation_config;
  operation_config.path = config.path;
  operation_config.cluster_authority_available = config.cluster_authority_available;
  operation_config.decryption_available = config.decryption_available;
  operation_config.operation_uuid = config.operation_uuid;
  operation_config.actor_uuid = config.actor_uuid;
  operation_config.write_evidence = true;
  const bool clear_write_fence = config.repair_plan_id == "clear_verified_write_fence";
  return RecordStartupEvidence(operation_config,
                               DatabaseLifecyclePhase::repaired,
                               StartupLifecycleDurablePhase::repair_completed,
                               StartupLifecycleEvidenceFlag::repair_evidence_recorded,
                               clear_write_fence ? false : verified.state.startup_state.write_admission_fenced,
                               clear_write_fence,
                               clear_write_fence
                                   ? StartupRecoveryClassification::clean_checkpoint_path
                                   : verified.state.startup_state.recovery_classification,
                               std::string("repair.") + config.repair_plan_id);
}

DatabaseLifecycleResult DropDatabaseLifecycle(const DatabaseDropConfig& config) {
  auto unsafe = [&](std::string detail) {
    return DblcLifecycleError("ENGINE.DBLC_DROP_UNSAFE",
                              "storage.database_lifecycle.drop_unsafe",
                              config.path,
                              std::move(detail));
  };
  if (config.path.empty()) {
    return unsafe("drop_path_required");
  }
  const bool logical = config.drop_mode == "logical" || config.drop_mode == "logical_preserve";
  const bool quarantine = config.drop_mode == "quarantine";
  const bool physical_delete = config.drop_mode == "physical_delete";
  if (!logical && !quarantine && !physical_delete) {
    return unsafe("unsupported_drop_mode");
  }
  if (!config.drop_safety_preconditions ||
      !config.session_drain_complete ||
      !config.ownership_release_verified ||
      !config.retention_policy_satisfied ||
      !config.backup_coverage_verified ||
      !config.legal_hold_clear) {
    return unsafe("drop_requires_drain_ownership_retention_backup_and_legal_hold_proof");
  }
  if (quarantine && !config.allow_quarantine) {
    return unsafe("drop_quarantine_requires_explicit_policy");
  }
  if (physical_delete && !config.allow_physical_delete) {
    return unsafe("drop_physical_delete_requires_explicit_policy");
  }

  FileDevice device;
  const auto open = device.Open(config.path, FileOpenMode::open_existing);
  if (!open.ok()) {
    return PropagateDiagnostic(open.status, open.diagnostic);
  }

  SerializedDatabaseHeader serialized{};
  const auto read_header = device.ReadAt(0, serialized.data(), serialized.size());
  if (!read_header.ok()) {
    return PropagateDiagnostic(read_header.status, read_header.diagnostic);
  }
  const auto parsed_header = ParseDatabaseHeader(serialized);
  if (!parsed_header.ok()) {
    return PropagateDiagnostic(parsed_header.status, parsed_header.diagnostic);
  }

  auto startup_state = ReadStartupStatePageBody(&device, parsed_header.header.page_size);
  if (!startup_state.ok()) {
    return PropagateDiagnostic(startup_state.status, startup_state.diagnostic);
  }
  if (!startup_state.state.clean_shutdown || startup_state.state.startup_dirty) {
    return unsafe("drop_requires_clean_shutdown_final_transaction");
  }
  if (!config.expected_database_uuid.empty() &&
      config.expected_database_uuid != TypedUuidBytes(startup_state.state.database_uuid)) {
    return unsafe("drop_database_uuid_proof_mismatch");
  }
  if (!config.expected_filespace_uuid.empty() &&
      config.expected_filespace_uuid != TypedUuidBytes(startup_state.state.first_filespace_uuid)) {
    return unsafe("drop_filespace_uuid_proof_mismatch");
  }

  TypedUuid database_uuid;
  database_uuid.kind = UuidKind::database;
  database_uuid.value = parsed_header.header.database_uuid;
  const auto startup_identities = ValidateStartupPageIdentities(
      &device,
      parsed_header.header.page_size,
      LifecycleDiskPolicy(parsed_header.header.page_size, false, true),
      database_uuid,
      startup_state.state.first_filespace_uuid);
  if (!startup_identities.ok()) {
    return startup_identities;
  }

  std::vector<CatalogPageRow> catalog_rows;
  const auto read_catalog_rows =
      ReadCatalogPageRows(&device, parsed_header.header.page_size, &catalog_rows);
  if (!read_catalog_rows.ok()) {
    return read_catalog_rows;
  }
  const auto filespace_manifest = ValidateFilespaceCatalogManifest(catalog_rows,
                                                                  database_uuid,
                                                                  startup_state.state.first_filespace_uuid,
                                                                  parsed_header.header.page_size,
                                                                  config.path);
  if (!filespace_manifest.ok()) {
    return filespace_manifest;
  }

  LocalTransactionInventory local_transaction_inventory;
  LocalTransactionHorizons local_transaction_horizons;
  const auto read_txn_inventory = ReadTransactionInventoryPage(&device,
                                                              parsed_header.header.page_size,
                                                              &local_transaction_inventory,
                                                              &local_transaction_horizons);
  if (!read_txn_inventory.ok()) {
    return read_txn_inventory;
  }
  const auto bootstrap_evidence =
      ValidateBootstrapLifecycleEvidence(startup_state.state,
                                         local_transaction_inventory,
                                         config.path);
  if (!bootstrap_evidence.ok()) {
    return bootstrap_evidence;
  }
  if (startup_state.state.clean_shutdown_local_transaction_id == 0 ||
      !StartupLifecycleEvidencePresent(startup_state.state,
                                       StartupLifecycleEvidenceFlag::clean_shutdown_tx_committed)) {
    return unsafe("drop_requires_clean_shutdown_transaction_evidence");
  }
  const auto clean_shutdown_evidence = ValidateCommittedLifecycleTransaction(
      local_transaction_inventory,
      startup_state.state.clean_shutdown_local_transaction_id,
      config.path,
      "SB-DB-LIFECYCLE-SHUTDOWN-TXN-MISSING",
      "SB-DB-LIFECYCLE-SHUTDOWN-TXN-INVALID-STATE");
  if (!clean_shutdown_evidence.ok()) {
    return clean_shutdown_evidence;
  }

  u64 committed_local_transaction_id = 0;
  const u64 drop_unix_epoch_millis = CurrentUnixEpochMillis();
  const auto committed = CommitLifecycleTransaction(
      &device,
      parsed_header.header.page_size,
      &local_transaction_inventory,
      &local_transaction_horizons,
      drop_unix_epoch_millis,
      0,
      config.path,
      "SB-DB-LIFECYCLE-DROP-TX-ID-INVALID",
      "storage.database_lifecycle.drop_transaction_id_invalid",
      &committed_local_transaction_id);
  if (!committed.ok()) {
    return committed;
  }

  startup_state.state.write_admission_fenced = true;
  startup_state.state.completed_phases.push_back("drop.safety_preconditions_verified");
  startup_state.state.completed_phases.push_back("drop.filespace_manifest_validated");
  startup_state.state.completed_phases.push_back("drop.evidence_recorded");
  startup_state.state = RecordStartupLifecycleEvidence(
      std::move(startup_state.state),
      StartupLifecycleDurablePhase::drop_evidence_recorded,
      committed_local_transaction_id,
      drop_unix_epoch_millis,
      StartupLifecycleEvidenceFlag::drop_evidence_recorded);
  const auto written = WriteStartupStatePageBody(&device, startup_state.state);
  if (!written.ok()) {
    return PropagateDiagnostic(written.status, written.diagnostic);
  }
  const auto sync = device.Sync();
  if (!sync.ok()) {
    return PropagateDiagnostic(sync.status, sync.diagnostic);
  }
  const auto close = device.Close();
  if (!close.ok()) {
    return PropagateDiagnostic(close.status, close.diagnostic);
  }

  const auto evidence_path = std::filesystem::path(config.path + ".sb.drop_evidence");
  {
    std::ofstream evidence(evidence_path, std::ios::binary | std::ios::trunc);
    if (!evidence) {
      return unsafe("drop_evidence_sidecar_write_failed");
    }
    const auto bytes = EncodeNativeDropEvidence({
        database_uuid.value, startup_state.state.first_filespace_uuid.value,
        config.operation_uuid, config.actor_uuid, committed_local_transaction_id,
        static_cast<std::uint8_t>(logical ? 1 : quarantine ? 2 : 3)});
    evidence.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    evidence.flush();
    if (!evidence) {
      return unsafe("drop_evidence_sidecar_flush_failed");
    }
  }

  // A local filename component, not an identity representation. The drop
  // transaction was allocated durably by this database's MGA inventory.
  const auto token = std::to_string(committed_local_transaction_id);
  auto move_sidecar = [&](const std::string& suffix, const std::filesystem::path& destination_base) -> bool {
    const auto source = std::filesystem::path(config.path + suffix);
    if (!std::filesystem::exists(source)) return true;
    std::error_code ec;
    std::filesystem::rename(source, destination_base.string() + suffix, ec);
    return !ec;
  };
  auto remove_sidecar = [&](const std::string& suffix) -> bool {
    const auto source = std::filesystem::path(config.path + suffix);
    if (!std::filesystem::exists(source)) return true;
    std::error_code ec;
    std::filesystem::remove(source, ec);
    return !ec;
  };

  DatabaseLifecycleResult result;
  result.status = DatabaseLifecycleOkStatus();
  result.state.path = config.path;
  result.state.header = parsed_header.header;
  result.state.database_uuid = database_uuid;
  result.state.filespace_uuid = startup_state.state.first_filespace_uuid;
  result.state.phase = quarantine ? DatabaseLifecyclePhase::quarantined
                                  : DatabaseLifecyclePhase::dropped;
  result.state.database_open_compatibility_class = DatabaseOpenCompatibilityClass::current;
  result.state.local_transaction_inventory = std::move(local_transaction_inventory);
  result.state.local_transaction_horizons = local_transaction_horizons;
  result.state.local_transaction_inventory_present = true;
  result.state.startup_state = std::move(startup_state.state);
  result.state.startup_state_present = true;
  result.state.write_admission_fenced = true;
  result.state.startup_recovery_classification =
      StartupRecoveryClassificationName(result.state.startup_state.recovery_classification);

  if (quarantine) {
    const auto quarantine_path = std::filesystem::path(config.path + ".sb.quarantine." + token);
    std::error_code ec;
    if (std::filesystem::exists(quarantine_path, ec) || ec) {
      return unsafe("drop_quarantine_destination_exists_or_unavailable");
    }
    std::filesystem::rename(config.path, quarantine_path, ec);
    if (ec) {
      return unsafe("drop_quarantine_rename_failed");
    }
    if (!move_sidecar(".sb.crud_events", quarantine_path) ||
        !move_sidecar(".sb.api_events", quarantine_path) ||
        !move_sidecar(".sb.local_password_auth", quarantine_path) ||
        !move_sidecar(".sb.txn_publish", quarantine_path) ||
        !move_sidecar(".sb.txn_publish.tmp", quarantine_path)) {
      return unsafe("drop_quarantine_sidecar_move_failed");
    }
    result.state.path = quarantine_path.string();
  } else if (physical_delete) {
    std::error_code ec;
    std::filesystem::remove(config.path, ec);
    if (ec) {
      return unsafe("drop_physical_delete_failed");
    }
    if (!remove_sidecar(".sb.crud_events") ||
        !remove_sidecar(".sb.api_events") ||
        !remove_sidecar(".sb.local_password_auth") ||
        !remove_sidecar(".sb.txn_publish") ||
        !remove_sidecar(".sb.txn_publish.tmp")) {
      return unsafe("drop_physical_delete_sidecar_failed");
    }
  }

  return result;
}

namespace {

StartupWriteResult MarkDatabaseCleanShutdownImpl(
    const std::string& path,
    const scratchbird::core::platform::Uuid* expected_database_uuid) {
  if (expected_database_uuid != nullptr && !IsEngineIdentityUuid(*expected_database_uuid)) {
    return StartupLifecycleError("SB-DB-LIFECYCLE-SHUTDOWN-IDENTITY-INVALID",
                                 "storage.database_lifecycle.shutdown_identity_invalid");
  }
  if (path.empty()) {
    return StartupLifecycleError("SB-DB-LIFECYCLE-SHUTDOWN-PATH-REQUIRED",
                                 "storage.database_lifecycle.shutdown_path_required");
  }

  FileDevice device;
  const auto open = device.Open(path, FileOpenMode::open_existing);
  if (!open.ok()) {
    return StartupLifecyclePropagate(open.status, open.diagnostic);
  }

  SerializedDatabaseHeader serialized{};
  const auto read_header = device.ReadAt(0, serialized.data(), serialized.size());
  if (!read_header.ok()) {
    return StartupLifecyclePropagate(read_header.status, read_header.diagnostic);
  }
  const auto parsed_header = ParseDatabaseHeader(serialized);
  if (!parsed_header.ok()) {
    return StartupLifecyclePropagate(parsed_header.status, parsed_header.diagnostic);
  }

  if (expected_database_uuid != nullptr &&
      parsed_header.header.database_uuid != *expected_database_uuid) {
    return StartupLifecycleError("SB-DB-LIFECYCLE-SHUTDOWN-IDENTITY-MISMATCH",
                                 "storage.database_lifecycle.shutdown_identity_mismatch");
  }

  auto startup_state = ReadStartupStatePageBody(&device, parsed_header.header.page_size);
  if (!startup_state.ok()) {
    return StartupLifecyclePropagate(startup_state.status, startup_state.diagnostic);
  }
  TypedUuid database_uuid;
  database_uuid.kind = UuidKind::database;
  database_uuid.value = parsed_header.header.database_uuid;
  const auto shutdown_identities = ValidateStartupPageIdentities(
      &device,
      parsed_header.header.page_size,
      LifecycleDiskPolicy(parsed_header.header.page_size, false, true),
      database_uuid,
      startup_state.state.first_filespace_uuid);
  if (!shutdown_identities.ok()) {
    return StartupLifecyclePropagate(shutdown_identities.status, shutdown_identities.diagnostic);
  }
  std::vector<CatalogPageRow> catalog_rows;
  const auto read_catalog_rows = ReadCatalogPageRows(&device, parsed_header.header.page_size, &catalog_rows);
  if (!read_catalog_rows.ok()) {
    return StartupLifecyclePropagate(read_catalog_rows.status, read_catalog_rows.diagnostic);
  }
  const auto filespace_manifest = ValidateFilespaceCatalogManifest(catalog_rows,
                                                                  database_uuid,
                                                                  startup_state.state.first_filespace_uuid,
                                                                  parsed_header.header.page_size,
                                                                  path);
  if (!filespace_manifest.ok()) {
    return StartupLifecyclePropagate(filespace_manifest.status, filespace_manifest.diagnostic);
  }

  LocalTransactionInventory local_transaction_inventory;
  LocalTransactionHorizons local_transaction_horizons;
  const auto read_txn_inventory = ReadTransactionInventoryPage(&device,
                                                              parsed_header.header.page_size,
                                                              &local_transaction_inventory,
                                                              &local_transaction_horizons);
  if (!read_txn_inventory.ok()) {
    return StartupLifecyclePropagate(read_txn_inventory.status, read_txn_inventory.diagnostic);
  }
  const auto bootstrap_evidence =
      ValidateBootstrapLifecycleEvidence(startup_state.state,
                                         local_transaction_inventory,
                                         path);
  if (!bootstrap_evidence.ok()) {
    return StartupLifecyclePropagate(bootstrap_evidence.status, bootstrap_evidence.diagnostic);
  }
  if (startup_state.state.first_open_activation_local_transaction_id != 0) {
    if (!StartupLifecycleEvidencePresent(startup_state.state,
                                         StartupLifecycleEvidenceFlag::first_open_tx2_committed)) {
      return StartupLifecyclePropagate(
          DatabaseLifecycleErrorStatus(),
          MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
                                          "SB-DB-LIFECYCLE-ACTIVATION-EVIDENCE-MISSING",
                                          "storage.database_lifecycle.activation_evidence_missing",
                                          path,
                                          "first_open_tx2_committed"));
    }
    const auto activation_evidence = ValidateCommittedLifecycleTransaction(
        local_transaction_inventory,
        startup_state.state.first_open_activation_local_transaction_id,
        path,
        "SB-DB-LIFECYCLE-ACTIVATION-TXN-MISSING",
        "SB-DB-LIFECYCLE-ACTIVATION-TXN-INVALID-STATE");
    if (!activation_evidence.ok()) {
      return StartupLifecyclePropagate(activation_evidence.status, activation_evidence.diagnostic);
    }
  }

  const bool already_clean = startup_state.state.clean_shutdown &&
                             !startup_state.state.startup_dirty &&
                             !startup_state.state.write_admission_fenced;
  if (!already_clean) {
    const auto agent_runtime = ValidateAgentRuntimeAuthority(path, AgentLifecycleMode::shutdown);
    if (!agent_runtime.ok()) {
      return StartupLifecyclePropagate(agent_runtime.status, agent_runtime.diagnostic);
    }
    u64 committed_local_transaction_id = 0;
    const u64 shutdown_unix_epoch_millis = CurrentUnixEpochMillis();
    const auto committed = CommitLifecycleTransaction(
        &device,
        parsed_header.header.page_size,
        &local_transaction_inventory,
        &local_transaction_horizons,
        shutdown_unix_epoch_millis,
        0,
        path,
        "SB-DB-LIFECYCLE-SHUTDOWN-TX-ID-INVALID",
        "storage.database_lifecycle.shutdown_transaction_id_invalid",
        &committed_local_transaction_id);
    if (!committed.ok()) {
      return StartupLifecyclePropagate(committed.status, committed.diagnostic);
    }
    startup_state.state.clean_shutdown_local_transaction_id = committed_local_transaction_id;
    startup_state.state = RecordStartupLifecycleEvidence(
        std::move(startup_state.state),
        StartupLifecycleDurablePhase::clean_shutdown,
        committed_local_transaction_id,
        shutdown_unix_epoch_millis,
        StartupLifecycleEvidenceFlag::clean_shutdown_tx_committed);
    startup_state.state.completed_phases.push_back("close.final_lifecycle_transaction_committed");
    startup_state.state.completed_phases.push_back("close.agent_runtime_shutdown_policy_validated");
    const auto cache_flush = RecordPageCacheShutdownFlushEvidence(&device,
                                                                  parsed_header.header.page_size,
                                                                  &startup_state.state,
                                                                  database_uuid,
                                                                  path);
    if (!cache_flush.ok()) {
      return StartupLifecyclePropagate(cache_flush.status, cache_flush.diagnostic);
    }
    RecordDatabaseEngineAgentShutdownEvidence(&startup_state.state,
                                              startup_state.state.database_uuid);
  } else if (startup_state.state.clean_shutdown_local_transaction_id != 0 &&
             !StartupLifecycleEvidencePresent(startup_state.state,
                                              StartupLifecycleEvidenceFlag::clean_shutdown_tx_committed)) {
    return StartupLifecyclePropagate(
        DatabaseLifecycleErrorStatus(),
        MakeDatabaseLifecycleDiagnostic(DatabaseLifecycleErrorStatus(),
                                        "SB-DB-LIFECYCLE-SHUTDOWN-EVIDENCE-MISSING",
                                        "storage.database_lifecycle.shutdown_evidence_missing",
                                        path,
                                        "clean_shutdown_tx_committed"));
  }

  const auto clean = MarkStartupClean(std::move(startup_state.state));
  auto write = WriteStartupStatePageBody(&device, clean);
  if (!write.ok()) {
    return write;
  }
  const auto sync = device.Sync();
  if (!sync.ok()) {
    return StartupLifecyclePropagate(sync.status, sync.diagnostic);
  }
  const auto close = device.Close();
  if (!close.ok()) {
    return StartupLifecyclePropagate(close.status, close.diagnostic);
  }
  return StartupLifecycleOkStatus();
}

}  // namespace

StartupWriteResult MarkDatabaseCleanShutdown(const std::string& path) {
  return MarkDatabaseCleanShutdownImpl(path, nullptr);
}

StartupWriteResult MarkDatabaseCleanShutdown(
    const std::string& path,
    const scratchbird::core::platform::Uuid& expected_database_uuid) {
  return MarkDatabaseCleanShutdownImpl(path, &expected_database_uuid);
}

DiagnosticRecord MakeDatabaseLifecycleDiagnostic(Status status,
                                                std::string diagnostic_code,
                                                std::string message_key,
                                                std::string path,
                                                std::string detail) {
  std::vector<DiagnosticArgument> arguments;
  arguments.reserve(static_cast<std::size_t>(!path.empty())+static_cast<std::size_t>(!detail.empty()));
  if (!path.empty()) {
    arguments.push_back({"path", std::move(path)});
  }
  if (!detail.empty()) {
    arguments.push_back({"detail", std::move(detail)});
  }

  return MakeDiagnostic(status.code,
                        status.severity,
                        status.subsystem,
                        std::move(diagnostic_code),
                        std::move(message_key),
                        std::move(arguments),
                        {},
                        "storage.database.lifecycle");
}

NativePolicyFamiliesLoadResult LoadNativePolicyFamilies(std::string_view policy_seed_pack_root) noexcept {
  NativePolicyFamiliesLoadResult out;
  try {
    auto loaded = LoadSelectedPolicySeedPack(std::string(policy_seed_pack_root));
    out.status = loaded.status;
    out.diagnostic = std::move(loaded.diagnostic);
    if (loaded.ok()) out.seeds = std::move(loaded.pack.native_families);
  } catch (...) {
    out.status = LifecycleError("SB-POLICY-PACK-NATIVE-FAMILIES-INVALID",
                                "storage.database_lifecycle.native_policy_families_load_failed").status;
  }
  return out;
}

}  // namespace scratchbird::storage::database
