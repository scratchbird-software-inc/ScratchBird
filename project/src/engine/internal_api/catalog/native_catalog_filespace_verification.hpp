// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_catalog_cohort_capture.hpp"
#include "catalog_filespace_record_codec.hpp"
#include "catalog_filespace_locator_codec.hpp"
#include "catalog_filespace_constants.hpp"
#include "native_filespace_reconcile.hpp"
#include "native_filespace_open_plan.hpp"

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
  locator_row_orphan,    // a live locator row names a filespace NO manifest row names (a dropped member keeps its manifest row as a tombstone, so a row never outlives it)
  // NEW (filespace catalog P3, owner 2026-12-06 Q23-Q25): the union of manifests and slots is classified by the open plan; one distinct cause each.
  member_not_supplied,   // a consistent serving non-shadow member the open did not supply (its `filespace_uuid` is the member)
  root_not_serving,      // the root's class is consistent but its directory state does not admit service
  locator_row_absent,    // a serving member to open names no locator row
  acknowledgement_unknown,  // the operator's accepted-unavailable list names a UUID that is no member
  acknowledgement_root,     // the list names the root, which can never be accepted as unavailable
  plan_failed            // the plan could not be built (allocation)
};
// The open's own view of the cohort (filespace catalog P3): who was supplied and who the operator accepted as unavailable, both as DATA.
struct NativeFilespaceOpenContext {
  std::span<const core::platform::Uuid> supplied;               // empty = every directory slot is supplied (callers that adopt a complete cohort)
  std::span<const core::platform::Uuid> accepted_unavailable;
};
struct NativeCatalogFilespaceVerification {
  NativeCatalogFilespaceError error=NativeCatalogFilespaceError::source_required;
  core::platform::Uuid object_uuid,filespace_uuid;
  std::size_t manifests=0;
  // NEW (P2): the reconcile class of the member the refusal names (consistent when the error is not reconcile_refused).
  FilespaceReconcileClass reconcile_class=FilespaceReconcileClass::consistent;
  // NEW (P3): the per-member outcome of the open (root first, then ascending UUID): a vector, not first-error-wins. Filled by ReportNativeCatalogFilespaces
  // (below, a separate allocating pass: this verification allocates nothing).
  std::vector<FilespaceMemberOutcome> members;
  bool degraded_shadow=false,restricted_acknowledged=false;
  bool ok() const noexcept{return error==NativeCatalogFilespaceError::none;}
};
// Catalog-to-selected-directory identity closure. NEW (P2, owner 2026-12-06 Q2): identity (database, filespace, profile, page size) stays exact; the
// DIRECTORY record is the authority for a member's current role/state, so the catalog state may differ from it only as one of the per-operation
// legal pairs (native_filespace_reconcile.hpp); this opener serves only CONSISTENT members and refuses any other class with its own code (the
// lifecycle worker, not the opener, resumes an interrupted operation). OLD: role AND state had to be equal.
// The directory was read under the same source fence as the captured catalog.
// Manifest validation flags remain declarations; this component does not
// perform repair, change lifecycle state, or issue startup/serving authority.
inline NativeCatalogFilespaceVerification VerifyNativeCatalogFilespacesImpl(
    const storage::database::NativeCatalogCapture& capture,const core::platform::Uuid& database_object,
    std::span<core::platform::byte> workspace,const NativeFilespaceOpenContext* context) {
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
    // NEW (P3): a manifest row WITHOUT a slot is no longer `unknown_filespace`: the pair (catalog row, absent slot) is classified below (add_started,
    // directory_behind, drop_slot_removed, dropped, ...); a duplicate of such a row is found there (no heap: the scan walks the rows).
    const bool primary=id==capture.source()->filespace_uuid;
    if(manifest.first_filespace!=primary||(primary&&(!manifest.startup_authority||
          !manifest.catalog_persistence_owner||!manifest.filespace_manifest_owner||!manifest.recovery_evidence_owner)))
      return fail(E::physical_binding,h.object_uuid.value,id);
    const auto at=std::lower_bound(members.begin(),members.end(),id,
        [](const auto& member,const auto& value){return member.bootstrap.filespace_uuid<value;});
    if(at==members.end()||at->bootstrap.filespace_uuid!=id)continue;  // no slot: classified after the rows (the pair table)
    {const auto index=static_cast<std::size_t>(at-members.begin());
     if(workspace[index])return fail(E::duplicate_filespace,h.object_uuid.value,id);
     workspace[index]=static_cast<core::platform::byte>(1+manifest.state);}  // the catalog state of this slot's manifest (state 1..15 -> 2..16; 0 = none)
    // Identity is exact equality; the directory is the authority for the current role.
    if(manifest.filespace_role!=at->bootstrap.filespace_role)return fail(E::role_mismatch,h.object_uuid.value,id);
    if(manifest.schema_version==2){
      if(manifest.page_size_profile_uuid!=at->bootstrap.page_size_profile_uuid)return fail(E::profile_mismatch,h.object_uuid.value,id);
      if(manifest.locator_uuid!=at->locator_uuid)return fail(E::locator_mismatch,h.object_uuid.value,id);
      if(manifest.shadow_of_uuid!=at->shadow_of_uuid)return fail(E::shadow_mismatch,h.object_uuid.value,id);
      if(manifest.creation_request_uuid!=at->creation_request_uuid)return fail(E::request_mismatch,h.object_uuid.value,id);
      if(manifest.physical_filespace_id!=at->physical_filespace_id)return fail(E::physical_id_mismatch,h.object_uuid.value,id);
    }
    // The state pair (catalog, directory) is classified for the whole union of manifests and slots after the rows (the open plan).
    ++out.manifests;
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
  // The union of manifests and slots, classified (P3), WITHOUT heap (this verifier allocates nothing): the table is DecideFilespaceMember. A slot's catalog state
  // was left in workspace[index] (state + 1; 0 = no manifest). OLD: a slot with no manifest was `missing_manifest`, a manifest with no slot `unknown_filespace`.
  const auto root=capture.source()->filespace_uuid;
  const auto supplied_context=context&&!context->supplied.empty();
  const auto is_supplied=[&](const core::platform::Uuid& id){
    if(!supplied_context)return true;
    for(const auto& s:context->supplied)if(s==id)return true;
    return false;};
  const auto is_accepted=[&](const core::platform::Uuid& id){
    if(!context)return false;
    for(const auto& a:context->accepted_unavailable)if(a==id)return true;
    return false;};
  const auto shadow_of=[](const storage::page::NativeFilespaceDirectoryRecord& r){
    return r.bootstrap.filespace_role==2||r.bootstrap.filespace_role==15||!r.shadow_of_uuid.is_nil();};
  const auto refuse_with=[&](const FilespaceMemberDecision& d,const core::platform::Uuid& id){
    using W=FilespaceRefusalReason;
    if(d.refusal==W::member_not_supplied)return fail(E::member_not_supplied,{},id);
    if(d.refusal==W::root_not_serving)return fail(E::root_not_serving,{},id);
    auto r=fail(E::reconcile_refused,{},id);r.reconcile_class=d.klass;return r;};
  const auto decide_slot=[&](std::size_t i){
    const auto& slot=members[i];
    const std::optional<unsigned> catalog=workspace[i]?std::optional<unsigned>(static_cast<unsigned>(workspace[i])-1):std::nullopt;
    const auto id=slot.bootstrap.filespace_uuid;
    return DecideFilespaceMember(catalog,static_cast<unsigned>(slot.bootstrap.lifecycle_state),id==root,shadow_of(slot),is_supplied(id),is_accepted(id),false);
  };
  // 1. the ROOT first (its refusal is the most specific one), 2. every other slot in ascending UUID order.
  for(std::size_t i=0;i<members.size();++i)if(members[i].bootstrap.filespace_uuid==root){
    const auto d=decide_slot(i);if(d.disposition==FilespaceDisposition::refused)return refuse_with(d,root);}
  for(std::size_t i=0;i<members.size();++i){
    if(members[i].bootstrap.filespace_uuid==root)continue;
    const auto d=decide_slot(i);if(d.disposition==FilespaceDisposition::refused)return refuse_with(d,members[i].bootstrap.filespace_uuid);
  }
  // 3. every manifest row with NO slot (add_started, directory_behind, drop_slot_removed, dropped, ...), after the slots; a duplicate is refused.
  {
    const auto find_slot=[&](const core::platform::Uuid& id){
      const auto at=std::lower_bound(members.begin(),members.end(),id,
          [](const auto& member,const auto& value){return member.bootstrap.filespace_uuid<value;});
      return at!=members.end()&&at->bootstrap.filespace_uuid==id;};
    std::size_t seen=0;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;const auto& h=m.record.header;
      if(h.deleted||h.kind!=c::CatalogRecordKind::filespace||m.object_subtype!=c::CatalogObjectSubtype::filespace)continue;
      const auto decoded=c::DecodeCatalogFilespaceRecord(m.record.payload);
      if(!decoded.ok()||find_slot(decoded.record->filespace_uuid.value))continue;
      const auto id=decoded.record->filespace_uuid.value;
      std::size_t earlier=0;
      for(const auto& other:capture.rows()){
        if(&other==&captured)break;
        const auto& o=other.row.metadata;
        if(o.record.header.deleted||o.record.header.kind!=c::CatalogRecordKind::filespace||o.object_subtype!=c::CatalogObjectSubtype::filespace)continue;
        const auto prior=c::DecodeCatalogFilespaceRecord(o.record.payload);
        if(prior.ok()&&prior.record->filespace_uuid.value==id)++earlier;
      }
      if(earlier)return fail(E::duplicate_filespace,h.object_uuid.value,id);
      ++seen;
      const auto d=DecideFilespaceMember(static_cast<unsigned>(decoded.record->state),std::nullopt,false,false,false,is_accepted(id),false);
      if(d.disposition==FilespaceDisposition::refused)return refuse_with(d,id);
    }
    (void)seen;
  }
  // 4. the acknowledgement names the root (never acceptable) or a UUID that is no member at all: refused.
  if(context)for(const auto& a:context->accepted_unavailable){
    if(a==root)return fail(E::acknowledgement_root,{},a);
    bool known=false;
    for(const auto& slot:members)if(slot.bootstrap.filespace_uuid==a){known=true;break;}
    if(!known)for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;
      if(m.record.header.deleted||m.record.header.kind!=c::CatalogRecordKind::filespace||m.object_subtype!=c::CatalogObjectSubtype::filespace)continue;
      const auto decoded=c::DecodeCatalogFilespaceRecord(m.record.payload);
      if(decoded.ok()&&decoded.record->filespace_uuid.value==a){known=true;break;}
    }
    if(!known)return fail(E::acknowledgement_unknown,{},a);
  }
  // A locator the directory names must have its row (the first filespace has none).
  for(std::size_t i=0;i<members.size();++i){
    if(members[i].locator_uuid.is_nil())continue;
    // Only a member this open serves needs its locator row (an orphan or a not-opened member's slot may name a locator whose row never committed).
    if(decide_slot(i).disposition!=FilespaceDisposition::admit)continue;
    bool found=false;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;const auto& h=m.record.header;
      if(h.deleted||h.kind!=c::CatalogRecordKind::filespace||m.object_subtype!=c::CatalogObjectSubtype::filespace_locator)continue;
      const auto r=c::DecodeCatalogFilespaceLocatorView(m.record.payload);
      if(r.ok()&&r.record->locator_uuid==members[i].locator_uuid&&r.record->filespace_uuid==members[i].bootstrap.filespace_uuid){found=true;break;}
    }
    if(!found)return fail(E::locator_row_missing,{},members[i].bootstrap.filespace_uuid);
  }
  out.error=E::none;return out;
}
inline NativeCatalogFilespaceVerification VerifyNativeCatalogFilespaces(
    const storage::database::NativeCatalogCapture& capture,const core::platform::Uuid& database_object,
    std::span<core::platform::byte> workspace,const NativeFilespaceOpenContext* context=nullptr) noexcept {
  try{return VerifyNativeCatalogFilespacesImpl(capture,database_object,workspace,context);}
  catch(...){NativeCatalogFilespaceVerification out;out.error=NativeCatalogFilespaceError::plan_failed;return out;}
}
// The per-member REPORT of the open (a vector: root first, then ascending UUID), built from the captured rows by the pure plan. Allocates (a report); the
// verification above does not. Never refuses: it describes what the verification already accepted.
inline FilespacePlan ReportNativeCatalogFilespaces(const storage::database::NativeCatalogCapture& capture,const NativeFilespaceOpenContext* context) noexcept {
  namespace c=core::catalog;
  FilespacePlan plan;
  try{
    std::vector<FilespaceManifestFact> manifests;std::vector<FilespaceLocatorFact> locators;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;const auto& h=m.record.header;
      if(h.deleted||h.kind!=c::CatalogRecordKind::filespace)continue;
      if(m.object_subtype==c::CatalogObjectSubtype::filespace_locator){
        const auto row=c::DecodeCatalogFilespaceLocatorView(m.record.payload);
        if(!row.ok())continue;
        FilespaceLocatorFact fact;fact.locator_uuid=row.record->locator_uuid;fact.filespace_uuid=row.record->filespace_uuid;fact.kind=row.record->locator_kind;
        fact.bytes.assign(row.record->locator_bytes.begin(),row.record->locator_bytes.end());locators.push_back(std::move(fact));
        continue;
      }
      const auto decoded=c::DecodeCatalogFilespaceRecord(m.record.payload);
      if(m.object_subtype==c::CatalogObjectSubtype::filespace&&decoded.ok())
        manifests.push_back({decoded.record->filespace_uuid.value,static_cast<unsigned>(decoded.record->state),decoded.record->locator_uuid});
    }
    std::vector<core::platform::Uuid> every;
    for(const auto& slot:capture.filespaces())every.push_back(slot.bootstrap.filespace_uuid);
    FilespacePlanInput input;
    input.directory=capture.filespaces();input.manifests=manifests;input.locators=locators;input.root=capture.source()->filespace_uuid;
    input.supplied=context&&!context->supplied.empty()?context->supplied:std::span<const core::platform::Uuid>(every);
    if(context)input.accepted_unavailable=context->accepted_unavailable;
    plan=PlanFilespaceMembers(input);
  }catch(...){plan=FilespacePlan{};}
  return plan;
}
} // namespace scratchbird::engine::internal_api
