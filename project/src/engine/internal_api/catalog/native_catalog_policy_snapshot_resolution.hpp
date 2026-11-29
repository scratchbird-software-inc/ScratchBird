// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29). Resolves the CURRENT policy snapshot of an opened database from
// its captured catalog: the subtype-59 rows, the one whose generation is the policy pack generation the open resolved,
// and the checks that make a snapshot a policy identity rather than a label: it is committed, belongs to this database,
// names the current pack row with the pack's content digest, carries the pack generation, and its row-set digest
// recomputes from the seeded policy-family rows. A database with NO snapshot row is "not yet bound" (created before the
// snapshot existed): an accepted state, reported as bound=false, never an error. Pure read of the capture: no write, no
// lock (MGA: only write-write blocks).
#include "native_catalog_cohort_capture.hpp"
#include "catalog_bootstrap_policy.hpp"
#include "catalog_policy_snapshot.hpp"
#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace scratchbird::engine::internal_api {
enum class NativePolicySnapshotError {
  none,source_required,invalid_row,ambiguous,origin_not_committed,wrong_database,
  pack_missing,pack_mismatch,generation_mismatch,row_set_mismatch
};
inline const char* NativePolicySnapshotErrorName(NativePolicySnapshotError e) noexcept {
  using E=NativePolicySnapshotError;
  switch(e){
    case E::none:return "none";case E::source_required:return "source_required";case E::invalid_row:return "invalid_row";
    case E::ambiguous:return "ambiguous";case E::origin_not_committed:return "origin_not_committed";
    case E::wrong_database:return "wrong_database";case E::pack_missing:return "pack_missing";
    case E::pack_mismatch:return "pack_mismatch";case E::generation_mismatch:return "generation_mismatch";
    case E::row_set_mismatch:return "row_set_mismatch";
  }
  return "unknown";
}
struct NativePolicySnapshotKnown {
  core::platform::Uuid snapshot_uuid;
  core::platform::u64 generation=0,origin_local_transaction_id=0;
};
struct NativePolicySnapshotResolution {
  NativePolicySnapshotError error=NativePolicySnapshotError::source_required;
  core::platform::Uuid object_uuid,referenced_uuid;
  // True when a current snapshot exists; false = not yet bound (no snapshot row at all).
  bool bound=false;
  core::platform::Uuid snapshot_uuid;
  core::platform::u64 generation=0,policy_rows=0;
  // Every durable snapshot row (any generation), for citation checks.
  std::vector<NativePolicySnapshotKnown> known;
  bool ok()const noexcept{return error==NativePolicySnapshotError::none;}
};
// Every durable snapshot row of the capture (any generation), for header citation checks. nullopt: a snapshot row the
// capture cannot decode or that fails its own binding.
inline std::optional<std::vector<NativePolicySnapshotKnown>> CollectNativePolicySnapshots(
    const storage::database::NativeCatalogCapture& capture) noexcept {
  namespace c=core::catalog;
  try {
    std::vector<NativePolicySnapshotKnown> out;
    if(!capture.ok())return std::nullopt;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;
      if(m.record.header.deleted||m.record.header.kind!=c::CatalogRecordKind::policy||
          m.object_subtype!=c::CatalogObjectSubtype::policy_snapshot)continue;
      const auto decoded=c::DecodeCatalogPolicySnapshot(m.record.payload);
      if(captured.role!=5||captured.row.provisional||!decoded.ok()||!c::CatalogPolicySnapshotMatchesMetadata(m))return std::nullopt;
      out.push_back({decoded.record->snapshot_uuid,decoded.record->policy_generation,decoded.record->origin_local_transaction_id});
    }
    return out;
  } catch(...) {return std::nullopt;}
}
inline NativePolicySnapshotResolution ResolveNativePolicySnapshot(
    const storage::database::NativeCatalogCapture& capture,const core::platform::Uuid& pack_uuid,
    core::platform::u64 pack_generation) noexcept {
  namespace c=core::catalog;namespace mga=transaction::mga;using E=NativePolicySnapshotError;
  using core::platform::Uuid;using core::platform::u64;
  NativePolicySnapshotResolution out;
  const auto fail=[&](E error,Uuid object={},Uuid reference={}){
    NativePolicySnapshotResolution r;r.error=error;r.object_uuid=object;r.referenced_uuid=reference;return r;};
  if(!capture.ok()||!capture.inventory()||!capture.source())return fail(E::source_required);
  try {
    const auto database=capture.source()->database_uuid;
    const auto inventory=capture.inventory()->inventory;
    const auto committed=[&](const c::CatalogPolicySnapshot& s){
      const auto at=std::lower_bound(inventory.entries.begin(),inventory.entries.end(),s.origin_local_transaction_id,
          [](const auto& entry,u64 n){return entry.identity.local_id.value<n;});
      return at!=inventory.entries.end()&&at->identity.local_id.value==s.origin_local_transaction_id&&
          at->identity.transaction_uuid.value==s.origin_transaction_uuid.value&&
          at->identity.scope==mga::TransactionScope::local_node&&mga::HasCommittedInventoryOutcome(*at);
    };
    std::optional<c::CatalogPolicySnapshot> current;
    bool tie=false;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;
      if(m.record.header.deleted||m.record.header.kind!=c::CatalogRecordKind::policy||
          m.object_subtype!=c::CatalogObjectSubtype::policy_snapshot)continue;
      const auto id=m.record.header.object_uuid.value;
      if(captured.role!=5||captured.row.provisional||captured.row.name_payload||!c::CatalogPolicySnapshotMatchesMetadata(m))
        return fail(E::invalid_row,id);
      const auto decoded=c::DecodeCatalogPolicySnapshot(m.record.payload);
      if(!decoded.ok())return fail(E::invalid_row,id);
      const auto& s=*decoded.record;
      if(s.database_uuid!=database)return fail(E::wrong_database,id,s.database_uuid);
      if(!committed(s))return fail(E::origin_not_committed,id);
      out.known.push_back({s.snapshot_uuid,s.policy_generation,s.origin_local_transaction_id});
      if(!current||s.policy_generation>current->policy_generation){current=s;tie=false;}
      else if(s.policy_generation==current->policy_generation)tie=true;
    }
    if(!current){out.error=E::none;out.bound=false;return out;}
    if(tie)return fail(E::ambiguous,current->snapshot_uuid);
    if(current->policy_generation!=pack_generation)return fail(E::generation_mismatch,current->snapshot_uuid);
    if(current->policy_pack_uuid!=pack_uuid)return fail(E::pack_mismatch,current->snapshot_uuid,current->policy_pack_uuid);
    bool pack_found=false;
    std::vector<std::pair<Uuid,Uuid>> rows;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;
      if(m.record.header.deleted||captured.row.provisional||captured.row.name_payload||
          m.record.header.kind!=c::CatalogRecordKind::policy||!c::IsCatalogPolicySnapshotSeededSubtype(m.object_subtype))continue;
      rows.emplace_back(m.record.header.object_uuid.value,m.record.header.row_uuid.value);
      if(m.object_subtype==c::CatalogObjectSubtype::bootstrap_policy_pack&&m.record.header.object_uuid.value==current->policy_pack_uuid){
        const auto pack=c::DecodeCatalogBootstrapPolicyPack(m.record.payload);
        if(!pack.ok()||pack_found)return fail(E::pack_mismatch,current->snapshot_uuid,current->policy_pack_uuid);
        if(pack.record->generation!=current->policy_generation||pack.record->content_sha256!=current->pack_content_sha256)
          return fail(E::pack_mismatch,current->snapshot_uuid,current->policy_pack_uuid);
        pack_found=true;
      }
    }
    if(!pack_found)return fail(E::pack_missing,current->snapshot_uuid,current->policy_pack_uuid);
    const auto digest=c::DigestCatalogPolicySnapshotRowSet(rows);
    if(!digest.ok||digest.count!=current->policy_row_count||digest.sha256!=current->policy_rows_sha256)
      return fail(E::row_set_mismatch,current->snapshot_uuid);
    out.error=E::none;out.bound=true;out.snapshot_uuid=current->snapshot_uuid;out.generation=current->policy_generation;
    out.policy_rows=digest.count;return out;
  } catch(...) {return fail(E::source_required);}
}
} // namespace scratchbird::engine::internal_api
