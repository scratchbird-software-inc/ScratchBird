// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_catalog_cohort_capture.hpp"
#include "catalog_filespace_record_codec.hpp"
#include "catalog_filespace_locator_codec.hpp"
#include "catalog_filespace_constants.hpp"
#include "native_filespace_reconcile.hpp"

namespace scratchbird::engine::internal_api {
enum class NativeCatalogFilespaceError {
  none,source_required,workspace_required,invalid_manifest,database_binding,
  unknown_filespace,duplicate_filespace,physical_binding,missing_manifest,
  // NEW (filespace catalog P1/P2, owner 2026-12-06 Q2 state authority): one distinct cause each. OLD: role, state, profile were all `physical_binding`.
  role_mismatch,         // the catalog row's role differs from the directory slot's
  profile_mismatch,      // a version 2 row's page-size profile differs from the slot's
  locator_mismatch,      // the row's locator UUID differs from the slot's (nil for the first filespace)
  shadow_mismatch,       // the row's shadow-of UUID differs from the slot's
  request_mismatch,      // the row's creation request UUID differs from the slot's
  physical_id_mismatch,  // the row's local routing number differs from the slot's
  reconcile_refused,     // the (catalog state, directory state) pair is not CONSISTENT for a member that must serve (`reconcile_class` says which)
  locator_row_invalid,   // a locator row does not bind (header, parent, payload)
  locator_row_missing,   // a slot names a locator UUID no live locator row carries
  locator_row_unclaimed, // a live locator row names a filespace the directory knows, with a locator UUID its slot does not carry (the first filespace's slot carries none)
  locator_row_orphan     // a live locator row names a filespace NO manifest row names (a dropped member keeps its manifest row as a tombstone, so a row never outlives it)
};
struct NativeCatalogFilespaceVerification {
  NativeCatalogFilespaceError error=NativeCatalogFilespaceError::source_required;
  core::platform::Uuid object_uuid,filespace_uuid;
  std::size_t manifests=0;
  // NEW (P2): the reconcile class of the member the refusal names (consistent when the error is not reconcile_refused).
  FilespaceReconcileClass reconcile_class=FilespaceReconcileClass::consistent;
  bool ok() const noexcept{return error==NativeCatalogFilespaceError::none;}
};
// Catalog-to-selected-directory identity closure. NEW (P2, owner 2026-12-06 Q2): identity (database, filespace, profile, page size) stays exact; the
// DIRECTORY record is the authority for a member's current role/state, so the catalog state may differ from it only as one of the per-operation
// legal pairs (native_filespace_reconcile.hpp); this opener serves only CONSISTENT members and refuses any other class with its own code (the
// lifecycle worker, not the opener, resumes an interrupted operation). OLD: role AND state had to be equal.
// The directory was read under the same source fence as the captured catalog.
// Manifest validation flags remain declarations; this component does not
// perform repair, change lifecycle state, or issue startup/serving authority.
inline NativeCatalogFilespaceVerification VerifyNativeCatalogFilespaces(
    const storage::database::NativeCatalogCapture& capture,const core::platform::Uuid& database_object,
    std::span<core::platform::byte> workspace) noexcept {
  namespace c=core::catalog;using E=NativeCatalogFilespaceError;
  NativeCatalogFilespaceVerification out;
  const auto fail=[&](E error,core::platform::Uuid object={},core::platform::Uuid filespace={}){
    out.error=error;out.object_uuid=object;out.filespace_uuid=filespace;out.manifests=0;return out;};
  if(!capture.ok()||database_object.is_nil()||capture.filespaces().empty())return out;
  const auto members=capture.filespaces();
  if(workspace.size()<members.size()||!capture.DisjointWorkspace(std::as_bytes(workspace)))
    return fail(E::workspace_required);
  std::fill(workspace.begin(),workspace.begin()+members.size(),0);
  for(const auto& captured:capture.rows()){
    const auto& m=captured.row.metadata;const auto& h=m.record.header;
    if(h.deleted||h.kind!=c::CatalogRecordKind::filespace)continue;
    // NEW (P1): a locator row (own subtype under kind filespace) is not a manifest. It must bind (header, parent = the database object, role 1);
    // its relation to the slot that names it is closed after the manifests (below). The open verifier refuses a subtype it does not know.
    if(m.object_subtype==c::CatalogObjectSubtype::filespace_locator||c::IsCatalogFilespaceLocatorPayload(m.record.payload)){
      if(captured.role!=1||captured.row.provisional||m.object_subtype!=c::CatalogObjectSubtype::filespace_locator||
          !c::CatalogFilespaceLocatorMatchesMetadata(m)||h.parent_uuid.value!=database_object)
        return fail(E::locator_row_invalid,h.object_uuid.value);
      // A live locator row of a filespace the directory DOES know must be the very locator its slot names (the first filespace has none: its slot's
      // locator is nil, so a row for it is unclaimed). A row of a filespace with no slot is a creating or dropped member's: allowed here.
      const auto row=c::DecodeCatalogFilespaceLocatorView(m.record.payload);
      if(!row.ok())return fail(E::locator_row_invalid,h.object_uuid.value);
      const auto at=std::lower_bound(members.begin(),members.end(),row.record->filespace_uuid,
          [](const auto& member,const auto& value){return member.bootstrap.filespace_uuid<value;});
      if(at!=members.end()&&at->bootstrap.filespace_uuid==row.record->filespace_uuid&&at->locator_uuid!=row.record->locator_uuid)
        return fail(E::locator_row_unclaimed,h.object_uuid.value,row.record->filespace_uuid);
      continue;
    }
    const auto decoded=c::DecodeCatalogFilespaceRecord(m.record.payload);
    if(captured.role!=1||captured.row.provisional||!decoded.ok()||m.object_subtype!=scratchbird::core::catalog::CatalogObjectSubtype::filespace||
        h.parent_uuid.value!=database_object||!m.owning_schema_uuid.value.is_nil())
      return fail(E::invalid_manifest,h.object_uuid.value);
    const auto& manifest=*decoded.record;const auto id=manifest.filespace_uuid.value;
    if(manifest.database_uuid.value!=capture.source()->database_uuid)
      return fail(E::database_binding,h.object_uuid.value,id);
    const auto at=std::lower_bound(members.begin(),members.end(),id,
        [](const auto& member,const auto& value){return member.bootstrap.filespace_uuid<value;});
    if(at==members.end()||at->bootstrap.filespace_uuid!=id)return fail(E::unknown_filespace,h.object_uuid.value,id);
    const auto index=static_cast<std::size_t>(at-members.begin());
    if(workspace[index])return fail(E::duplicate_filespace,h.object_uuid.value,id);
    const bool primary=id==capture.source()->filespace_uuid;
    if(manifest.first_filespace!=primary||(primary&&(!manifest.startup_authority||
          !manifest.catalog_persistence_owner||!manifest.filespace_manifest_owner||!manifest.recovery_evidence_owner)))
      return fail(E::physical_binding,h.object_uuid.value,id);
    // Identity is exact equality; the directory is the authority for the current role.
    if(manifest.filespace_role!=at->bootstrap.filespace_role)return fail(E::role_mismatch,h.object_uuid.value,id);
    if(manifest.schema_version==2){
      if(manifest.page_size_profile_uuid!=at->bootstrap.page_size_profile_uuid)return fail(E::profile_mismatch,h.object_uuid.value,id);
      if(manifest.locator_uuid!=at->locator_uuid)return fail(E::locator_mismatch,h.object_uuid.value,id);
      if(manifest.shadow_of_uuid!=at->shadow_of_uuid)return fail(E::shadow_mismatch,h.object_uuid.value,id);
      if(manifest.creation_request_uuid!=at->creation_request_uuid)return fail(E::request_mismatch,h.object_uuid.value,id);
      if(manifest.physical_filespace_id!=at->physical_filespace_id)return fail(E::physical_id_mismatch,h.object_uuid.value,id);
    }
    // The state: the pair (catalog, directory) must be a legal one for a serving member. The member file's own verification is the
    // multi-device open (a later phase); here the file is the one the open already admitted for this directory record.
    const auto klass=ClassifyFilespace(static_cast<unsigned>(manifest.state),static_cast<unsigned>(at->bootstrap.lifecycle_state),
        FilespaceMemberStatus::verifies);
    if(klass!=FilespaceReconcileClass::consistent){out.reconcile_class=klass;return fail(E::reconcile_refused,h.object_uuid.value,id);}
    workspace[index]=1;++out.manifests;
  }
  // A locator row's filespace must have a manifest row (live, any state: a dropped member's tombstone stays).
  for(const auto& captured:capture.rows()){
    const auto& m=captured.row.metadata;const auto& h=m.record.header;
    if(h.deleted||h.kind!=c::CatalogRecordKind::filespace||m.object_subtype!=c::CatalogObjectSubtype::filespace_locator)continue;
    const auto row=c::DecodeCatalogFilespaceLocatorView(m.record.payload);
    bool named=false;
    for(const auto& other:capture.rows()){
      const auto& o=other.row.metadata;
      if(o.record.header.deleted||o.record.header.kind!=c::CatalogRecordKind::filespace||o.object_subtype!=c::CatalogObjectSubtype::filespace)continue;
      const auto manifest=c::DecodeCatalogFilespaceRecord(o.record.payload);
      if(manifest.ok()&&manifest.record->filespace_uuid.value==row.record->filespace_uuid){named=true;break;}
    }
    if(!named)return fail(E::locator_row_orphan,h.object_uuid.value,row.record->filespace_uuid);
  }
  // A locator the directory names must have its row (the first filespace has none).
  for(std::size_t i=0;i<members.size();++i){
    if(members[i].locator_uuid.is_nil())continue;
    bool found=false;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;const auto& h=m.record.header;
      if(h.deleted||h.kind!=c::CatalogRecordKind::filespace||m.object_subtype!=c::CatalogObjectSubtype::filespace_locator)continue;
      const auto r=c::DecodeCatalogFilespaceLocatorView(m.record.payload);
      if(r.ok()&&r.record->locator_uuid==members[i].locator_uuid&&r.record->filespace_uuid==members[i].bootstrap.filespace_uuid){found=true;break;}
    }
    if(!found)return fail(E::locator_row_missing,{},members[i].bootstrap.filespace_uuid);
  }
  for(std::size_t i=0;i<members.size();++i)if(!workspace[i])
    return fail(E::missing_manifest,{},members[i].bootstrap.filespace_uuid);
  out.error=E::none;return out;
}
} // namespace scratchbird::engine::internal_api
