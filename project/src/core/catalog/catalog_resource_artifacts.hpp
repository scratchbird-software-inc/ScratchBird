// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_RESOURCE_ARTIFACTS (collation in the database, owner 2026-12-15 Q1: the WHOLE initial resource pack is
// stored in every new native database). The two catalog rows that describe the retained resource bytes, both in catalog
// relation role 3, both unnamed (resource storage, not an object anyone addresses by name):
//  - one ARTIFACT row per artifact: record kind resource_artifact (41), subtype resource_artifact (64), payload schema 65577
//    version 1, exactly 384 bytes. The artifact UUID is the row's object UUID; the bundle UUID is its parent. It binds the
//    artifact's private chain of content pages (page type 0x0014): head page, generation and the SHA-256 of the complete head
//    image, page and fragment counts, and the SHA-256 of the exact content bytes and of the exact RSAC body.
//  - one BUNDLE SELECTION row: record kind resource_bundle (40), subtype resource_bundle_selection (65), payload schema 65578
//    version 1. The bundle UUID is the row's object UUID; the database catalog object is its parent. It holds the package
//    label/version/legacy FNV content hash (data), the ORDERED artifact list and the cohort SHA-256.
// The subtype codes and UUIDs: confirmed by owner 2026-12-16 (was: NOT YET CONFIRMED by the owner); so is the bundle's database catalog
// object being the database itself (below). SB_ONE_DATABASE_UUID (owner Q111 = 1): the database catalog
// object's UUID IS the database UUID, so the bundle's database_uuid and database_catalog_object_uuid are equal (the spec's
// pairwise-distinct list is read with that ruling; spec annotation SB_CLARIFY_RESOURCE_BUNDLE_DATABASE_OBJECT_IS_DATABASE).
#include "catalog_record_codec.hpp"
#include "catalog_value_codec.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::core::catalog {
inline constexpr u32 kCatalogResourceArtifactSchemaId=65577,kCatalogResourceBundleSchemaId=65578;
inline constexpr std::size_t kCatalogResourceArtifactPayloadBytes=384;
inline constexpr std::size_t kCatalogResourceBundleMaximumArtifacts=4096;
inline constexpr std::size_t kCatalogResourceFragmentBytes=1024;  // RSAC v1 data bytes per fragment (the last: 1..1024)
using CatalogSha256=std::array<byte,32>;
struct CatalogResourceArtifact {
  Uuid artifact_uuid,bundle_uuid;
  u64 family=0;              // ResourceSeedFamily 0..15
  u64 content_bytes=0;
  CatalogSha256 content_sha256{};
  u64 resource_epoch=0;
  u64 creator_transaction_number=0;
  Uuid filespace_uuid,page_size_profile_uuid;
  u64 head_page_number=0,head_page_generation=0;
  CatalogSha256 head_sha256{};
  u64 page_count=0,fragment_count=0,body_bytes=0;
  CatalogSha256 body_sha256{};
};
struct CatalogResourceBundleSelection {
  Uuid bundle_uuid,database_uuid;
  std::string package_name,package_version,content_hash;  // data (labels and the legacy FNV consistency field), never identifiers
  std::vector<Uuid> ordered_artifacts;
  CatalogSha256 cohort_sha256{};
  TypedUuid construction_transaction_uuid;
  u64 creator_transaction_number=0,resource_epoch=0;
  Uuid database_catalog_object_uuid;
};
template<class T> struct CatalogResourceRowResult {
  CatalogValueError error=CatalogValueError::invalid_value;
  std::optional<T> record;
  bool ok() const noexcept{return error==CatalogValueError::none&&record.has_value();}
};
// Structural payload checks only (counts, ranges, identities). Binding to the metadata header is the MatchesMetadata calls.
bool ValidCatalogResourceArtifact(const CatalogResourceArtifact&) noexcept;
bool ValidCatalogResourceBundleSelection(const CatalogResourceBundleSelection&) noexcept;
CatalogValueEncodeIntoResult EncodeCatalogResourceArtifactInto(const CatalogResourceArtifact&,std::span<byte> backing);
std::optional<std::vector<byte>> EncodeCatalogResourceBundleSelection(const CatalogResourceBundleSelection&);
CatalogResourceRowResult<CatalogResourceArtifact> DecodeCatalogResourceArtifact(std::string_view);
CatalogResourceRowResult<CatalogResourceBundleSelection> DecodeCatalogResourceBundleSelection(std::string_view);
bool IsCatalogResourceArtifactPayload(std::string_view);
bool IsCatalogResourceBundleSelectionPayload(std::string_view);
// Header binding: kind/subtype/object/parent/creator/epoch as RESOURCE-ARTIFACT-NATIVE-STORAGE-V1 and
// RESOURCE-NATIVE-BUNDLE-SELECTION-V1 require. True for a row of neither family is NOT implied: call only for the family.
bool CatalogResourceRowMatchesMetadata(const CatalogMetadataVersionView&);
// Workspace/verification admission: true for a row that is not a resource row; for one, its binding holds and (bundle) its
// database is `database`.
bool CatalogResourceRowMatchesDatabase(const CatalogMetadataVersionView&,const Uuid& database);
bool IsCatalogResourceRow(const CatalogMetadataVersionView&);
// The cohort digest: SHA-256 over "SBRESOURCEBUNDLE1", LE64 count, then per artifact in manifest order: UUID (16), content
// SHA-256 (32), body SHA-256 (32), family LE64, body bytes LE64, content bytes LE64. Nullopt: the digest provider failed.
struct CatalogResourceCohortEntry {
  Uuid artifact_uuid;
  CatalogSha256 content_sha256{},body_sha256{};
  u64 family=0,body_bytes=0,content_bytes=0;
};
std::optional<CatalogSha256> ComputeCatalogResourceCohortSha256(std::span<const CatalogResourceCohortEntry>);
// SEARCH_KEY: SB_PAGE_ZERO_RESOURCE_RESERVATION (owner ruling D, 2026-12-16). The open's resource-stage working bytes, ONE formula for the
// create (which stores it in page zero, KiB rounded down) and the open (which reserves page + slack + it, and checks page zero against it):
// every artifact's retained content plus three times the largest body (its fragments, the reassembled body and the content cut from it).
// nullopt on overflow.
inline std::optional<std::uint64_t> CatalogResourceStageWorkingBytes(std::uint64_t content_total,std::uint64_t largest_body) noexcept {
  if(content_total>UINT64_MAX/8||largest_body>UINT64_MAX/8)return std::nullopt;
  return content_total+3*largest_body;
}
// The page-zero figure: the working bytes in KiB, rounded DOWN (the C1 check is a lower bound: it never claims more than the stage takes).
// nullopt when it does not fit the u32 field.
inline std::optional<std::uint32_t> CatalogResourceReservationKib(std::uint64_t working_bytes) noexcept {
  const std::uint64_t kib=working_bytes/1024;
  if(kib>UINT32_MAX)return std::nullopt;
  return static_cast<std::uint32_t>(kib);
}
} // namespace scratchbird::core::catalog
