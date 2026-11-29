// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT (plan 32, owner rulings 2026-11-14 Q116-Q121 and 2026-11-29).
// The policy snapshot: an immutable catalog row (subtype policy_snapshot = 59, kind policy, relation role 5) naming
// the effective policy set at ONE policy generation. The snapshot UUID is the object identity; transactions cite it
// (transaction header +112) and sessions are frozen to it (session ledger record). It is NOT the policy descriptor's
// policy UUID and NOT a policy pack UUID: those name policies, this names a state.
// "Policy generation" is the policy PACK generation (owner 2026-11-29 decision 3). The row-set digest covers the seeded
// policy-family rows by (object UUID, row UUID) pairs: the pack, its providers and profiles, the policy descriptors
// and their bodies, and the isolation profiles. Agent policy rows are excluded on purpose (they change at run time
// without a policy epoch). Identities and constants only; never a name.
#include "catalog_record_codec.hpp"
#include "catalog_value_codec.hpp"
#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace scratchbird::core::catalog {
struct CatalogPolicySnapshot {
  Uuid snapshot_uuid;
  Uuid database_uuid;
  u64 policy_generation=0;
  Uuid policy_pack_uuid;
  std::array<byte,32> pack_content_sha256{};
  u64 policy_row_count=0;
  std::array<byte,32> policy_rows_sha256{};
  TypedUuid origin_transaction_uuid;
  u64 origin_local_transaction_id=0;
  // Nil (absent) at the genesis snapshot; a later snapshot names the one it replaces.
  std::optional<Uuid> predecessor_snapshot_uuid;
};
template<class T> struct CatalogPolicySnapshotResult {
  CatalogValueError error=CatalogValueError::invalid_value;
  std::optional<T> record;
  bool ok() const noexcept{return error==CatalogValueError::none&&record.has_value();}
};
inline constexpr u32 kCatalogPolicySnapshotSchemaId=65592;
// The subtypes whose rows are "seeded policy-family rows" for the row-set digest.
bool IsCatalogPolicySnapshotSeededSubtype(CatalogObjectSubtype) noexcept;
struct CatalogPolicySnapshotRowSet {
  u64 count=0;
  std::array<byte,32> sha256{};
  bool ok=false;
};
// (object UUID, row UUID) pairs in any order; sorted internally. SHA-256 over a fixed domain label, the count and the
// sorted pairs.
CatalogPolicySnapshotRowSet DigestCatalogPolicySnapshotRowSet(std::span<const std::pair<Uuid,Uuid>>);
CatalogValueEncodeIntoResult EncodeCatalogPolicySnapshotInto(const CatalogPolicySnapshot&,std::span<byte>);
CatalogPolicySnapshotResult<CatalogPolicySnapshot> DecodeCatalogPolicySnapshot(std::string_view);
bool IsCatalogPolicySnapshotPayload(std::string_view);
bool CatalogPolicySnapshotMatchesHeader(const CatalogTypedRecordView&);
bool CatalogPolicySnapshotMatchesMetadata(const CatalogMetadataVersionView&);
// A snapshot is immutable: a successor version of the same object is refused unless byte-identical.
bool CatalogPolicySnapshotPreservesOrigin(const CatalogMetadataVersionView&,const CatalogMetadataVersionView&);
// Workspace admission (create): true for a row that is not a snapshot; for a snapshot, its database matches.
bool CatalogPolicySnapshotMatchesDatabase(const CatalogMetadataVersionView&,const Uuid&);
} // namespace scratchbird::core::catalog
