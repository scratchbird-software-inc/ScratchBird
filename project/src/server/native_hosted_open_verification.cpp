// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_OPEN_VERIFICATION_READ_ONLY (owner direction 2026-11-05).
// Read-only verification of the primary database file on open: L5's first
// startup duty. It runs before any startup transaction exists and writes
// nothing (no publication, phase record, allocation or repair), because
// writing to a corrupt database may corrupt it further. Each check is the
// integrity check the startup transaction's storage scans perform, compared
// against the file as this open selected it instead of against that
// transaction's own state. Spec: SB_DRIFT_STARTUP_VERIFICATION_NON_ALTERING.
#include "native_hosted_database_runtime.hpp"
#include "native_allocation_lease_reader.hpp"
#include "native_horizon_root.hpp"
#include "engine/internal_api/catalog/native_catalog_policy_snapshot_resolution.hpp"
#include "native_retention_root.hpp"
#include "transaction/mga/transaction_horizon_projection.hpp"
#include "transaction_inventory_reader.hpp"
#include "session_ledger_chain.hpp"
#include "audit_chain.hpp"
#include "catalog_audit_chain_anchor.hpp"
#include "native_hosted_careful_write_sink.hpp"
#include "native_resource_content_page.hpp"
#include "catalog_resource_artifacts.hpp"
#include "resource_artifact_content_codec.hpp"
#include "unicode_collation.hpp"
#include "unicode_normalization.hpp"
#include "hash_digest.hpp"
#include "hash_digest_parts.hpp"
#include <map>
#include <set>
#include "engine/internal_api/verification/native_startup_catalog_allocation.hpp"
#include "engine/internal_api/verification/native_startup_root_allocation.hpp"
#include "engine/internal_api/verification/native_startup_initial_control_allocation.hpp"
#include <memory>

namespace scratchbird::server {
namespace {
namespace api=engine::internal_api;namespace db=storage::database;namespace disk=storage::disk;
namespace page=storage::page;namespace mga=transaction::mga;
using VE=NativeOpenVerificationError;using VS=NativeOpenVerificationStage;
using byte=core::platform::byte;using u64=core::platform::u64;
// The same classification the snapshot projection uses (native_snapshot_inventory.hpp).
bool ActiveState(mga::TransactionState s) noexcept {
  return s==mga::TransactionState::active||s==mga::TransactionState::read_only_active;
}
bool UncertainState(mga::TransactionState s) noexcept {
  using S=mga::TransactionState;
  return s==S::created||s==S::preparing||s==S::prepared||s==S::committing||s==S::rolling_back||s==S::limbo||s==S::recovering;
}
// A read that cannot decode the file's own structures is a finding. I/O,
// memory, hash-provider, custody and authority refusals are operational, not
// evidence of damage, so their cause is looked for first, in every
// diagnostic the read carries.
VE SourceRefusal(const db::NativeOwnedSourceDiagnostics& d,db::NativeWriterError writer) noexcept {
  using S=db::NativeOwnedSourceError;
  using B=disk::FilespaceBootstrapError;using A=page::NativeAllocationError;
  using D=page::NativeDirectoryError;using I=page::NativeInventoryError;using T=disk::RouteSourceTransitionError;
  switch(d.error){
    case S::none:return writer==db::NativeWriterError::none?VE::none:VE::source_failure;
    case S::resource_exhausted:case S::memory_failure:case S::memory_required:return VE::memory_failure;
    case S::io_failure:return VE::io_failure;
    case S::invalid_request:return VE::invalid_request;
    case S::device_ownership:case S::lock_failure:case S::withdrawn:case S::wrong_process:case S::route_admission:
      return VE::source_failure;
    default:break; // bootstrap_failure, source_failure, incomplete_cohort: classify by cause
  }
  // SB_NATIVE_FIXED_ROOT_READ: a read through page zero's fixed roots.
  using F=db::NativeFixedRootMemoryError;using Z=disk::FilespacePageZeroError;
  switch(d.fixed_root_error){
    case F::io_failure:return VE::io_failure;
    case F::memory_binding_failure:case F::memory_allocation_failure:case F::resource_exhausted:return VE::memory_failure;
    case F::invalid_request:case F::invalid_device:case F::lock_failure:case F::encrypted_requires_authority:return VE::source_failure;
    default:break; // none, or a finding about the file: classified by cause
  }
  if(d.page_zero_error==Z::io_failure)return VE::io_failure;
  if(d.page_zero_error==Z::resource_exhausted)return VE::memory_failure;
  if(d.page_zero_error==Z::hash_provider_failure)return VE::crypto_failure;
  if(d.page_zero_error==Z::device_not_open||d.page_zero_error==Z::invalid_backing)return VE::source_failure;
  if(d.bootstrap_error==B::io_failure||d.allocation_error==A::io_failure||d.directory_error==D::io_failure||
      d.inventory_error==I::io_failure||d.route_error==T::io_failure)return VE::io_failure;
  if(d.bootstrap_error==B::resource_exhausted||d.allocation_error==A::resource_exhausted||d.directory_error==D::resource_exhausted||
      d.inventory_error==I::resource_exhausted||d.route_error==T::resource_exhausted)return VE::memory_failure;
  if(d.bootstrap_error==B::hash_provider_failure||
      d.allocation_error==A::hash_failure||d.directory_error==D::hash_failure||d.inventory_error==I::hash_failure)return VE::crypto_failure;
  if(d.bootstrap_error==B::device_not_open||d.route_error!=T::none||
      d.allocation_error==A::cluster_requires_authority||d.allocation_error==A::invalid_workspace||
      d.directory_error==D::invalid_backing||d.inventory_error==I::encrypted_requires_crypto_authority||
      d.inventory_error==I::invalid_backing)return VE::source_failure;
  return VE::finding;
}
// The same rule for one filespace's allocation-chain read.
VE ChainRefusal(const db::NativeAllocationLeaseReadResult& r) noexcept {
  using L=db::NativeAllocationLeaseError;using A=page::NativeAllocationError;
  if(r.chain_error==A::io_failure||!r.io_status.ok())return VE::io_failure;
  switch(r.error){
    case L::memory_failure:case L::resource_exhausted:return VE::memory_failure;
    case L::hash_failure:return VE::crypto_failure;
    case L::lock_failure:return VE::source_failure;
    case L::invalid_request:return VE::invalid_request;
    default:break;
  }
  if(r.chain_error==A::resource_exhausted||r.chain_error==A::invalid_workspace)return VE::memory_failure;
  if(r.chain_error==A::hash_failure)return VE::crypto_failure;
  if(r.chain_error==A::cluster_requires_authority)return VE::source_failure;
  return VE::finding;
}
} // namespace

// SEARCH_KEY: SB_OPEN_STAGE_MODEL (P5a-1): the verification's one workspace grant: one source read plus the largest per-stage scratch (the allocation-chain
// workspace, or one page-zero region image with the root array). `maximum_page` = the largest page size of the captured filespaces. 0 = invalid.
std::size_t NativeHostedDatabaseRuntime::OpenVerificationWorkspaceBytes(const NativeOpenVerificationLimits& limits,std::size_t maximum_page) noexcept {
  if(!maximum_page)return 0;
  const std::size_t maximum_image=disk::FilespacePageZeroRegionBytes(maximum_page);
  constexpr std::size_t root_slots=32;
  const std::size_t roots_bytes=root_slots*sizeof(disk::FilespaceRootReference);
  const std::size_t slack=4*alignof(std::max_align_t);
  if(!limits.fixed_root.maximum_backing_bytes||!limits.fixed_root.maximum_verification_image_bytes||
      limits.map_backing_bytes<maximum_page||maximum_image>SIZE_MAX-roots_bytes-slack)return 0;
  if(limits.map_backing_bytes>SIZE_MAX-slack)return 0;
  const auto scratch=std::max<std::size_t>(limits.map_backing_bytes,maximum_image+roots_bytes)+slack;
  if(limits.fixed_root.maximum_backing_bytes>SIZE_MAX-scratch)return 0;
  return limits.fixed_root.maximum_backing_bytes+scratch;
}

NativeOpenVerificationResult NativeHostedDatabaseRuntime::VerifyStartupDatabaseFile(
    CredentialRead& read,const NativeOpenVerificationLimits& limits) noexcept {
  using db::SameReadSource;
  NativeOpenVerificationResult result;
  const auto fail=[&](VE error,VS stage){result.error=error;result.stage=stage;result.observation.reset();return result;};
  read.CheckOwner();
  // Verification precedes the startup transaction. Once one exists, this
  // read-only verification is no longer the first duty and cannot run.
  if(read.mutating_||(read.owner_&&read.owner_->entering_))return fail(VE::busy,VS::none);
  if(!read.ok()||!read.owner_)return fail(VE::not_ready,VS::none);
  if(read.open_verification_){result.error=VE::none;result.stage=VS::complete;result.observation=read.open_verification_;return result;}
  auto& credential=*read.credentials_->comparison->lease;
  if(credential.has_selected_source()||!credential.has_retained_operation()||!read.anchored()||!read.authentication_||
      !read.catalog_metadata_.ok()||!read.verification_policies_.ok()||
      !read.catalogs_.ok()||!read.catalog_capture_.has_physical_pages())return fail(VE::not_ready,VS::none);
  const auto& genesis_source=read.catalog_capture_.source();
  const auto captured=read.catalog_capture_.inventory();
  if(!genesis_source||!captured||!SameReadSource(*genesis_source,*read.verification_policies_.source))
    return fail(VE::source_mismatch,VS::none);
  const auto& genesis=*genesis_source;
  auto& self=*read.owner_;
  const auto files=read.catalog_capture_.filespaces();
  std::size_t maximum_page=0;
  for(const auto& file:files){const auto* profile=disk::FindCanonicalFilespacePageProfile(file.bootstrap.page_size_profile_uuid);
    if(!profile||profile->page_size_bytes!=file.bootstrap.page_size_bytes)return fail(VE::source_mismatch,VS::none);
    maximum_page=std::max<std::size_t>(maximum_page,profile->page_size_bytes);
  }
  if(files.empty()||!maximum_page)return fail(VE::source_mismatch,VS::none);
  // NEW: the page-zero image is the whole region (2 pages at 4096); OLD: one page (maximum_page).
  const std::size_t maximum_image=disk::FilespacePageZeroRegionBytes(maximum_page);
  // One source read plus the largest per-stage scratch: the allocation-chain
  // workspace, or one page image with the page-zero root array.
  constexpr std::size_t root_slots=32;
  const std::size_t roots_bytes=root_slots*sizeof(disk::FilespaceRootReference);
  const std::size_t slack=4*alignof(std::max_align_t);
  if(!limits.fixed_root.maximum_backing_bytes||!limits.fixed_root.maximum_verification_image_bytes||
      limits.map_backing_bytes<maximum_page||maximum_image>SIZE_MAX-roots_bytes-slack)return fail(VE::invalid_request,VS::none);
  // OLD: scratch = max(map backing, image + roots) + slack and workspace = fixed-root backing + scratch, inline. NEW (P5a-1, SB_OPEN_STAGE_MODEL): the one
  // helper below (the open's stage model reads the same figure).
  const auto workspace=OpenVerificationWorkspaceBytes(limits,maximum_page);
  if(!workspace)return fail(VE::invalid_request,VS::none);
  for(const auto& policy:read.verification_policies_.bodies)
    // OLD: policy.maximum_work_bytes < workspace.  NEW (growth S5(d)): the file-derived chain part (counted in the fixed-root backing and in the map backing,
    // so twice) is exempt from the stored policy's bound.
    if(policy.maximum_work_bytes+2*static_cast<u64>(limits.chain_backing_bytes)<workspace||policy.maximum_scan_pages<files.size()+1)return fail(VE::policy_refused,VS::none);
  const auto& config=*read.configuration_.configuration;
  if(!self.process_->HasNativeDatabaseAllocationBehavior(self.database_,config.memory,config.memory_version_uuid))
    return fail(VE::memory_failure,VS::none);
  const auto cancelled=[&]{return read.inputs_->request.credential.stop.stop_requested()||read.inputs_->request.source.stop.stop_requested();};
  if(cancelled())return fail(VE::cancelled,VS::none);
  auto allocation=self.Acquire(workspace,NativeBootstrapMemoryKind::storage);
  if(!allocation.ok())return fail(VE::memory_failure,VS::none);
  auto adopted=db::AdoptNativeStorageMemory(StorageBinding(*allocation.admission.resource),allocation.admission.resource);
  if(!adopted.ok())return fail(VE::memory_failure,VS::none);
  auto& memory=adopted.memory;
  read.mutating_=true;self.entering_=true;
  struct Leave{bool& reading;bool& hosting;~Leave(){reading=false;hosting=false;}}leave{read.mutating_,self.entering_};
  auto& operation=credential.retained_operation_;
  NativeOpenVerificationObservation observed;observed.workspace_bytes=workspace;
  std::vector<std::pair<u64,Uuid>> audit_allocated;  // SB_AUDIT_CHAIN_OPEN: every allocated 0x0518 page (number, owner), from the allocation stage
  // SB_NATIVE_RESOURCE_ARTIFACTS: every allocated 0x0014 page's record, by page number, from the allocation stage (the primary's chain).
  std::map<u64,page::NativeAllocationRecord> resource_allocated;
  VE error=VE::memory_failure;VS stage=VS::identity;
  db::NativeOwnedSourceError source_error=db::NativeOwnedSourceError::none;
  const auto refuse=[&](const auto& source){source_error=source.error;error=SourceRefusal(source,source.writer_error);};
  // SB_NATIVE_FIXED_ROOT_READ: every stage reads page zero's fixed roots.
  // Page zero carries no digest: each content page read here is checked by
  // its own seal when decoded, and bound to its allocation record and common
  // header. No checkpoint, selector, watermark or horizon page is read; the
  // horizons are checked against the counters the first transaction-state
  // page stores.
  const db::NativeFixedRootMemoryLimits fixed_limits{limits.fixed_root.maximum_verification_image_bytes,
      limits.fixed_root.maximum_backing_bytes};
  const auto same_source=[&](const db::NativeFixedRootIdentity& id){
    return read.page_zero_anchor_&&id==*read.page_zero_anchor_&&
        SameReadSource(db::NativeReadSourceIdentityFromFixedRoot(id),genesis);
  };
  // One root's page, its common header bound to the root and its allocation
  // record; the caller's decode checks the page's own seal.
  const auto load_root=[&](const disk::FilespaceRootReference& root,const page::NativeAllocationRecord& owner,
      std::span<byte> buffer,u64& bytes_read)->std::span<const byte>{
    if(cancelled()){error=VE::cancelled;return {};}
    const auto* profile=disk::FindCanonicalFilespacePageProfile(root.page_size_profile_uuid);
    if(!profile||profile->page_size_bytes>buffer.size()||root.page_number>UINT64_MAX/profile->page_size_bytes){
      error=VE::source_mismatch;return {};}
    auto bytes=buffer.first(profile->page_size_bytes);
    const auto io=operation.ReadAtBounded(root.filespace_uuid,root.page_size_profile_uuid,
        root.page_number*u64{profile->page_size_bytes},bytes);
    if(!io.ok()){error=VE::io_failure;return {};}
    bytes_read+=bytes.size();
    const disk::NativeCommonPageHeaderBinding binding{{self.database_,root.filespace_uuid,root.page_size_profile_uuid},
        root.page_number,root.page_generation,root.page_type,owner.page_uuid};
    if(!disk::DecodeNativeCommonPageHeader(bytes.data(),128,&binding).ok()){error=VE::finding;return {};}
    return bytes;
  };
  // SB_PAGE_ZERO_RESOURCE_RESERVATION (owner ruling D, 2026-12-16): the primary page zero's resource figure (KiB), checked against the rows below.
  std::uint32_t primary_resource_kib=0;
  const auto verify_fixed_root=[&]{
    // Identity: every filespace's page zero against the directory, and the
    // system-state page (page-zero kind 1) against its allocation and creator.
    {
      stage=VS::identity;
      auto arena=memory.CreateArena(memory.binding(),maximum_image+roots_bytes+slack,maximum_page);
      if(!arena.ok())return;
      const auto image_block=arena.arena.Allocate(maximum_image,maximum_page);
      const auto roots_block=arena.arena.Allocate(roots_bytes,alignof(disk::FilespaceRootReference));
      if(!image_block.ok()||!roots_block.ok())return;
      auto* roots=static_cast<disk::FilespaceRootReference*>(roots_block.pointer);std::uninitialized_value_construct_n(roots,root_slots);
      auto source=operation.ObserveFixedRootWithMemory(fixed_limits,memory,memory.binding());
      if(!source.ok()){refuse(source);return;}
      const auto& o=source.observation;
      if(!same_source(o.identity())){error=VE::source_mismatch;return;}
      const auto& inventory=o.inventory();
      if(inventory.next_local_transaction_id!=captured->inventory.next_local_transaction_id||
          inventory.next_commit_sequence!=captured->inventory.next_commit_sequence||
          inventory.entries.size()!=captured->inventory.entries.size()){error=VE::source_mismatch;return;}
      api::NativeStartupStorageIdentityObservation identity;
      identity.source=genesis;identity.workspace_bytes=workspace;
      identity.physical_bytes_read=source.physical_bytes_read;
      std::size_t supplied_slots=0;
      for(const auto& directory_page:o.directory().pages)for(const auto& file:directory_page.directory.records){
        if(cancelled()){error=VE::cancelled;return;}
        const auto& b=file.bootstrap;
        // Filespace catalog P3: a slot this open did not supply (detached, dropped, shadow, orphan, acknowledged unavailable) stays DATA: its page zero is
        // not read here (it has no device in the cohort). The catalog verification decided, member by member, that this is allowed.
        if(std::find(self.supplied_.begin(),self.supplied_.end(),b.filespace_uuid)==self.supplied_.end())continue;
        ++supplied_slots;
        const auto expected=std::find_if(files.begin(),files.end(),[&](const auto& f){return f.bootstrap.filespace_uuid==b.filespace_uuid;});
        if(expected==files.end()||expected->bootstrap.page_size_profile_uuid!=b.page_size_profile_uuid||b.page_size_bytes>maximum_page||
            b.database_uuid!=self.database_||b.flags){error=VE::source_mismatch;return;}
        std::span<byte> image{static_cast<byte*>(image_block.pointer),disk::FilespacePageZeroRegionBytes(b.page_size_bytes)};  // OLD: b.page_size_bytes
        const auto io=operation.ReadAtBounded(b.filespace_uuid,b.page_size_profile_uuid,0,image);
        if(!io.ok()){error=VE::io_failure;return;}
        identity.physical_bytes_read+=image.size();
        const disk::FilespaceBootstrapBinding binding{self.database_,b.filespace_uuid,b.page_size_profile_uuid};
        const auto zero=disk::DecodeFilespacePageZeroInto(image,{roots,root_slots},&binding);
        if(!zero.ok()){error=VE::finding;return;}
        const auto& z=*zero.record;
        // SB_CLARIFY_PAGE_ZERO_GENERATION_AT_MOST (growth S5, owner decision 7): OLD page zero's generations and total had to equal the directory
        // record's; NEW the record (written once by the create) may be older: page zero's values are no smaller.
        if(z.page_uuid!=file.page_zero_uuid||z.page_generation<file.page_zero_generation||z.root_set_generation<file.root_set_generation||
            z.total_pages<file.total_pages||z.bootstrap.flags!=b.flags||z.bootstrap.checksum_profile_uuid!=b.checksum_profile_uuid||
            z.bootstrap.encryption_profile_uuid!=b.encryption_profile_uuid||z.bootstrap.durable_format_generation!=b.durable_format_generation){error=VE::finding;return;}
        // SB_CLARIFY_FILESPACE_STATE_AUTHORITY (filespace catalog P2, owner 2026-12-06 Q2): the DIRECTORY record is the authority for the member's current
        // role and state; the member's own stamp is informational and only has to be a registered code (the page-zero decode above refuses an
        // unregistered one). OLD: z.bootstrap.filespace_role != b.filespace_role || z.bootstrap.lifecycle_state != b.lifecycle_state refused the open.
        if(b.filespace_uuid==self.primary_){
          // The page zero read now is the one the source was taken from.
          if(z.page_uuid!=o.identity().page_zero_uuid||z.page_generation!=o.identity().page_generation||
              z.root_set_generation!=o.identity().root_set_generation){error=VE::source_mismatch;return;}
          identity.primary_filespace_uuid=b.filespace_uuid;identity.primary_page_uuid=z.page_uuid;
          identity.primary_profile_uuid=b.page_size_profile_uuid;identity.primary_page_generation=z.page_generation;
          primary_resource_kib=z.resource_reservation_kib;
          if(z.roots.size()>identity.primary_roots.size()){error=VE::invalid_request;return;}
          // SB_NATIVE_ROOT_SET (owner Q3 ratified 2026-12-01; OLD: only kinds 1-8 were required): the name trees (22, 23)
          // and the comment tree (24) are required beside them; the create writes all three.
          {
            std::uint32_t kinds=0;
            for(const auto& r:z.roots)kinds|=std::uint32_t{1}<<r.kind;
            constexpr std::uint32_t tree_roots=(std::uint32_t{1}<<22)|(std::uint32_t{1}<<23)|(std::uint32_t{1}<<24);
            if((kinds&tree_roots)!=tree_roots){result.missing_root_kinds=tree_roots&~kinds;error=VE::root_set_incomplete;return;}
            // Owner 2026-12-01: kind 10 (retention pin root) is required as well, with its own code.
            if(!(kinds&(std::uint32_t{1}<<10))){result.missing_root_kinds=std::uint32_t{1}<<10;error=VE::retention_root_missing;return;}
          }
          std::copy(z.roots.begin(),z.roots.end(),identity.primary_roots.begin());identity.primary_root_count=z.roots.size();
        }
        ++identity.filespaces;++identity.identity_pages;
      }
      if(identity.filespaces!=supplied_slots||supplied_slots!=self.supplied_.size()){error=VE::source_mismatch;return;}
      if(cancelled()){error=VE::cancelled;return;}
      const auto* target=o.Root(1);
      if(!target||target->page_type!=8){error=VE::finding;return;}
      const auto allocated=api::FindNativeStartupRootAllocation(o.allocation(),*target);
      if(!allocated||!allocated->creator_operation_uuid.is_nil()){error=VE::finding;return;}
      const auto state_image=load_root(*target,*allocated,{static_cast<byte*>(image_block.pointer),maximum_page},
          identity.physical_bytes_read);
      if(state_image.empty())return;
      // SB_MGA_DATABASE_STATE (owner 2026-11-07): the database's administrative
      // mode. Any valid mode verifies; whether a mode admits service is the
      // server's decision after verification, not a finding here.
      const auto decoded=db::DecodeNativeDatabaseStateValue(state_image);
      if(!decoded.ok()){error=VE::finding;return;}
      const auto& state=*decoded.state;
      if(state.object_uuid!=target->object_uuid||state.creator_transaction_uuid!=allocated->creator_transaction_uuid||
          state.creator_local_transaction_id!=allocated->creator_local_transaction_id){error=VE::finding;return;}
      const auto creator=std::find_if(inventory.entries.begin(),inventory.entries.end(),[&](const auto& e){
        return e.identity.local_id.value==state.creator_local_transaction_id;});
      if(creator==inventory.entries.end()||creator->identity.transaction_uuid.value!=state.creator_transaction_uuid||
          creator->identity.scope!=mga::TransactionScope::local_node||!mga::HasCommittedInventoryOutcome(*creator)){error=VE::finding;return;}
      identity.system_state=state;++identity.identity_pages;
      observed.identity=identity;
    }
    // Allocation: every filespace's allocation chain covers the captured
    // catalog pages and the creator's pages; unreachable ones are wasted.
    {
      stage=VS::allocation;
      auto maps=db::PrepareNativeAllocationRead(limits.map_backing_bytes,memory,memory.binding());
      if(!maps.ok()){error=VE::memory_failure;return;}
      auto source=operation.ReadFixedRootWithMemory(fixed_limits,memory,memory.binding());
      if(!source.ok()){refuse(source);return;}
      const auto& lease=source.lease.source();
      if(!same_source(lease.identity())){error=VE::source_mismatch;return;}
      api::NativeStartupStorageScanObservation scan;scan.source=genesis;
      scan.physical_bytes_read=source.physical_bytes_read;
      u64 growth_factor=1;
      for(const auto& directory_page:lease.directory().pages)for(const auto& member:directory_page.directory.records){
        if(cancelled()){error=VE::cancelled;return;}
        if(std::find(self.supplied_.begin(),self.supplied_.end(),member.bootstrap.filespace_uuid)==self.supplied_.end())continue;  // data only (P3)
        ++scan.filespaces;
        const auto chain=db::NativeAllocationLeaseReader::Read(lease,member.bootstrap.filespace_uuid,
            limits.fixed_root.maximum_verification_image_bytes,maps.workspace);
        if(!chain.ok()){error=ChainRefusal(chain);return;}
        // Filespace catalog P3: the catalog and the creator's control pages live in the ACTIVE PRIMARY (the bootstrap closure stays there), so those two
        // closures are checks of the primary's chain; a secondary member's chain was read and structurally validated above, and counts toward capacity.
        if(member.bootstrap.filespace_uuid==self.primary_){
          const auto coverage=api::CheckNativeStartupCatalogAllocation(read.catalog_capture_,chain.chain);
          if(!coverage.ok()){error=VE::finding;return;}
          const auto initial=api::CheckNativeStartupInitialControlAllocation(read.catalog_capture_,observed.identity,chain.chain);
          if(!initial.ok()){error=VE::finding;return;}
          for(const auto& map_image:chain.chain.pages)for(const auto& allocation_record:map_image.map.records)
          {
            if(allocation_record.page_type==0x518)audit_allocated.emplace_back(allocation_record.page_number,allocation_record.owner_uuid);
            if(allocation_record.page_type==db::kNativeResourceContentPageType)resource_allocated.emplace(allocation_record.page_number,allocation_record);
          }
          scan.initial_control_pages+=initial.control_pages;scan.wasted_pages+=initial.wasted_pages;
          scan.catalog_pages+=coverage.matched_pages;
        }
        scan.physical_bytes_read+=chain.physical_bytes_read;
        if(chain.chain.pages.size()>UINT64_MAX-scan.allocation_pages||member.total_pages>UINT64_MAX-scan.capacity_pages){error=VE::finding;return;}
        scan.allocation_pages+=chain.chain.pages.size();scan.capacity_pages+=member.total_pages;
        for(std::size_t n=0;n<scan.allocation_states.size();++n){
          if(chain.chain.state_counts[n]>UINT64_MAX-scan.allocation_states[n]){error=VE::finding;return;}
          scan.allocation_states[n]+=chain.chain.state_counts[n];
        }
        // SB_OPEN_SCAN_BOUND_FROM_FILE (native growth S5(d), 2026-12-03). OLD: the policy's maximum_scan_pages bounded the number of allocation-map pages
        // the verification reads as a constant. A grown file has more maps by construction (a map covers a fixed number of pages), so the constant refused a
        // file only because it had GROWN (measured at 4096: 128 MiB opens, 192 MiB was open_verification policy_refused). NEW: the bound is the policy's
        // value times the growth factor of the file since the create (the chain's coverage over the directory record's create-time total, rounded up).
        {const auto& last=chain.chain.pages.back().map;const u64 coverage=last.first_page+last.states.size();
         if(member.total_pages)growth_factor=std::max<u64>(growth_factor,(coverage+member.total_pages-1)/member.total_pages);}
        for(const auto& policy:read.verification_policies_.bodies){
          const u64 allowed=policy.maximum_scan_pages>UINT64_MAX/growth_factor?UINT64_MAX:policy.maximum_scan_pages*growth_factor;
          if(scan.allocation_pages>allowed){error=VE::policy_refused;return;}
        }
      }
      if(scan.filespaces!=self.supplied_.size()){error=VE::source_mismatch;return;}
      if(scan.catalog_pages!=read.catalog_capture_.physical_pages().size()){error=VE::finding;return;}
      observed.allocation=scan;
    }
    // Inventory: structure, and the projected horizons against the ones the
    // first transaction-state page stores; then the retention root.
    {
      stage=VS::inventory;
      auto source=operation.ReadFixedRootWithMemory(fixed_limits,memory,memory.binding());
      if(!source.ok()){refuse(source);return;}
      const auto& lease=source.lease.source();
      if(!same_source(lease.identity())){error=VE::source_mismatch;return;}
      const auto& inventory=lease.inventory();
      const auto count=inventory.entries.size();
      if(!count||count>(SIZE_MAX-slack-maximum_page)/(sizeof(std::size_t)+1)){error=VE::finding;return;}
      auto arena=memory.CreateArena(memory.binding(),maximum_page+count*(sizeof(std::size_t)+1)+slack,maximum_page);
      if(!arena.ok())return;
      const auto image_block=arena.arena.Allocate(maximum_page,maximum_page);
      const auto index_block=arena.arena.Allocate(count*sizeof(std::size_t),alignof(std::size_t));
      const auto marker_block=arena.arena.Allocate(count,1);
      if(!image_block.ok()||!index_block.ok()||!marker_block.ok())return;
      const page::NativeTransactionInventoryConstView view{inventory.next_local_transaction_id,inventory.next_commit_sequence,inventory.entries};
      const auto valid=page::ValidateNativeTransactionInventoryConstView(view,
          {static_cast<std::size_t*>(index_block.pointer),count},{static_cast<byte*>(marker_block.pointer),count});
      if(!valid.ok()){error=VE::finding;return;}
      api::NativeStartupStorageScanObservation scan;scan.source=genesis;
      scan.physical_bytes_read=source.physical_bytes_read;
      if(mga::detail::ProjectValidatedLocalHorizons(view,{},scan.horizons)){error=VE::finding;return;}
      // SB_TRANSACTION_INVENTORY_WRITER: the stored horizons are written at
      // BEGIN and trail the projection after COMMIT, ROLLBACK, restart
      // dead-marking or a crash between BEGIN's writes; stored <= projected.
      if(!page::StoredTransactionHorizonsAdmissible(lease.counters(),inventory.next_local_transaction_id,scan.horizons)){
        error=VE::finding;return;}
      for(const auto& entry:inventory.entries){
        if(ActiveState(entry.state))++scan.active_transactions;
        if(UncertainState(entry.state))++scan.in_doubt_transactions;
      }
      scan.transactions=count;scan.inventory_pages=lease.inventory_pages().size();
      for(const auto& directory_page:lease.directory().pages)scan.filespaces+=directory_page.directory.records.size();
      for(const auto& policy:read.verification_policies_.bodies)
        if(scan.inventory_pages+2>policy.maximum_scan_pages){error=VE::policy_refused;return;}
      const auto& creator=inventory.entries.front();
      if(!mga::HasCommittedInventoryOutcome(creator)||creator.identity.scope!=mga::TransactionScope::local_node){error=VE::finding;return;}
      const auto* r=lease.Root(10);
      if(!r||r->page_type!=0x303){error=VE::finding;return;}
      const auto retention=*r;const auto origin=creator.identity;
      const auto retention_allocation=api::FindNativeStartupRootAllocation(lease.allocation(),retention);
      if(!retention_allocation||!retention_allocation->creator_operation_uuid.is_nil()||
          retention_allocation->creator_transaction_uuid!=origin.transaction_uuid.value||
          retention_allocation->creator_local_transaction_id!=origin.local_id.value){error=VE::finding;return;}
      // Copy the references before retiring the read backing. The retained
      // operation still owns every bounded physical read.
      const auto owner=*retention_allocation;
      source.lease.Reset();
      const auto retained_image=load_root(retention,owner,{static_cast<byte*>(image_block.pointer),maximum_page},
          scan.physical_bytes_read);
      if(retained_image.empty())return;
      const auto pins=page::DecodeNativeRetentionPageInto(retained_image,{});
      if(!pins.ok()||pins.page->object_uuid!=retention.object_uuid||pins.page->creator_transaction_uuid!=origin.transaction_uuid.value||
          pins.page->creator_local_transaction_id!=origin.local_id.value||pins.page->flags||pins.page->total_pins||
          pins.page->first_record||pins.page->next||!pins.page->records.empty()){error=VE::finding;return;}
      scan.horizon_records=0;scan.retention_pins=pins.page->total_pins;
      observed.inventory=scan;
    }
    // Session ledger (plan 36 T3, owner Q165 = 1): page-zero root kind 25 names
    // the first page of the SBSESL01 chain. Present, an allocated transaction-
    // inventory-type page of its own object created by the committed construction
    // transaction; the whole chain is read once (read only: Load writes nothing)
    // and every page is allocated to that object; every record's references
    // resolve; and every non-zero attachment (+80) or session (+96) a
    // transaction header cites is a complete ledger record of the right kind
    // whose principal is the header's +64, so a torn or damaged last record that
    // a header cites is refused here rather than ignored. An empty chain is valid.
    {
      stage=VS::session_ledger;
      auto source=operation.ReadFixedRootWithMemory(fixed_limits,memory,memory.binding());
      if(!source.ok()){refuse(source);return;}
      const auto& lease=source.lease.source();
      if(!same_source(lease.identity())){error=VE::source_mismatch;return;}
      const auto finding=[&](VE e,NativeLedgerFinding f){error=e;result.ledger_finding=f;};
      const auto* root=lease.Root(25);
      if(!root){finding(VE::ledger_missing,NativeLedgerFinding::none);return;}
      if(root->page_type!=0x301){finding(VE::ledger_invalid,NativeLedgerFinding::root_type);return;}
      if(root->filespace_uuid!=self.primary_){finding(VE::ledger_invalid,NativeLedgerFinding::root_filespace);return;}
      const auto& inventory=lease.inventory();
      if(inventory.entries.empty()||!mga::HasCommittedInventoryOutcome(inventory.entries.front())){error=VE::finding;return;}
      const auto creator=inventory.entries.front().identity;
      const auto root_record=api::FindNativeStartupRootAllocation(lease.allocation(),*root);
      if(!root_record){finding(VE::ledger_invalid,NativeLedgerFinding::root_unallocated);return;}
      if(!root_record->creator_operation_uuid.is_nil()||root_record->creator_transaction_uuid!=creator.transaction_uuid.value||
          root_record->creator_local_transaction_id!=creator.local_id.value){finding(VE::ledger_invalid,NativeLedgerFinding::root_creator);return;}
      if(root_record->owner_uuid!=root->object_uuid||root_record->page_type!=0x301){finding(VE::ledger_invalid,NativeLedgerFinding::root_owner);return;}
      // The retained operation reads through its own batch: copy what is needed, retire the lease's read first
      // (as the stages above do before load_root), and read the allocation of the chain's pages again afterwards.
      const disk::FilespaceRootReference ledger_root=*root;
      const auto* state_root_ptr=lease.Root(4);
      if(!state_root_ptr){error=VE::finding;return;}
      const disk::FilespaceRootReference state_root=*state_root_ptr;
      source.lease.Reset();
      root=&ledger_root;
      if(cancelled()){error=VE::cancelled;return;}
      NativeHostedCarefulWriteSink sink(operation,root->filespace_uuid,root->page_size_profile_uuid);
      page::SessionLedgerBinding binding;
      binding.database_uuid=self.database_;binding.root=*root;binding.read_only_database=true;  // verification never writes
      page::SessionLedger ledger(binding);
      const auto fault=[&](const page::SessionLedgerLoadResult& r){
        result.ledger_rule=static_cast<std::uint8_t>(r.rule);result.ledger_page_error=static_cast<std::uint8_t>(r.page_error);
        result.ledger_record_error=static_cast<std::uint8_t>(r.record_error);result.ledger_ordinal=r.failing_ordinal;
        result.ledger_page=r.failing_page;};
      const auto loaded=ledger.Load(sink);
      if(!loaded.ok()){
        fault(loaded);
        if(loaded.error==page::TransactionWriterError::io_failure)error=VE::io_failure;
        else if(loaded.error==page::TransactionWriterError::resource_exhausted)error=VE::memory_failure;
        else if(loaded.error==page::TransactionWriterError::ledger_invalid)
          finding(VE::ledger_invalid,loaded.rule!=page::TransactionWriterError::none?NativeLedgerFinding::record_reference:NativeLedgerFinding::chain_unreadable);
        else finding(VE::ledger_invalid,NativeLedgerFinding::chain_unreadable);
        return;
      }
      // Every chain page is an allocated transaction-inventory-type page of the ledger's object.
      {
      auto again=operation.ReadFixedRootWithMemory(fixed_limits,memory,memory.binding());
      if(!again.ok()){refuse(again);return;}
      const auto& lease2=again.lease.source();
      if(!same_source(lease2.identity())){error=VE::source_mismatch;return;}
      for(const auto number:ledger.pages()){
        const auto* record=db::detail::NativeFixedRootRecord(lease2.allocation(),number);
        if(!record){result.ledger_page=number;finding(VE::ledger_invalid,NativeLedgerFinding::chain_page_unallocated);return;}
        if(record->page_type!=0x301){result.ledger_page=number;finding(VE::ledger_invalid,NativeLedgerFinding::chain_page_type);return;}
        if(record->owner_uuid!=root->object_uuid){result.ledger_page=number;finding(VE::ledger_invalid,NativeLedgerFinding::chain_page_owner);return;}
      }
      }
      // The allocation stage counted every system-created transaction-inventory-type page that no capture reaches as
      // wasted space (owner Q17 = 1); the pages the ledger chain grew are reached through the chain, so they are not.
      if(ledger.pages().size()>1){
        const u64 grown=ledger.pages().size()-1;
        if(observed.allocation.wasted_pages<grown){finding(VE::finding,NativeLedgerFinding::chain_page_unallocated);return;}
        observed.allocation.wasted_pages-=grown;
      }
      // Durable before cited: every header's citations resolve in the ledger.
      page::TransactionWriterBinding tb;
      tb.database_uuid=self.database_;tb.read_only_database=true;
      tb.state_root=state_root;
      const auto chains=page::ReadTransactionChainsThroughSink(sink,tb);
      if(!chains.ok()){
        if(chains.error==page::TransactionWriterError::io_failure)error=VE::io_failure;
        else if(chains.error==page::TransactionWriterError::resource_exhausted)error=VE::memory_failure;
        else finding(VE::finding,NativeLedgerFinding::inventory_unreadable);
        return;
      }
      // SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29, decision 8): the header's policy snapshot citation (+112).
      // The rule, stated once. K is the set of durable snapshot rows (subtype policy_snapshot, any generation).
      //  - K empty (a database created before the snapshot existed): every header must be nil, "not yet bound".
      //  - K non-empty (every database this engine creates): EVERY header from transaction 1 must cite a member of K, and
      //    no header may cite a snapshot before the snapshot's origin transaction. A nil header in a bound file is a
      //    finding (the loop copies the snapshot into every header it writes; create writes it into transaction 1's).
      // The check runs on every header slot, including those that cite no session (transaction 1 is one).
      const auto known=api::CollectNativePolicySnapshots(read.catalog_capture_);
      if(!known){finding(VE::policy_snapshot_citation_invalid,NativeLedgerFinding::policy_snapshot_unreadable);return;}
      u64 snapshot_citations=0;
      u64 checked=0;
      for(std::size_t i=0;i<chains.header_pages.size();++i){
        const auto view=page::DecodeTransactionHeaderPage(
            std::span<const byte>(chains.header_images).subspan(i*chains.page_size,chains.page_size));
        if(!view.ok()){finding(VE::finding,NativeLedgerFinding::inventory_unreadable);return;}
        for(std::uint32_t slot=0;slot<view.view->slots;++slot){
          const auto header=page::TransactionHeaderAt(*view.view,slot);
          if(header){
            const auto cited_snapshot=header->policy_snapshot_uuid;
            if(known->empty()){
              if(!cited_snapshot.is_nil()){result.ledger_ordinal=header->transaction_order;
                finding(VE::policy_snapshot_citation_invalid,NativeLedgerFinding::header_policy_snapshot_unknown);return;}
            }else{
              if(cited_snapshot.is_nil()){result.ledger_ordinal=header->transaction_order;
                finding(VE::policy_snapshot_citation_invalid,NativeLedgerFinding::header_policy_snapshot_nil);return;}
              const auto found=std::find_if(known->begin(),known->end(),[&](const auto& k){return k.snapshot_uuid==cited_snapshot;});
              if(found==known->end()){result.ledger_ordinal=header->transaction_order;
                finding(VE::policy_snapshot_citation_invalid,NativeLedgerFinding::header_policy_snapshot_unknown);return;}
              if(header->transaction_order<found->origin_local_transaction_id){result.ledger_ordinal=header->transaction_order;
                finding(VE::policy_snapshot_citation_invalid,NativeLedgerFinding::header_policy_snapshot_early);return;}
              ++snapshot_citations;
            }
          }
          if(!header||(header->attachment_uuid.is_nil()&&header->session_uuid.is_nil()))continue;
          ++checked;
          // S4e: an ENDED session is a valid citation at open (its rolled-back transaction's header still names it).
          const auto cited=ledger.CheckHeaderCitation(header->attachment_uuid,header->session_uuid,header->principal_or_agent_uuid,true);
          if(cited!=page::TransactionWriterError::none){
            result.ledger_rule=static_cast<std::uint8_t>(cited);result.ledger_ordinal=header->transaction_order;
            finding(VE::ledger_invalid,NativeLedgerFinding::header_citation);return;
          }
        }
      }
      observed.ledger.records=loaded.records;observed.ledger.pages=loaded.pages;
      observed.ledger.torn_tail=loaded.torn_tail;observed.ledger.index_bytes=ledger.index_bytes_estimate();
      observed.ledger.header_citations_checked=checked;
      observed.ledger.policy_snapshot_citations_checked=snapshot_citations;
    }
    // SB_AUDIT_CHAIN_OPEN (durable writers P2, owner 2026-12-04): the audit chain. The catalog carries exactly ONE anchor row (role 6, subtype
    // audit_chain_anchor, unnamed); its first page is an allocated 0x0518 page of the chain's object created by the construction transaction; the
    // chain is read once, streaming (read only: nothing is written), every hash link, page root and ordinal is checked, the genesis hash against
    // the anchor, and every allocated 0x0518 page of the chain is either reached or an empty orphan (a whole page removed from the chain is
    // `page_unreached`). A chain that cannot be located or identified REFUSES the open (audit_chain_unlocated); a located chain whose CONTENT fails is
    // reported in the observation and the loop opens the database RESTRICTED READ-ONLY (never silently).
    {
      stage=VS::audit_chain;
      const auto audit_fail=[&](page::AuditChainCode code,u64 at_page=0){
        result.audit_code=static_cast<std::uint16_t>(code);result.audit_page=at_page;error=VE::audit_chain_unlocated;};
      std::size_t anchors=0;const auto* anchor_meta=static_cast<const decltype(read.catalog_capture_.rows().front().row.metadata)*>(nullptr);
      for(const auto& captured:read.catalog_capture_.rows()){
        const auto& m=captured.row.metadata;
        if(m.record.header.deleted)continue;
        if(m.object_subtype!=core::catalog::CatalogObjectSubtype::audit_chain_anchor&&!core::catalog::IsCatalogAuditChainAnchorPayload(m.record.payload))continue;
        ++anchors;anchor_meta=&m;
        if(captured.role!=6||captured.row.name_payload){audit_fail(page::AuditChainCode::anchor_invalid);return;}
      }
      if(anchors==0){audit_fail(page::AuditChainCode::anchor_missing);return;}
      if(anchors>1){audit_fail(page::AuditChainCode::anchor_duplicate);return;}
      const auto decoded_anchor=core::catalog::DecodeCatalogAuditChainAnchor(anchor_meta->record.payload);
      if(!decoded_anchor.ok()||!core::catalog::CatalogAuditChainAnchorMatchesDatabase(*anchor_meta,self.database_)){audit_fail(page::AuditChainCode::anchor_invalid);return;}
      const auto anchor=*decoded_anchor.record;
      const auto* anchor_profile=disk::FindCanonicalFilespacePageProfile(observed.identity.primary_profile_uuid);
      if(anchor.filespace_uuid!=self.primary_||!anchor_profile||anchor.page_size!=anchor_profile->page_size_bytes){audit_fail(page::AuditChainCode::anchor_invalid);return;}
      auto source=operation.ReadFixedRootWithMemory(fixed_limits,memory,memory.binding());
      if(!source.ok()){refuse(source);return;}
      const auto& lease=source.lease.source();
      if(!same_source(lease.identity())){error=VE::source_mismatch;return;}
      const auto& inventory=lease.inventory();
      if(inventory.entries.empty()||!mga::HasCommittedInventoryOutcome(inventory.entries.front())){error=VE::finding;return;}
      const auto creator=inventory.entries.front().identity;
      const auto* first_record=db::detail::NativeFixedRootRecord(lease.allocation(),anchor.first_page);
      if(!first_record||first_record->page_type!=0x518||first_record->owner_uuid!=anchor.chain_uuid||!first_record->creator_operation_uuid.is_nil()||
          first_record->creator_transaction_uuid!=creator.transaction_uuid.value||first_record->creator_local_transaction_id!=creator.local_id.value){
        audit_fail(page::AuditChainCode::anchor_page_mismatch,anchor.first_page);return;}
      const u64 first_generation=first_record->page_generation;
      source.lease.Reset();
      if(cancelled()){error=VE::cancelled;return;}
      NativeHostedCarefulWriteSink audit_sink(operation,self.primary_,observed.identity.primary_profile_uuid);
      page::AuditChainBinding audit_binding;
      audit_binding.database_uuid=self.database_;audit_binding.chain_uuid=anchor.chain_uuid;audit_binding.filespace_uuid=self.primary_;
      audit_binding.page_size_profile_uuid=observed.identity.primary_profile_uuid;audit_binding.first_page=anchor.first_page;
      audit_binding.first_page_generation=first_generation;audit_binding.read_only_database=true;  // verification never writes
      page::AuditHash genesis_hash;std::copy(anchor.genesis_entry_hash.begin(),anchor.genesis_entry_hash.end(),genesis_hash.begin());
      audit_binding.anchor_genesis_hash=genesis_hash;
      page::AuditVerifyOptions audit_options;
      audit_options.chain_owned_pages.emplace();
      u64 foreign_page=0;
      for(const auto& [number,owner]:audit_allocated){
        if(owner==anchor.chain_uuid)audit_options.chain_owned_pages->push_back(number);else if(!foreign_page)foreign_page=number;
      }
      const auto report=page::VerifyAuditChain(audit_sink,audit_binding,audit_options);
      if(report.walk.io_failure){error=VE::io_failure;return;}
      auto& audit=observed.audit;
      audit.present=true;audit.chain_uuid=anchor.chain_uuid;audit.first_page=anchor.first_page;
      audit.entries=report.walk.head.entries;audit.pages=report.walk.head.pages;audit.torn_tail=report.walk.torn_tail;
      std::copy(report.walk.head.last_hash.begin(),report.walk.head.last_hash.end(),audit.head_hash.begin());
      audit.genesis_hash=anchor.genesis_entry_hash;
      audit.error=static_cast<std::uint16_t>(report.first_error);audit.failing_page=report.walk.failing_page;audit.failing_ordinal=report.walk.failing_ordinal;
      for(const auto& finding:report.findings){
        if(finding.code==page::AuditChainCode::info_orphan_page)++audit.orphan_pages;
        if(finding.code==page::AuditChainCode::info_entry_txn_rolled_back)++audit.rolled_back_entries;
        if(finding.code==page::AuditChainCode::page_unreached&&report.first_error==finding.code)audit.failing_page=finding.page;
      }
      if(foreign_page&&audit.error==0){audit.error=static_cast<std::uint16_t>(page::AuditChainCode::chain_uuid_mismatch);audit.failing_page=foreign_page;}
    }
    // SEARCH_KEY: SB_NATIVE_RESOURCE_ARTIFACTS (collation in the database, owner 2026-12-15 Q1). The initial resource pack the create stored
    // in the database: the ONE bundle selection row (65578) and one artifact row (65577) per listed artifact, all in the resource relation
    // (role 3), unnamed; each artifact's private chain of content pages (0x0014) walked from its head: every page bound to its allocation
    // record (owner = the artifact, type 0x0014, created by the construction transaction), to its predecessor's digest (the head's to the
    // row's head_sha256), every row created by that transaction; the reassembled RSAC body, its content, the cohort digest and the pack's
    // own cohort checks (ValidateResourceSeedArtifactCohort, shared with the seed-pack loader); then the Unicode tables are compiled FROM
    // THESE BYTES. Every page is hashed once (its seal is its full-image digest). The seed-pack path is never read. Any failure refuses the
    // open with SB_RESOURCE_SEED_INVALID and its own detail. A file with no resource row (created without text defaults) has none.
    // OLD: a plain block; a thrown std::bad_alloc here (heap vectors, maps, shared tables) escaped this noexcept function and
    // terminated the process. NEW (owner 2026-12-17, point 3 option 1): it is the stage's out-of-memory refusal.
    try {
      stage=VS::resource_artifacts;
      const auto refuse_resource=[&](const char* detail,u64 at_page=0,u64 artifact=0){
        result.resource_detail=detail;result.resource_page=at_page;result.resource_artifact=artifact;error=VE::resource_seed_invalid;};
      namespace c=core::catalog;
      std::optional<c::CatalogResourceBundleSelection> bundle;
      std::map<Uuid,c::CatalogResourceArtifact> artifact_rows;
      for(const auto& captured:read.catalog_capture_.rows()){
        const auto& m=captured.row.metadata;
        if(m.record.header.deleted||!c::IsCatalogResourceRow(m))continue;
        if(captured.role!=3||captured.row.name_payload||captured.row.provisional||!c::CatalogResourceRowMatchesDatabase(m,self.database_)){
          refuse_resource(c::IsCatalogResourceBundleSelectionPayload(m.record.payload)?"bundle_invalid":"artifact_row_invalid");return;}
        if(c::IsCatalogResourceBundleSelectionPayload(m.record.payload)){
          if(bundle){refuse_resource("bundle_duplicate");return;}
          auto decoded=c::DecodeCatalogResourceBundleSelection(m.record.payload);
          if(!decoded.ok()){refuse_resource("bundle_invalid");return;}
          bundle=std::move(*decoded.record);
        } else {
          const auto decoded=c::DecodeCatalogResourceArtifact(m.record.payload);
          if(!decoded.ok()||!artifact_rows.emplace(decoded.record->artifact_uuid,*decoded.record).second){refuse_resource("artifact_row_invalid");return;}
        }
      }
      if(!bundle&&!artifact_rows.empty()){refuse_resource("bundle_missing");return;}
      // SB_PAGE_ZERO_RESOURCE_RESERVATION: page zero claims a stored pack the catalog does not have.
      if(!bundle&&primary_resource_kib!=0){refuse_resource("page_zero_reservation_mismatch");return;}
      if(!bundle&&!resource_allocated.empty()){refuse_resource("page_unreached",resource_allocated.begin()->first);return;}
      if(bundle){
        const auto* profile=disk::FindCanonicalFilespacePageProfile(observed.identity.primary_profile_uuid);
        if(!profile){error=VE::source_mismatch;return;}
        const u64 page_size=profile->page_size_bytes;
        const u64 capacity=db::NativeResourceContentPageCapacity(static_cast<core::platform::u32>(page_size));
        // Counts before memory: every listed artifact has its row and no row is unlisted; the declared pages fit the allocated 0x0014
        // records and the declared bytes fit the declared pages (a declared length alone does not authorize memory).
        u64 declared_pages=0,declared_body=0,declared_content=0,largest_body=0;
        for(std::size_t i=0;i<bundle->ordered_artifacts.size();++i){
          const auto found=artifact_rows.find(bundle->ordered_artifacts[i]);
          if(found==artifact_rows.end()){refuse_resource("artifact_missing",0,i);return;}
          const auto& r=found->second;
          if(r.bundle_uuid!=bundle->bundle_uuid||r.filespace_uuid!=self.primary_||r.page_size_profile_uuid!=observed.identity.primary_profile_uuid||
              r.page_count>resource_allocated.size()||r.body_bytes>r.page_count*capacity){refuse_resource("artifact_row_invalid",0,i);return;}
          declared_pages+=r.page_count;declared_body+=r.body_bytes;declared_content+=r.content_bytes;
          largest_body=std::max(largest_body,r.body_bytes);
        }
        if(artifact_rows.size()!=bundle->ordered_artifacts.size()){refuse_resource("artifact_unlisted");return;}
        if(declared_pages!=resource_allocated.size()){
          refuse_resource(declared_pages<resource_allocated.size()?"page_unreached":"chain_invalid");return;}
        // The construction transaction (the creator every page and row must cite), from the inventory the stages above verified.
        auto lease_source=operation.ReadFixedRootWithMemory(fixed_limits,memory,memory.binding());
        // OLD: refuse(lease_source) alone (a memory refusal was memory_failure). NEW (2026-12-17): inside this stage it is the stage's
        // out-of-memory code; requested_bytes 0 (the fixed-root read's own governed limit, not the stage reservation, which is not yet asked).
        if(!lease_source.ok()){refuse(lease_source);if(error==VE::memory_failure)error=VE::resource_memory_refused;return;}
        if(!same_source(lease_source.lease.source().identity())){error=VE::source_mismatch;return;}
        const auto& entries=lease_source.lease.source().inventory().entries;
        if(entries.empty()||!mga::HasCommittedInventoryOutcome(entries.front())){error=VE::finding;return;}
        const auto creator=entries.front().identity;
        lease_source.lease.Reset();
        if(cancelled()){error=VE::cancelled;return;}
        // The stage's governed reservation, before anything is read: one page buffer, the retained contents (every artifact's content
        // bytes) and the working set of the largest artifact (its fragments, the reassembled body and the content cut from it: three times
        // its body). The bytes are heap (std::string/vector); the reservation accounts them against the governed memory for the stage.
        const u64 slack=4*alignof(std::max_align_t);
        // OLD: the formula inline here. NEW (SB_PAGE_ZERO_RESOURCE_RESERVATION): the one shared formula, and page zero's figure (what the C1
        // check reserved for this stage before the catalog was read) must be the rows' figure, KiB rounded down; a mismatch refuses.
        const auto working=c::CatalogResourceStageWorkingBytes(declared_content,largest_body);
        if(!working){refuse_resource("artifact_row_invalid");return;}
        const auto working_kib=c::CatalogResourceReservationKib(*working);
        if(!working_kib||*working_kib!=primary_resource_kib){refuse_resource("page_zero_reservation_mismatch");return;}
        const u64 reserve=page_size+slack+*working;
        auto stage_allocation=self.Acquire(static_cast<std::size_t>(reserve),NativeBootstrapMemoryKind::storage);
        // OLD: memory_failure. NEW (owner ruling D, one code per cause): its own error, with the bytes asked for.
        if(!stage_allocation.ok()){error=VE::resource_memory_refused;result.resource_requested_bytes=reserve;return;}
        auto stage_adopted=db::AdoptNativeStorageMemory(StorageBinding(*stage_allocation.admission.resource),stage_allocation.admission.resource);
        // OLD (all five below): memory_failure. NEW (owner 2026-12-17, point 3 option 1): every out-of-memory failure in this stage is
        // resource_memory_refused (DATABASE.OPEN_NATIVE_RESOURCE_MEMORY_REFUSED) with the stage's reserve; non-memory failures keep their codes.
        if(!stage_adopted.ok()){error=VE::resource_memory_refused;result.resource_requested_bytes=reserve;return;}
        auto arena=stage_adopted.memory.CreateArena(stage_adopted.memory.binding(),page_size+slack,page_size);
        if(!arena.ok()){error=VE::resource_memory_refused;result.resource_requested_bytes=reserve;return;}
        const auto block=arena.arena.Allocate(page_size,page_size);if(!block.ok()){error=VE::resource_memory_refused;result.resource_requested_bytes=reserve;return;}
        std::span<byte> buffer{static_cast<byte*>(block.pointer),static_cast<std::size_t>(page_size)};
        auto& resources=observed.resources;
        resources.present=true;resources.bundle_uuid=bundle->bundle_uuid;resources.reserved_bytes=reserve;
        auto retained=std::make_shared<std::vector<core::resources::ResourceSeedArtifact>>();retained->reserve(bundle->ordered_artifacts.size());
        std::vector<c::CatalogResourceCohortEntry> cohort;cohort.reserve(bundle->ordered_artifacts.size());
        std::set<u64> visited;std::set<Uuid> row_ids;
        for(std::size_t i=0;i<bundle->ordered_artifacts.size();++i){
          const auto& r=artifact_rows.at(bundle->ordered_artifacts[i]);
          std::optional<db::NativeResourceNextPage> at;at.emplace();
          at->page={self.primary_,r.head_page_number,r.head_page_generation,observed.identity.primary_profile_uuid};at->sha256=r.head_sha256;
          std::vector<std::vector<byte>> fragments;fragments.reserve(static_cast<std::size_t>(r.fragment_count));
          u64 pages=0;
          while(at){
            if(cancelled()){error=VE::cancelled;return;}
            const u64 n=at->page.page_number;
            if(at->page.filespace_uuid!=self.primary_||at->page.page_size_profile_uuid!=observed.identity.primary_profile_uuid||
                ++pages>r.page_count||!visited.insert(n).second){refuse_resource("chain_invalid",n,i);return;}
            const auto record=resource_allocated.find(n);
            if(record==resource_allocated.end()||record->second.owner_uuid!=r.artifact_uuid||record->second.page_generation!=at->page.page_generation||
                !record->second.creator_operation_uuid.is_nil()||record->second.creator_transaction_uuid!=creator.transaction_uuid.value||
                record->second.creator_local_transaction_id!=creator.local_id.value){refuse_resource("page_allocation_mismatch",n,i);return;}
            if(n>UINT64_MAX/page_size){refuse_resource("chain_invalid",n,i);return;}
            const auto io=operation.ReadAtBounded(self.primary_,observed.identity.primary_profile_uuid,n*page_size,buffer);
            if(!io.ok()){error=VE::io_failure;return;}
            const disk::NativeCommonPageHeaderBinding binding{{self.database_,self.primary_,observed.identity.primary_profile_uuid},
                n,at->page.page_generation,db::kNativeResourceContentPageType,record->second.page_uuid};
            if(!disk::DecodeNativeCommonPageHeader(buffer.data(),128,&binding).ok()){refuse_resource("page_allocation_mismatch",n,i);return;}
            auto decoded=db::DecodeNativeResourceContentPage(buffer);
            if(decoded.error==db::NativeResourceContentPageError::hash_failure){error=VE::crypto_failure;return;}
            if(decoded.error==db::NativeResourceContentPageError::resource_exhausted){error=VE::resource_memory_refused;result.resource_requested_bytes=reserve;return;}
            if(decoded.error==db::NativeResourceContentPageError::invalid_integrity){refuse_resource("page_seal_invalid",n,i);return;}
            // The decoder checks the seal BEFORE the body, so past a valid header and seal the trailer IS the page's full-image digest:
            // compare it with the digest the predecessor (or the artifact row) binds before judging the body. A re-sealed page that
            // differs from the bound image is page_hash_mismatch whatever its structure. OLD: the body was judged first (page_invalid).
            if(decoded.error!=db::NativeResourceContentPageError::invalid_header&&
                !std::equal(at->sha256.begin(),at->sha256.end(),buffer.end()-32)){refuse_resource("page_hash_mismatch",n,i);return;}
            if(!decoded.ok()){refuse_resource("page_invalid",n,i);return;}
            auto& p=*decoded.page;
            if(p.image_sha256!=at->sha256){refuse_resource("page_hash_mismatch",n,i);return;}
            if(p.artifact_uuid!=r.artifact_uuid){refuse_resource("page_allocation_mismatch",n,i);return;}
            for(auto& row:p.rows){
              if(row.transaction_uuid.value!=creator.transaction_uuid.value||row.transaction_uuid.kind!=core::platform::UuidKind::transaction||
                  row.local_transaction_id!=creator.local_id.value||!row_ids.insert(row.row_uuid).second||!row_ids.insert(row.version_uuid).second)
                {refuse_resource("page_invalid",n,i);return;}
              if(fragments.size()>=r.fragment_count){refuse_resource("chain_invalid",n,i);return;}
              fragments.push_back(std::move(row.fragment));
            }
            std::optional<db::NativeResourceNextPage> next;
            if(!db::DecodeNativeResourceContinuation(std::span<const byte,db::kNativeResourceContinuationBytes>(p.continuation),next))
              {refuse_resource("chain_invalid",n,i);return;}
            at=std::move(next);
          }
          if(pages!=r.page_count||fragments.size()!=r.fragment_count){refuse_resource("chain_invalid",0,i);return;}
          // The RSAC body, exactly as stored: its digest, then its framing and content (the codec checks every header and the declared
          // FNV content hash), then the content digest and the row's family and counts.
          std::vector<core::hash::HashDigestSegment> parts;parts.reserve(fragments.size());u64 body=0;
          std::vector<std::string_view> framed;framed.reserve(fragments.size());
          for(const auto& f:fragments){
            if(f.size()<=48){refuse_resource("content_framing_invalid",0,i);return;}
            parts.push_back({f.data()+48,f.size()-48});body+=f.size()-48;
            framed.emplace_back(reinterpret_cast<const char*>(f.data()),f.size());
          }
          const auto body_sha=core::hash::ComputeSha256DigestPartsNative(parts.data(),parts.size());
          if(!body_sha.ok()){error=VE::crypto_failure;return;}
          if(body!=r.body_bytes||body_sha.digest!=r.body_sha256){refuse_resource("body_sha256_mismatch",0,i);return;}
          std::vector<core::resources::ResourceSeedArtifact> one;
          if(!core::resources::DecodeResourceSeedArtifactContents(framed,&one)||one.size()!=1||one.front().artifact_uuid!=r.artifact_uuid)
            {refuse_resource("content_framing_invalid",0,i);return;}
          std::vector<std::vector<byte>>().swap(fragments);framed.clear();
          auto& artifact=one.front();
          const auto content_sha=core::hash::ComputeSha256DigestNative(reinterpret_cast<const byte*>(artifact.content->data()),artifact.content->size());
          if(!content_sha.ok()){error=VE::crypto_failure;return;}
          if(artifact.content->size()!=r.content_bytes||content_sha.digest!=r.content_sha256){refuse_resource("content_sha256_mismatch",0,i);return;}
          if(static_cast<u64>(artifact.family)!=r.family){refuse_resource("family_mismatch",0,i);return;}
          cohort.push_back({r.artifact_uuid,r.content_sha256,r.body_sha256,r.family,r.body_bytes,r.content_bytes});
          resources.pages+=pages;resources.fragments+=r.fragment_count;resources.content_bytes+=r.content_bytes;resources.body_bytes+=r.body_bytes;
          retained->push_back(std::move(artifact));
        }
        resources.artifacts=retained->size();
        const auto cohort_sha=c::ComputeCatalogResourceCohortSha256(cohort);
        if(!cohort_sha){error=VE::crypto_failure;return;}
        if(*cohort_sha!=bundle->cohort_sha256){refuse_resource("cohort_sha256_mismatch");return;}
        // The pack's own cohort checks (one content per path, unique identities and paths, each artifact's declared hash) and its aggregate
        // content hash against the bundle row. The per-family hashes are not stored in the database and are not checked here.
        auto checked=core::resources::ValidateResourceSeedArtifactCohort(*retained);
        if(!checked.detail.empty()&&checked.allocation_failure){error=VE::resource_memory_refused;result.resource_requested_bytes=reserve;return;}  // not judged: no memory for the table
        if(!checked.detail.empty()){
          refuse_resource(checked.detail=="resource.seed_pack.unicode_normalization_invalid"?"unicode_normalization_invalid":"cohort_invalid");return;}
        if(checked.aggregate_hash!=bundle->content_hash){refuse_resource("content_hash_mismatch");return;}
        if(!checked.normalization||!checked.unicode_weights||!checked.unicode_properties){refuse_resource("unicode_table_missing");return;}
        std::shared_ptr<const core::resources::UnicodeCollationData> collation;
        const auto compiled=core::resources::UnicodeCollationData::Load17(*checked.unicode_weights,*checked.unicode_properties,
            checked.normalization,&collation);
        if(compiled==core::resources::UnicodeNormalizationStatus::allocation_failure){error=VE::resource_memory_refused;result.resource_requested_bytes=reserve;return;}  // not judged
        if(compiled!=core::resources::UnicodeNormalizationStatus::ok||!collation){refuse_resource("unicode_collation_invalid");return;}
        resources.retained_table_bytes=checked.normalization->RetainedBytes()+collation->RetainedBytes();
        resources.normalization=std::move(checked.normalization);resources.collation=std::move(collation);
        resources.retained=std::move(retained);
      }
    } catch(const std::bad_alloc&) {
      error=VE::resource_memory_refused;result.resource_requested_bytes=observed.resources.reserved_bytes;return;  // 0 before the reservation
    }
    // Catalog routes: the configuration and security roots (page-zero kinds
    // 6 and 7) resolve to the catalog relations this open already traversed.
    {
      stage=VS::catalog_routes;
      auto arena=memory.CreateArena(memory.binding(),maximum_page+slack,maximum_page);
      if(!arena.ok())return;
      const auto block=arena.arena.Allocate(maximum_page,maximum_page);if(!block.ok())return;
      auto source=operation.ReadFixedRootWithMemory(fixed_limits,memory,memory.binding());
      if(!source.ok()){refuse(source);return;}
      const auto& lease=source.lease.source();
      if(!same_source(lease.identity())){error=VE::source_mismatch;return;}
      api::NativeStartupCatalogRouteObservation routes{genesis,0,source.physical_bytes_read};
      std::array<disk::FilespaceRootReference,2> targets;
      std::array<page::NativeAllocationRecord,2> allocations;
      std::array<page::NativeCatalogRootReference,page::kNativeCatalogRelationRoles> references;
      const auto& inventory=lease.inventory();
      if(inventory.entries.empty()||!mga::HasCommittedInventoryOutcome(inventory.entries.front())){error=VE::finding;return;}
      const auto creator=inventory.entries.front().identity;
      u64 additional_bytes=0;
      for(std::size_t i=0;i<targets.size();++i){
        const auto* at=lease.Root(static_cast<core::platform::u16>(6+i));
        if(!at||at->page_type!=10+i||at->filespace_uuid!=self.primary_){error=VE::finding;return;}
        targets[i]=*at;
        const auto* profile=disk::FindCanonicalFilespacePageProfile(at->page_size_profile_uuid);
        if(!profile||profile->page_size_bytes>maximum_page||at->page_number>UINT64_MAX/profile->page_size_bytes){error=VE::source_mismatch;return;}
        additional_bytes+=profile->page_size_bytes;
        const auto allocated=api::FindNativeStartupRootAllocation(lease.allocation(),*at);
        if(!allocated||!allocated->creator_operation_uuid.is_nil()||allocated->creator_transaction_uuid!=creator.transaction_uuid.value||
            allocated->creator_local_transaction_id!=creator.local_id.value){error=VE::finding;return;}
        allocations[i]=*allocated;
      }
      const auto image_limit=limits.fixed_root.maximum_verification_image_bytes;
      const auto retained=lease.retained_image_bytes();
      if(retained>image_limit||additional_bytes>image_limit-retained){error=VE::invalid_request;return;}
      source.lease.Reset();
      const auto physical=read.catalog_capture_.physical_pages();
      for(std::size_t i=0;i<targets.size();++i){
        const auto& target=targets[i];
        const auto bytes=load_root(target,allocations[i],{static_cast<byte*>(block.pointer),maximum_page},routes.physical_bytes_read);
        if(bytes.empty())return;
        const auto decoded=page::DecodeNativeCatalogRootInto(bytes,references);
        if(!decoded.ok()){error=VE::finding;return;}
        const auto& root=*decoded.root;const auto& h=root.header;
        if(h.database_uuid!=self.database_||h.flags||root.root_kind!=6+i||root.object_uuid!=target.object_uuid||
            root.creator_transaction_uuid!=creator.transaction_uuid.value||root.creator_local_transaction_id!=creator.local_id.value||
            root.predecessor||root.roots.size()!=1){error=VE::finding;return;}
        const auto& route=root.roots.front();const auto expected_role=i==0?5u:4u;
        if(route.role!=expected_role){error=VE::finding;return;}
        const db::NativeCatalogRelationInspection* relation=nullptr;
        for(std::size_t n=0;n<read.catalogs_.relation_count;++n){const auto& candidate=read.catalogs_.relations[n];
          if(candidate.selector==2&&candidate.role==expected_role){
            if(relation){error=VE::finding;return;}relation=&candidate;
          }
        }
        // SB_CATALOG_ROOT_ADVANCE (owner Q24 = 1): the catalog root is
        // rewritten in place after COMMIT, then each route root; a crash
        // between them leaves a route root behind the catalog root, never
        // ahead of it. Behind is admitted (the next advance levels it).
        if(!relation||route.page!=relation->root||root.catalog_generation>relation->catalog_generation||
            root.schema_epoch>relation->schema_epoch||root.security_epoch>relation->security_epoch||
            root.resource_epoch>relation->resource_epoch){error=VE::finding;return;}
        const auto found=std::find_if(physical.begin(),physical.end(),[&](const auto& p){
          return p.header.filespace_uuid==route.page.filespace_uuid&&p.header.page_number==route.page.page_number;});
        if(found==physical.end()||found->header.page_generation!=route.page.page_generation||
            found->header.page_size_profile_uuid!=route.page.page_size_profile_uuid||found->header.page_type!=route.page_type||
            found->owner_uuid!=route.object_uuid){error=VE::finding;return;}
        ++routes.routes;
      }
      observed.routes=routes;
    }
    if(cancelled()){error=VE::cancelled;return;}
    stage=VS::complete;error=VE::none;
  };
  const auto crypto=self.database_crypto_.WithMemoryScope(self.crypto_binding_,[&]{verify_fixed_root();});
  if(!crypto.ok())return fail(VE::crypto_failure,stage);
  if(error!=VE::none){result.source_error=source_error;return fail(error,stage);}
  // OLD: every completed verification was retained, a damaged audit chain included. NEW (restart/enrollment follow-up): the retained observation is the CLEAN
  // result (its accessor says so, and a retained result answers every later call without reading the file again). A chain located but damaged (audit.error != 0:
  // the open continues RESTRICTED READ-ONLY, DATABASE.OPEN_RESTRICTED_AUDIT_CHAIN_DAMAGED) is returned to the caller in `result.observation` and not retained, so
  // a second verification reads the file again instead of repeating a damaged answer from memory.
  if(observed.audit.error==0)read.open_verification_=observed;
  result.error=VE::none;result.stage=VS::complete;result.observation=observed;
  return result;
}
} // namespace scratchbird::server
