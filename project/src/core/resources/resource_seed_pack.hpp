// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

// SB-RESOURCE-SEED-PACK-ANCHOR
// SEARCH_KEY: WORKLOAD_GOVERNANCE_FAIRNESS
#include "runtime_platform.hpp"
#include "collation_profile.hpp"

#include <array>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::core::resources {

class UnicodeNormalizationData;
class UnicodeCollationData;

using scratchbird::core::platform::DiagnosticRecord;
using scratchbird::core::platform::Status;
using scratchbird::core::platform::u16;
using scratchbird::core::platform::u32;
using scratchbird::core::platform::u64;

enum class ResourceSeedFamily : u16 {
  charset,
  charset_mapping,
  charset_mapping_schema,
  collation,
  locale,
  uca,
  uca_manifest,
  i18n_version,
  timezone_version,
  timezone_source,
  timezone_tables,
  timezone_leaps,
  timezone_archives,
  sbsql_language_resource_pack,
  sbsql_language_resource_pack_artifacts,
  sbsql_language_resource_pack_provenance,
  unknown
};

enum class ResourceSeedArtifactStatus : u16 {
  pending,
  validated,
  loaded,
  rejected,
  ignored_by_profile
};

struct ResourceSeedArtifact;

// Byte-validation provenance, not catalog/transaction/activation authority or
// a lookup cache. Only the decoder may seal its freshly allocated const body.
// Lock exact weak ownership while validating, never just a reused address;
// replaced bodies are not pinned. A changed pointer/hash or expired owner
// forces normal validation. Never serialized.
class ResourceSeedArtifactContentSeal final {
 public:
  ResourceSeedArtifactContentSeal() noexcept = default;
 private:
  friend bool DecodeResourceSeedArtifactContents(
      const std::vector<std::string_view>&, std::vector<ResourceSeedArtifact>*) noexcept;
  friend bool ValidateResourceSeedArtifactContent(const ResourceSeedArtifact&);
  std::weak_ptr<const std::string> immutable_content_;
  std::array<char, 24> content_hash_{};
};

struct ResourceSeedArtifact {
  ResourceSeedFamily family = ResourceSeedFamily::unknown;
  std::string source_pattern;
  std::string canonical_path;
  std::string required_catalog_rows;
  std::string create_time_action;
  std::string content_hash;
  u64 content_size_bytes = 0;
  ResourceSeedArtifactStatus status = ResourceSeedArtifactStatus::pending;
  // Owning-node snapshot content, never a lazy reference to a host seed file.
  // Null means missing; a non-null empty string is an explicitly empty artifact.
  std::shared_ptr<const std::string> content;
  scratchbird::core::platform::Uuid artifact_uuid;
  ResourceSeedArtifactContentSeal content_validation;
};

struct ResourceSeedAlias {
  ResourceSeedFamily family = ResourceSeedFamily::unknown;
  std::string alias;
  std::string canonical_name;
  scratchbird::core::platform::Uuid canonical_resource_uuid;
  std::string source_path;
};

// A database lifecycle assigns resource_uuid values before the seed image is
// committed to that database's catalog.  The remaining fields are immutable
// seed-pack authority and are retained across database reopen/reconstruction.
struct ResourceSeedCharsetDescriptor {
  scratchbird::core::platform::Uuid resource_uuid;
  std::string canonical_name;
  std::string description;
  std::vector<std::string> aliases;
  u32 min_bytes = 0;
  u32 max_bytes = 0;
  bool variable_width = false;
  std::string encoding_type;
  std::string iana_name;
  std::vector<std::string> supported_by;
  std::string default_collation_name;
  scratchbird::core::platform::Uuid default_collation_uuid;
  std::string source_path;
  u64 resource_epoch = 0;
  u64 family_epoch = 0;
  std::string family_version;
};

struct ResourceSeedCollationDescriptor {
  CollationProfile comparison_profile = CollationProfile::unbound;
  scratchbird::core::platform::Uuid resource_uuid;
  std::string canonical_name;
  std::string charset_name;
  scratchbird::core::platform::Uuid charset_uuid;
  bool default_for_charset = false;
  std::string default_authority;
  bool case_insensitive = false;
  bool accent_insensitive = false;
  std::string language;
  std::string description;
  std::vector<std::string> supported_by;
  std::string source_path;
  u64 resource_epoch = 0;
  u64 family_epoch = 0;
  std::string family_version;
};

struct ResourceSeedFamilyVersion {
  ResourceSeedFamily family = ResourceSeedFamily::unknown;
  std::string version;
  std::string content_hash;
  u64 activation_epoch = 0;
  bool active = false;
};

struct ResourceSeedTimezoneDescriptor {
  scratchbird::core::platform::Uuid resource_uuid;
  std::string canonical_name, source_path;
  u64 resource_epoch = 0, family_epoch = 0;
  std::string family_version;
};

struct ResourceSeedRuntimeCacheEpoch {
  u64 resource_epoch = 0;
  u64 charset_epoch = 0;
  u64 collation_epoch = 0;
  u64 timezone_epoch = 0;
  u64 locale_epoch = 0;
  u64 runtime_cache_epoch = 0;
  bool valid = false;
};

struct ResourceSeedIndexDependencyEvidence {
  std::string dependent_artifact_name;
  std::string dependent_artifact_class = "index";
  ResourceSeedFamily family = ResourceSeedFamily::unknown;
  std::string required_version;
  std::string required_content_hash;
  u64 dependency_epoch = 0;
  bool compatibility_proven = false;
  std::string compatibility_evidence;
};

struct ResourceSeedLoadConfig {
  std::string seed_pack_root;
  bool allow_minimal_bootstrap = false;
  bool require_charset_collation = true;
  bool require_timezone = true;
};

struct ResourceSeedCatalogImage {
  std::string seed_pack_name;
  std::string seed_pack_version;
  std::string seed_pack_root;
  std::string manifest_path;
  std::string content_hash;
  std::string i18n_version;
  std::string timezone_version;
  std::string charset_version;
  std::string collation_version;
  std::string locale_version;
  std::string charset_content_hash;
  std::string collation_content_hash;
  std::string locale_content_hash;
  std::string timezone_content_hash;
  bool active = false;
  bool minimal_bootstrap = false;
  bool database_create_ready = false;
  bool database_open_ready = false;
  bool missing_seed_refusal_required = true;
  bool unsupported_upgrade_refusal_required = true;
  u32 resource_bundle_records = 0;
  u32 resource_artifact_records = 0;
  u32 resource_activation_records = 0;
  u32 charset_records = 0;
  u32 charset_alias_records = 0;
  u32 charset_mapping_artifacts = 0;
  u32 collation_records = 0;
  u32 collation_tailoring_records = 0;
  u32 locale_records = 0;
  u32 timezone_records = 0;
  u32 timezone_transition_records = 0;
  u32 timezone_leap_second_records = 0;
  u32 runtime_cache_invalidation_records = 0;
  u32 index_dependency_records = 0;
  u64 resource_epoch = 0;
  u64 charset_epoch = 0;
  u64 collation_epoch = 0;
  u64 timezone_epoch = 0;
  u64 locale_epoch = 0;
  u64 runtime_cache_epoch = 0;
  std::vector<ResourceSeedFamilyVersion> family_versions;
  std::vector<ResourceSeedIndexDependencyEvidence> index_dependencies;
  std::vector<ResourceSeedArtifact> artifacts;
  std::vector<ResourceSeedAlias> aliases;
  std::vector<ResourceSeedCharsetDescriptor> charsets;
  std::vector<ResourceSeedCollationDescriptor> collations;
  std::vector<ResourceSeedTimezoneDescriptor> timezones;
  // Recompiled from the retained UCD artifact on image admission, never read
  // from serialized pointers or supplied by the host Unicode installation.
  std::shared_ptr<const UnicodeNormalizationData> unicode_normalization;
  std::shared_ptr<const UnicodeCollationData> unicode_collation;
};

struct ResourceSeedLifecycleEvaluationResult {
  Status status;
  DiagnosticRecord diagnostic;
  bool cache_epoch_current = false;
  bool runtime_cache_invalidation_required = false;
  bool index_dependency_current = false;
  bool index_rebuild_required = false;
  std::vector<std::string> actions;

  bool ok() const {
    return status.ok();
  }
};

struct ResourceSeedAliasResolutionResult {
  Status status;
  ResourceSeedAlias alias;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

struct ResourceSeedCatalogImageResult {
  Status status;
  ResourceSeedCatalogImage image;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

const char* ResourceSeedFamilyName(ResourceSeedFamily family);
const char* ResourceSeedArtifactStatusName(ResourceSeedArtifactStatus status);
ResourceSeedCatalogImageResult LoadResourceSeedPack(const ResourceSeedLoadConfig& config);
bool ValidateResourceSeedArtifactContent(const ResourceSeedArtifact& artifact);
// Heap bytes an image retains (strings, vectors, artifact contents and the
// compiled Unicode tables, each shared object counted once), for accounting.
// An estimate of payload, not of allocator overhead.
std::size_t ResourceSeedCatalogImageRetainedBytes(const ResourceSeedCatalogImage& image) noexcept;

// SB_NATIVE_RESOURCE_ARTIFACTS (2026-12-15): the artifact-cohort checks ValidateResourceSeedCatalogImage applies, for a cohort read
// from a native database. `detail` empty: every check passed; otherwise the SB_RESOURCE_SEED_INVALID detail. The weight/property
// pointers alias the artifacts' contents (nullptr when absent). Family aggregates are the per-family concatenated content hashes.
struct ResourceSeedArtifactCohortResult {
  std::string_view detail;
  std::shared_ptr<const UnicodeNormalizationData> normalization;
  const std::string* unicode_weights = nullptr;
  const std::string* unicode_properties = nullptr;
  std::map<ResourceSeedFamily, std::string> family_aggregates;
  std::string aggregate_hash;  // fnv1a64 of the concatenated content hashes, in artifact order
  // True when `detail` is unicode_normalization_invalid only because the table could not be ALLOCATED (the bytes were not judged):
  // an open maps it to a memory failure, not to invalid content. The detail string is unchanged for the create path.
  bool allocation_failure = false;
};
ResourceSeedArtifactCohortResult ValidateResourceSeedArtifactCohort(const std::vector<ResourceSeedArtifact>& artifacts);
ResourceSeedCatalogImageResult ValidateResourceSeedCatalogImage(const ResourceSeedCatalogImage& image,
                                                               bool allow_minimal_bootstrap = false);
const ResourceSeedFamilyVersion* FindResourceSeedFamilyVersion(const ResourceSeedCatalogImage& image,
                                                              ResourceSeedFamily family);
std::string ResourceSeedVersionForFamily(const ResourceSeedCatalogImage& image,
                                         ResourceSeedFamily family);
std::string ResourceSeedContentHashForFamily(const ResourceSeedCatalogImage& image,
                                            ResourceSeedFamily family);
u64 ResourceSeedActivationEpochForFamily(const ResourceSeedCatalogImage& image,
                                         ResourceSeedFamily family);
ResourceSeedRuntimeCacheEpoch MakeResourceSeedRuntimeCacheEpoch(const ResourceSeedCatalogImage& image);
ResourceSeedLifecycleEvaluationResult EvaluateResourceSeedRuntimeCache(
    const ResourceSeedCatalogImage& image,
    const ResourceSeedRuntimeCacheEpoch& cache_epoch);
ResourceSeedLifecycleEvaluationResult EvaluateResourceSeedIndexDependency(
    const ResourceSeedCatalogImage& image,
    const ResourceSeedIndexDependencyEvidence& dependency);
ResourceSeedAliasResolutionResult ResolveResourceSeedAlias(const ResourceSeedCatalogImage& image,
                                                           ResourceSeedFamily family,
                                                           const std::string& alias);
const ResourceSeedCharsetDescriptor* FindResourceSeedCharset(
    const ResourceSeedCatalogImage& image,
    const std::string& name_or_alias);
const ResourceSeedCollationDescriptor* FindResourceSeedCollation(
    const ResourceSeedCatalogImage& image,
    const std::string& name);
DiagnosticRecord MakeResourceSeedDiagnostic(Status status,
                                           std::string diagnostic_code,
                                           std::string message_key,
                                           std::string detail = {});

}  // namespace scratchbird::core::resources
