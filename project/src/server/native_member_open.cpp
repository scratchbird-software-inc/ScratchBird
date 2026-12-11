// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_member_open.hpp"
#include "native_database_open_discovery.hpp"
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <new>
#include <sys/stat.h>

namespace scratchbird::server {
namespace {
namespace db=storage::database;namespace api=engine::internal_api;using Uuid=core::platform::Uuid;
std::array<unsigned char,16> Raw(const Uuid& u){std::array<unsigned char,16> a{};std::copy(u.bytes.begin(),u.bytes.end(),a.begin());return a;}
std::string Num(std::uint64_t v){return std::to_string(v);}
MemberRefusal Make(std::string code,const Uuid& member){
  MemberRefusal r;r.code=std::move(code);r.uuid_fields.emplace_back("filespace_uuid",Raw(member));return r;}
std::string Upper(const char* s){std::string o;for(;*s;++s)o.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(*s))));return o;}
}  // namespace

const char* ReconcileClassOpenCode(api::FilespaceReconcileClass c) noexcept {
  using R=api::FilespaceReconcileClass;
  switch(c){
    case R::nothing: return "DATABASE.OPEN_FILESPACE_RECONCILE_NOTHING";
    case R::consistent: return "DATABASE.OPEN_FILESPACE_RECONCILE_CONSISTENT";
    case R::add_started: return "DATABASE.OPEN_FILESPACE_RECONCILE_ADD_STARTED";
    case R::add_formatted: return "DATABASE.OPEN_FILESPACE_RECONCILE_ADD_FORMATTED";
    case R::add_catalog_ahead: return "DATABASE.OPEN_FILESPACE_RECONCILE_ADD_CATALOG_AHEAD";
    case R::state_catalog_ahead: return "DATABASE.OPEN_FILESPACE_RECONCILE_STATE_CATALOG_AHEAD";
    case R::drop_started: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROP_STARTED";
    case R::drop_directory_marked: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROP_DIRECTORY_MARKED";
    case R::drop_slot_removed: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROP_SLOT_REMOVED";
    case R::dropped: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROPPED";
    case R::orphan_member: return "DATABASE.OPEN_FILESPACE_RECONCILE_ORPHAN_MEMBER";
    case R::directory_behind: return "DATABASE.OPEN_FILESPACE_RECONCILE_DIRECTORY_BEHIND";
    case R::member_unverified: return "DATABASE.OPEN_FILESPACE_RECONCILE_MEMBER_UNVERIFIED";
    case R::ambiguous: return "DATABASE.OPEN_FILESPACE_RECONCILE_AMBIGUOUS";
  }
  return "DATABASE.OPEN_FILESPACE_RECONCILE_AMBIGUOUS";
}

bool PlanRefusal(const NativeFilespacePlanResult& plan,MemberRefusal& out) noexcept {
  try {
    const auto& p=plan.plan;
    if(p.root_acknowledged){out=Make("DATABASE.OPEN_ACKNOWLEDGEMENT_ROOT",{});out.uuid_fields.clear();return true;}
    if(!p.unknown_acknowledged.empty()){out=Make("DATABASE.OPEN_ACKNOWLEDGEMENT_UNKNOWN_MEMBER",p.unknown_acknowledged.front());return true;}
    if(p.first_refusal==static_cast<std::size_t>(-1))return false;
    const auto& m=p.members[p.first_refusal];
    using W=api::FilespaceRefusalReason;
    const char* code=m.refusal==W::locator_row_absent?"DATABASE.OPEN_FILESPACE_LOCATOR_UNRESOLVED"
        :m.refusal==W::root_not_serving?"DATABASE.OPEN_FILESPACE_ROOT_NOT_SERVING"
        :m.refusal==W::member_not_supplied?"DATABASE.OPEN_FILESPACE_MEMBER_NOT_SUPPLIED":ReconcileClassOpenCode(m.klass);
    out=Make(code,m.filespace_uuid);
    out.fields.emplace_back("reconcile_class",api::FilespaceReconcileClassName(m.klass));
    if(m.catalog_state)out.fields.emplace_back("catalog_state",Num(*m.catalog_state));
    if(m.directory_state)out.fields.emplace_back("directory_state",Num(*m.directory_state));
    return true;
  } catch(...) {out=MemberRefusal{};out.code="DATABASE.OPEN_FILESPACE_PLAN_FAILED";return true;}
}


NativeFilespacePlanResult ReadFilespacePlanPreAdoption(ServerProcessCryptoOwner& crypto,const std::shared_ptr<DatabaseOwnershipLock>& ownership,
    const std::string& root_path,const Uuid& database,const Uuid& root_filespace,std::uint32_t root_page_size,
    const db::NativeFixedRootMemoryLimits& limits,const db::NativeCatalogRelationMemoryLimits& catalog_limits,std::span<const Uuid> accepted) noexcept {
  namespace c=core::catalog;
  NativeFilespacePlanResult out;
  try {
    if(!ownership||!limits.maximum_backing_bytes||!limits.maximum_verification_image_bytes){out.error="invalid_request";return out;}
    storage::disk::FileDevice device;
    const auto served=device.OpenServed(ownership->ServedStorageLease(),root_path,storage::disk::FileOpenMode::open_existing_read_only);
    if(!served.ok()){out.error="root_device";return out;}
    const auto acquire=[&](std::size_t bytes,db::NativeStorageMemory& into)->bool{
      const auto operation=core::uuid::IssueRuntimeIdentityV7();const auto owner=core::uuid::IssueRuntimeIdentityV7();const auto context=core::uuid::IssueRuntimeIdentityV7();
      if(!operation||!owner||!context)return false;
      auto grant=crypto.AcquireNativeBootstrapResource({database,*operation,*owner,*context,bytes,NativeBootstrapMemoryKind::storage});
      if(!grant.ok())return false;
      const auto& request=grant.admission.resource->request();
      const db::NativeStorageMemoryBinding binding{Uuid{request.binary_ownership[core::memory::MemoryBinaryScopeKind::database]},Uuid{request.binary_operation_uuid},
          Uuid{request.binary_ownership[core::memory::MemoryBinaryScopeKind::owner]},Uuid{request.binary_ownership[core::memory::MemoryBinaryScopeKind::context]}};
      auto adopted=db::AdoptNativeStorageMemory(binding,grant.admission.resource);
      if(!adopted.ok())return false;
      into=std::move(adopted.memory);return true;
    };
    db::NativeStorageMemory workspace_memory,source_memory;
    if(!acquire(db::NativeCatalogVisibilityWorkspaceBytes(catalog_limits),workspace_memory)||!acquire(limits.maximum_backing_bytes,source_memory)){out.error="memory";return out;}
    auto prepared=db::PrepareNativeCatalogVisibilityRead(catalog_limits,workspace_memory,workspace_memory.binding());
    if(!prepared.ok()){out.error="visibility_workspace";return out;}
    const auto* profile=storage::disk::FindCanonicalFilespacePageProfileForSize(root_page_size);
    if(!profile){out.error="profile";return out;}
    const std::array<storage::disk::NativeFilespaceDevice,1> devices{{{root_filespace,profile->uuid,&device}}};
    auto source=db::AcquireNativeFixedRootMemoryLease(database,devices,root_filespace,limits,source_memory,source_memory.binding());
    if(!source.ok()){out.error="fixed_root_lease";out.source_error=static_cast<int>(source.error);return out;}
    const auto& lease=*source.lease;
    for(const auto& page:lease.directory().pages)for(const auto& record:page.directory.records)out.directory.push_back(record);
    out.source_generation=lease.identity().page_generation;out.root_set_generation=lease.identity().root_set_generation;
    // SB_FILESPACE_OPEN_PLAN_GENERATIONS (step 1): record what this plan is built from.
    out.generations.page_zero_generation=lease.identity().page_generation;out.generations.root_set_generation=lease.identity().root_set_generation;
    if(const auto* catalog_root=lease.Root(2)){out.generations.catalog_root_page=catalog_root->page_number;out.generations.catalog_root_generation=catalog_root->page_generation;}
    if(!lease.directory().pages.empty())out.generations.directory_generation=lease.directory().pages.front().directory.directory_generation;
    out.generations.directory_digest=DirectoryRecordsDigest(out.directory);
    if(const auto* directory_root=lease.Root(5))out.directory_root_page=directory_root->page_number;
    out.generations.next_local_transaction=lease.inventory().next_local_transaction_id;out.generations.next_commit_sequence=lease.inventory().next_commit_sequence;
    const auto rows=db::NativeCatalogVisibilityLeaseReader::ReadCommittedSelected(lease,2,1,limits.maximum_verification_image_bytes,prepared.workspace);
    if(!rows.ok()){out.error="catalog_rows";out.source_error=static_cast<int>(rows.error);return out;}
    std::vector<api::FilespaceManifestFact> manifests;std::vector<api::FilespaceLocatorFact> locators;
    for(const auto& row:rows.rows){
      const auto& m=row.metadata;
      if(m.record.header.deleted||m.record.header.kind!=c::CatalogRecordKind::filespace||row.provisional)continue;
      if(m.object_subtype==c::CatalogObjectSubtype::filespace_locator){
        const auto view=c::DecodeCatalogFilespaceLocatorView(m.record.payload);
        if(!view.ok()){out.error="locator_row";return out;}
        api::FilespaceLocatorFact fact;fact.locator_uuid=view.record->locator_uuid;fact.filespace_uuid=view.record->filespace_uuid;fact.kind=view.record->locator_kind;
        fact.bytes.assign(view.record->locator_bytes.begin(),view.record->locator_bytes.end());locators.push_back(std::move(fact));
        continue;
      }
      if(m.object_subtype!=c::CatalogObjectSubtype::filespace)continue;
      const auto manifest=c::DecodeCatalogFilespaceRecord(m.record.payload);
      if(!manifest.ok()){out.error="manifest_row";return out;}
      manifests.push_back({manifest.record->filespace_uuid.value,static_cast<unsigned>(manifest.record->state),manifest.record->locator_uuid});
    }
    api::FilespacePlanInput input;
    input.directory=out.directory;input.manifests=manifests;input.locators=locators;input.root=root_filespace;
    const std::array<Uuid,1> supplied{root_filespace};
    input.supplied=supplied;input.accepted_unavailable=accepted;input.discovery=true;
    out.plan=api::PlanFilespaceMembers(input);
    out.ok=out.plan.built;if(!out.ok)out.error="plan";
    return out;
  } catch(...) {out.ok=false;out.error="exception";return out;}
}

// SEARCH_KEY: SB_FILESPACE_MEMBER_OPEN_ONE (filespace catalog P4b). The per-member body of the multi-device open, shared by the open (below) and by the
// live admission of an added member (native_database_loop.cpp, PublishFilespaceAddNow): ONE opener, never a second one. Resolves the locator against the
// ROOT's directory, refuses a file already opened as another member (`seen`: device + inode), opens it read-write with its own exclusive native ownership
// (flock on its descriptor, no lock file) on the CALLING thread, discovers it and checks it against its directory slot. Read-only: writes nothing.
// OLD (P3): the same steps inline in the loop of OpenFilespaceMembers. NEW: that loop calls this function (behaviour unchanged).
OneMemberOpenResult OpenOneFilespaceMember(const std::string& root_path,const Uuid& database,const api::FilespaceMemberOutcome& m,
                                           const db::LocatorPolicy& policy,std::vector<MemberSeen>& seen){
  OneMemberOpenResult out;
  const auto resolved=db::ResolveLocator(root_path,m.locator_kind,std::span<const unsigned char>(m.locator_bytes.data(),m.locator_bytes.size()),policy);
  if(!resolved.ok()){
    out.refusal=Make(resolved.error==db::LocatorResolveError::not_found?std::string("DATABASE.OPEN_FILESPACE_MEMBER_MISSING")
                                                                          :"DATABASE.OPEN_FILESPACE_LOCATOR_"+Upper(db::LocatorResolveErrorName(resolved.error)),m.filespace_uuid);
    out.refusal.uuid_fields.emplace_back("locator_uuid",Raw(m.locator_uuid));
    out.refusal.fields.emplace_back("locator_kind",Num(m.locator_kind));
    out.cause=resolved.error==db::LocatorResolveError::not_found?OneMemberOpenCause::missing:OneMemberOpenCause::locator;
    return out;
  }
  for(const auto& s:seen)if(s.device==resolved.device&&s.inode==resolved.inode){
    out.refusal=Make("DATABASE.OPEN_FILESPACE_MEMBER_DUPLICATE_FILE",m.filespace_uuid);
    out.refusal.uuid_fields.emplace_back("other_filespace_uuid",Raw(s.member));
    out.cause=OneMemberOpenCause::identity;
    return out;
  }
  seen.push_back({resolved.device,resolved.inode,m.filespace_uuid});
  auto device=std::make_unique<storage::disk::FileDevice>();
  const auto opened=device->Open(resolved.path,storage::disk::FileOpenMode::open_existing,storage::disk::DatabaseFileOwnership::native_data_file);
  if(!opened.ok()){
    out.os_error=errno;  // captured before anything below can change it
    const auto& code=opened.diagnostic.diagnostic_code;
    const bool held=code.find("LOCK-HELD")!=std::string::npos,missing=code.find("OPEN-MISSING")!=std::string::npos;
    out.refusal=Make(held?"DATABASE.OPEN_FILESPACE_MEMBER_OWNERSHIP_DENIED"
                     :missing?"DATABASE.OPEN_FILESPACE_MEMBER_MISSING":"DATABASE.OPEN_FILESPACE_MEMBER_UNREADABLE",m.filespace_uuid);
    out.refusal.fields.emplace_back("device_code",code);
    out.cause=held?OneMemberOpenCause::ownership:missing?OneMemberOpenCause::missing:OneMemberOpenCause::open_failed;
    return out;
  }
  out.cause=OneMemberOpenCause::identity;  // every refusal below: the file is not the member its slot names
  const auto found=db::DiscoverNativeDatabaseOnOpenDevice(*device);
  if(!found.ok()){
    const bool unreadable=found.code.find("UNREADABLE")!=std::string::npos;
    // A page zero that declares more pages than the file holds is the page-zero reader's own capacity finding: a SHORT member, its own code.
    const bool shorter=found.code==std::string(db::kOpenPageZeroCapacityInvalidCode);
    out.refusal=Make(shorter?"DATABASE.OPEN_FILESPACE_MEMBER_CAPACITY_SHORTER":unreadable?"DATABASE.OPEN_FILESPACE_MEMBER_UNREADABLE":"DATABASE.OPEN_FILESPACE_MEMBER_NOT_A_DATABASE",m.filespace_uuid);
    out.refusal.fields.emplace_back("discovery_code",found.code);
    if(unreadable)out.cause=OneMemberOpenCause::open_failed;
    return out;
  }
  const auto& zero=*found.page_zero;const auto& b=zero.bootstrap;
  if(b.database_uuid!=database){out.refusal=Make("DATABASE.OPEN_FILESPACE_MEMBER_DATABASE_MISMATCH",m.filespace_uuid);return out;}
  if(b.filespace_uuid!=m.filespace_uuid){
    out.refusal=Make("DATABASE.OPEN_FILESPACE_MEMBER_IDENTITY_MISMATCH",m.filespace_uuid);
    out.refusal.uuid_fields.emplace_back("found_filespace_uuid",Raw(b.filespace_uuid));return out;}
  if(b.page_size_profile_uuid!=m.profile_uuid){
    out.refusal=Make("DATABASE.OPEN_FILESPACE_MEMBER_PROFILE_MISMATCH",m.filespace_uuid);
    out.refusal.uuid_fields.emplace_back("found_profile_uuid",Raw(b.page_size_profile_uuid));return out;}
  if(b.page_size_bytes!=m.page_size_bytes){
    out.refusal=Make("DATABASE.OPEN_FILESPACE_MEMBER_PAGE_SIZE_MISMATCH",m.filespace_uuid);
    out.refusal.fields.emplace_back("directory_page_size",Num(m.page_size_bytes));out.refusal.fields.emplace_back("member_page_size",Num(b.page_size_bytes));return out;}
  if(found.extent.observed&&found.extent.observed_bytes<found.extent.declared_bytes){
    out.refusal=Make("DATABASE.OPEN_FILESPACE_MEMBER_CAPACITY_SHORTER",m.filespace_uuid);
    out.refusal.fields.emplace_back("declared_bytes",Num(found.extent.declared_bytes));out.refusal.fields.emplace_back("observed_bytes",Num(found.extent.observed_bytes));return out;}
  if(zero.total_pages<m.floor_pages){
    out.refusal=Make("DATABASE.OPEN_FILESPACE_MEMBER_CAPACITY_BELOW_FLOOR",m.filespace_uuid);
    out.refusal.fields.emplace_back("floor_pages",Num(m.floor_pages));out.refusal.fields.emplace_back("page_zero_total_pages",Num(zero.total_pages));return out;}
  out.stamp.filespace_uuid=m.filespace_uuid;out.stamp.stamped_role=b.filespace_role;out.stamp.stamped_state=b.lifecycle_state;
  out.stamp.page_zero_total_pages=zero.total_pages;out.stamp.file_bytes=found.extent.observed_bytes;
  out.size={b.page_size_bytes,zero.total_pages};
  out.device=std::move(device);out.cause=OneMemberOpenCause::none;out.ok=true;
  return out;
}

MemberOpenResult OpenFilespaceMembers(const std::string& root_path,const Uuid& database,const NativeFilespacePlanResult& plan,
                                      const db::LocatorPolicy& policy) noexcept {
  MemberOpenResult out;
  try {
    // Every directory slot except the root, in plan order; the exact complement of what is supplied goes to the adoption.
    std::vector<MemberSeen> seen;
    struct stat root_stat{};
    if(::stat(root_path.c_str(),&root_stat)==0)seen.push_back({static_cast<std::uint64_t>(root_stat.st_dev),static_cast<std::uint64_t>(root_stat.st_ino),Uuid{}});
    // The root's UUID for the duplicate vector: the plan's root is members.front() when the root has a slot.
    Uuid root_uuid;
    for(const auto& m:plan.plan.members)if(m.is_root){root_uuid=m.filespace_uuid;break;}
    if(!seen.empty())seen.front().member=root_uuid;
    for(const auto& m:plan.plan.members){
      if(m.disposition!=api::FilespaceDisposition::needs_open)continue;
      auto one=OpenOneFilespaceMember(root_path,database,m,policy,seen);
      if(!one.ok){out.refusal=std::move(one.refusal);return out;}
      out.stamps.push_back(one.stamp);out.sizes.push_back(one.size);
      out.supplied.push_back(m.filespace_uuid);out.devices.push_back(std::move(one.device));
    }
    for(const auto& r:plan.directory){
      const auto& id=r.bootstrap.filespace_uuid;
      if(id==root_uuid||std::find(out.supplied.begin(),out.supplied.end(),id)!=out.supplied.end())continue;
      out.unsupplied.push_back(id);
    }
    out.seen=std::move(seen);
    out.ok=true;
  } catch(...) {
    out=MemberOpenResult{};out.refusal.code="DATABASE.OPEN_FILESPACE_MEMBER_RESOURCE_EXHAUSTED";
  }
  return out;
}
}  // namespace scratchbird::server
