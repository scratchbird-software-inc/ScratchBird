// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "catalog_record_codec.hpp"
#include "catalog_value_codec.hpp"

namespace scratchbird::core::catalog {
// SEARCH_KEY: SB_CATALOG_AUDIT_CHAIN_ANCHOR (durable writers P2; owner 2026-12-04: ONE anchor row written AT CREATE in catalog
// role 6, subtype audit_chain_anchor; the chain's head is found by walking the chain from `first_page`, never by an MGA row
// updated per append). Immutable evidence: chain identity, the first page, the hash algorithm and geometry ids, the genesis
// entry's identity and hash, and the creating transaction. The row is UNNAMED (like the construction intent) so the names census
// does not move. Payload schema 65681 version 1; annotation key SB_CLARIFY_AUDIT_CHAIN_ANCHOR_ROLE6 (proposed by the
// implementation, owner-ratified 2026-12-04).
struct CatalogAuditChainAnchor {
  Uuid chain_uuid,database_uuid,filespace_uuid,genesis_entry_uuid;
  TypedUuid origin_transaction_uuid;
  u64 first_page=0,page_size=0,hash_algorithm_id=0,geometry_id=0,genesis_time_utc_us=0;
  std::array<byte,32> genesis_entry_hash{};
};
inline constexpr std::size_t kCatalogAuditChainAnchorMaxBytes=384;
struct CatalogAuditChainAnchorResult {
  CatalogValueError error=CatalogValueError::invalid_value;
  std::optional<CatalogAuditChainAnchor> record;
  bool ok()const noexcept{return error==CatalogValueError::none&&record.has_value();}
};
std::optional<std::size_t> CatalogAuditChainAnchorEncodedBytes(const CatalogAuditChainAnchor&);
CatalogValueEncodeIntoResult EncodeCatalogAuditChainAnchorInto(const CatalogAuditChainAnchor&,std::span<byte>);
CatalogAuditChainAnchorResult DecodeCatalogAuditChainAnchor(std::string_view);
bool IsCatalogAuditChainAnchorPayload(std::string_view);
bool CatalogAuditChainAnchorMatchesHeader(const CatalogTypedRecordView&);
bool CatalogAuditChainAnchorMatchesMetadata(const CatalogMetadataVersionView&);
bool CatalogAuditChainAnchorMatchesDatabase(const CatalogMetadataVersionView&,const Uuid&);
} // namespace scratchbird::core::catalog
