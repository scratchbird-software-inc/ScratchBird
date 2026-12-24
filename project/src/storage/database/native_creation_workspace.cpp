// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_creation_workspace.hpp"
#include <utility>
#include "catalog_name_path.hpp"
#include "catalog_policy_snapshot.hpp"
#include "catalog_text_definitions.hpp"
#include "allocation_map_inplace_page.hpp"
#include "native_construction_audit.hpp"
#include "native_creation_catalog_input.hpp"
#include "native_creation_catalog_layout.hpp"
#include "disk_device.hpp"
#include "hash_digest.hpp"
#include "physical_mga_cow_store.hpp"
#include "native_creation_transaction_inventory.hpp"
#include "session_ledger_page.hpp"
#include "audit_chain_page.hpp"
#include "catalog_audit_chain_anchor.hpp"
#include "catalog_resource_artifacts.hpp"
#include "native_resource_content_page.hpp"
#include "uuid.hpp"
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <stdexcept>

namespace scratchbird::storage::database {
namespace {
using namespace core::platform;
using E=NativeCreationWorkspaceError;
namespace mga=transaction::mga;
NativeCreationWorkspaceResult Fail(E e) {NativeCreationWorkspaceResult r;r.error=e;return r;}
// Q144 (SB_NATIVE_CREATE_CAPACITY_BOUND): a refusal that names its bound.
NativeCreationWorkspaceResult Fail(E e,NativeCreationCapacityBound bound) {auto r=Fail(e);r.capacity_bound=bound;return r;}
template<class Error> E Cause(Error error) {
  if constexpr(requires{Error::resource_exhausted;})
    if(error==Error::resource_exhausted)return E::resource_exhausted;
  if constexpr(requires{Error::hash_failure;})
    if(error==Error::hash_failure)return E::hash_failure;
  if constexpr(requires{Error::io_failure;})
    if(error==Error::io_failure)return E::io_failure;
  return E::graph_failure;
}
template<class Result> E GraphCause(const Result& result) {
  E cause=Cause(result.error);
  const auto nested=[&](auto error){if(cause==E::graph_failure)cause=Cause(error);};
  if constexpr(requires{result.catalog_error;})nested(result.catalog_error);
  if constexpr(requires{result.allocation_error;})nested(result.allocation_error);
  if constexpr(requires{result.directory_error;})nested(result.directory_error);
  if constexpr(requires{result.system_error;})nested(result.system_error);
  if constexpr(requires{result.horizon_error;})nested(result.horizon_error);
  if constexpr(requires{result.retention_error;})nested(result.retention_error);
  if constexpr(requires{result.checkpoint_inventory;}) {
    nested(result.checkpoint_inventory.error);nested(result.checkpoint_inventory.inventory_error);
  }
  return cause;
}

// SB_NATIVE_FIXED_ROOT_READ: the typed cause of a refused fixed-root read, or
// of a refused page-zero catalog source: a digest-provider failure stays a
// hash failure, an I/O failure an I/O failure, whatever stage it was found in.
template<class Source> E FixedRootCause(const Source& r) {
  using F=NativeFixedRootMemoryError;
  if(r.page_zero_error==disk::FilespacePageZeroError::hash_provider_failure)return E::hash_failure;
  if(r.page_zero_error==disk::FilespacePageZeroError::io_failure)return E::io_failure;
  if(r.page_zero_error==disk::FilespacePageZeroError::resource_exhausted)return E::resource_exhausted;
  if constexpr(requires{r.inventory_error;r.allocation_error;r.directory_error;}) {
    for(const E cause:{Cause(r.inventory_error),Cause(r.allocation_error),Cause(r.directory_error)})
      if(cause!=E::graph_failure)return cause;
  }
  if constexpr(requires{r.catalog_root_error;})
    if(const E cause=Cause(r.catalog_root_error);cause!=E::graph_failure)return cause;
  return r.fixed_root_error==F::resource_exhausted||r.fixed_root_error==F::memory_allocation_failure?E::resource_exhausted:
      r.fixed_root_error==F::io_failure?E::io_failure:E::graph_failure;
}

// Control offsets after the last allocation-map page. Page zero is separate.
// SB_NATIVE_COMMENT_RELATION: the first leaves of roles 1..6 only; role 7,
// the comments relation, is empty at create and has no base leaf (its first
// leaf is allocated by its first insert), so the control block is unchanged.
// SB_NATIVE_CREATE_RETIRED_CONTROL_SLOTS (owner 2026-12-24, answer 3): the
// checkpoint (0x300), horizon-root (0x302), selector pair (0x30E) and
// watermark pair (0x500) slots went with the checkpoint layer (ruling 1a,
// W4d) and were skipped; they are now gone from this table. No SBLR operation
// or fixed UUID produces them at create. Offsets and page types are unchanged.
// OLD: {checkpoint=1, inventory, directory, system, retention, horizon,
//   catalog, configuration, security, first_leaf, selector_first=16,
//   selector_second=17, watermark_first=18, watermark_second=19, count=20};
//   types{0,0x300,0x301,9,8,0x303,0x302,5,10,11,6,6,6,6,6,6,0x30e,0x30e,0x500,0x500}
enum Control : unsigned {inventory=1, directory, system, retention, catalog,
  configuration, security, first_leaf,
  count=first_leaf+detail::kNativeCreationFixedLeafRoles};
static_assert(count==detail::kNativeCreationControlPages);
constexpr std::array<u32,count> types{0,0x301,9,8,0x303,5,10,11,6,6,6,6,6,6};
struct Image {
  disk::NativeCommonPageHeader header;
  Uuid owner, allocation;
  std::vector<byte> bytes;
  std::array<byte,32> sha256{};
};
u64 Coverage(u64 size) {
  u64 n=(size-384)/128;
  while (((384+(n+1)/2+7)&~u64{7})+128*n>size) --n;
  return n;
}
// An encoded in-place allocation map page, in the shape save() takes.
struct InplaceMapImage {
  page::NativeAllocationError error=page::NativeAllocationError::invalid_family;
  std::vector<byte> bytes;
  bool ok() const noexcept {return error==page::NativeAllocationError::none;}
};
}  // namespace

NativeCreationWorkspaceResult InitializeNativeCreationWorkspaceOnOpenDevice(
    disk::FileDevice& device,const NativeFilespaceInitializationRequest& request,u64 budget,
    core::uuid::StandaloneUuidV7Issuer& issuer) noexcept {
  return InitializePopulatedNativeCreationWorkspaceOnOpenDevice(device,request,{},budget,issuer);
}

NativeCreationWorkspaceResult InitializePopulatedNativeCreationWorkspaceOnOpenDevice(
    disk::FileDevice& device,const NativeFilespaceInitializationRequest& request,
    const NativeCreationCatalogSeed& seed,u64 budget,
    core::uuid::StandaloneUuidV7Issuer& issuer) noexcept {
  return InitializeIndexedNativeCreationWorkspaceOnOpenDevice(device,request,seed,{},budget,issuer);
}

bool CheckNativeCreationNamePaths(const NativeCreationCatalogSeed& seed) {
  namespace c=core::catalog;
  c::CatalogNameIndex names;
  for(const auto& record:seed[1])if(record.name)names.Add(c::BorrowCatalogNamePayload(*record.name));
  for(const auto& record:seed[1]){
    if(!record.name)continue;
    const auto* entry=std::get_if<c::CatalogNameEntry>(&*record.name);if(!entry)continue;
    if(c::CheckCatalogNameEntryPath(c::BorrowCatalogNameEntry(*entry),names)!=c::CatalogNamePathError::none)return false;
  }
  return true;
}

// SEARCH_KEY: SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN (owner Q134 = 1,
// 2026-11-14). What the plan hands the write: every page image, encoded and
// hashed, the receipt, the layout and what the readback checks against. The
// write adds nothing to it; it writes it, syncs it and reads it back.
struct NativeCreationWorkspacePlan::State {
  NativeFilespaceInitializationRequest request;
  u64 budget=0,size=0,total=0,maps=0;
  std::vector<Image> images;
  detail::NativeCreationCatalogLayout plan;
  NativeCreationWorkspaceReceipt receipt;
  NativeCreationCatalogNameTrees name_trees;
  std::optional<page::NativeBtreeDependencies> comment_tree;
  // SB_NATIVE_RESOURCE_ARTIFACTS: per content page (in extent order) its allocation owner (the artifact) and page UUID, for the
  // post-write allocation check (the images are released before it).
  std::vector<std::pair<Uuid,Uuid>> resource_records;
};
NativeCreationWorkspacePlan::NativeCreationWorkspacePlan() noexcept=default;
NativeCreationWorkspacePlan::NativeCreationWorkspacePlan(std::unique_ptr<State> state) noexcept:state_(std::move(state)) {}
NativeCreationWorkspacePlan::NativeCreationWorkspacePlan(NativeCreationWorkspacePlan&&) noexcept=default;
NativeCreationWorkspacePlan& NativeCreationWorkspacePlan::operator=(NativeCreationWorkspacePlan&&) noexcept=default;
NativeCreationWorkspacePlan::~NativeCreationWorkspacePlan()=default;
std::unique_ptr<NativeCreationWorkspacePlan::State> NativeCreationWorkspacePlan::release() noexcept {return std::move(state_);}

namespace {
// SB_NATIVE_DATA_FILE_OWNERSHIP (owner 2026-11-13, S1): native files are
// built only on a device that owns them by its data-file flock alone
// (FileDevice::Open(..., native_data_file)), never one that made a lock file.
E CheckOwnedEmptyDevice(disk::FileDevice& device) {
  if(!device.is_open()||device.read_only()||!device.native_data_file_owner()) return E::invalid_device;
  const auto existing=device.Size();
  if(!existing.ok()) return E::io_failure;
  if(existing.size_bytes) return E::device_not_empty;
  return E::none;
}

// SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN (owner Q134 = 1, 2026-11-14): the
// workspace's assembly, everything before the first device write: request
// and seed validation, capacity and budget checks, the layout, every storage
// identity and every encoded page image. With `device` it also checks that
// device at the point it always did (the combined
// InitializeIndexedNativeCreationWorkspaceOnOpenDevice, whose refusal order is
// unchanged); without one it touches no device (the plan native CREATE
// DATABASE makes before its O_EXCL open). (Was: this body and the write were
// one function, run only after the open.)
NativeCreationWorkspaceResult PlanWorkspaceImpl(
    disk::FileDevice* device,const NativeFilespaceInitializationRequest& request,
    const NativeCreationCatalogSeed& seed,const NativeCreationCatalogIndexes& indexes,u64 budget,
    core::uuid::StandaloneUuidV7Issuer& issuer,const NativeCreationCatalogNameTrees& name_trees,
    const std::optional<page::NativeBtreeDependencies>& comment_tree,
    std::unique_ptr<NativeCreationWorkspacePlan::State>& out,
    const std::optional<NativeCreationAuditChainSeed>& audit_chain,
    const NativeCreationResourceArtifacts* resources) noexcept {
  try {
    // SB_NATIVE_NAME_TREES: both trees or neither.
    if(name_trees.authoritative.has_value()!=name_trees.uuid.has_value())return Fail(E::invalid_request);
    if(name_trees.requested()&&(!page::NativeBtreeDependenciesValid(*name_trees.authoritative)||
        !page::NativeBtreeDependenciesValid(*name_trees.uuid)))return Fail(E::invalid_catalog_input);
    // SB_NATIVE_COMMENT_TREE: over an indexed, empty comments relation.
    if(comment_tree&&(!page::NativeBtreeDependenciesValid(*comment_tree)||!indexes[detail::kNativeCommentRelationIndex]||
        !seed[detail::kNativeCommentRelationIndex].empty()))return Fail(E::invalid_catalog_input);
    // The device guard is the caller's (Initialize... and Write... hold it).
    const auto& b=request.bootstrap;
    const auto v7=[](const Uuid& id){return core::uuid::IsEngineIdentityUuid(id);};
    if(disk::ValidateFilespaceBootstrap(b)!=disk::FilespaceBootstrapError::none||
       b.lifecycle_state!=7||b.filespace_role>4||!v7(request.operation_uuid)||
       !v7(request.writer_uuid)||!v7(request.creator.transaction_uuid.value)||
       !v7(request.policy_snapshot_uuid)||issuer.binding().database_uuid!=b.database_uuid||
       issuer.binding().policy_snapshot_uuid!=request.policy_snapshot_uuid||
       request.creator.transaction_uuid.kind!=UuidKind::transaction||request.creator.local_id.value!=1||
       request.creator.scope!=mga::TransactionScope::local_node||!request.creation_utc_millis||
       request.creation_utc_millis>0xffffffffffffULL) return Fail(E::invalid_request);
    if(b.flags&disk::FilespaceBootstrapFlag::cluster_authority_required) return Fail(E::cluster_requires_authority);
    if(b.flags&disk::FilespaceBootstrapFlag::payload_encrypted) return Fail(E::encrypted_requires_crypto_authority);
    // SB_NATIVE_DATA_FILE_OWNERSHIP: the device checks (CheckOwnedEmptyDevice),
    // here only when a device is given; the plan-only path has none yet.
    if(device)if(const auto checked=CheckOwnedEmptyDevice(*device);checked!=E::none)return Fail(checked);
    // The fixed-root graph (the checkpoint-era graph went with that layer,
    // W4d). The control block after the maps is packed in control order.
    if(request.genesis_graph!=NativeCreationGenesisGraph::fixed_roots)return Fail(E::invalid_request);
    std::array<u64,count> offset{};
    std::array<unsigned,count> control_at{};
    {
      u64 next=1;
      for(unsigned c=1;c<count;++c) {
        offset[c]=next++;  // OLD: skipped the retired checkpoint-layer slots
        control_at[offset[c]]=c;
      }
    }
    const u64 controls=detail::kNativeCreationControlPages;
    // SB_ALLOCATION_MAP_IN_PLACE (owner Q22 = 1): the in-place allocation map.
    const u64 size=b.page_size_bytes,total=request.total_pages,
        coverage=u64{page::AllocationMapInplaceSlotsPerPage(static_cast<u32>(size))};
    using Bound=NativeCreationCapacityBound;  // Q144: errors unchanged, bounds named
    if(!coverage) return Fail(E::invalid_capacity);
    if(!total) return Fail(E::invalid_capacity);
    if(total>std::numeric_limits<u64>::max()/size||
       !disk::CheckFileDeviceExtent(total*size,0).ok()) return Fail(E::invalid_capacity,Bound::total_pages_excessive);
    const u64 maps=total/coverage+(total%coverage!=0);
    // SB_CLARIFY_PAGE_ZERO_REGION_SMALL_PAGE_SIZES: the page-zero region is ceil(7040/size) pages (2 at 4096, 1 at 8192+); the
    // pages after page zero belong to it, so the first map page is page 1+reserved (OLD: always page 1) and the allocatable
    // pages begin after it.  `map_end` is the last map page (OLD: `maps`).
    const u64 reserved=disk::FilespacePageZeroRegionPages(size)-1;
    const u64 map_end=maps+reserved;
    if(maps>total||total-map_end<controls) return Fail(E::invalid_capacity,Bound::total_pages);
    const auto at=[&](unsigned control){return map_end+offset[control];};
    // The filespace lifecycle page zero and the directory record. Page zero is
    // written last, so a fixed-root file whose page zero exists is complete:
    // online (1), owner ruling 2026-11-07. The drift-era graph keeps the
    // request's initializing (7).
    auto written_bootstrap=b;
    written_bootstrap.lifecycle_state=NativeCreatedFilespaceLifecycle(request);
    // The transaction inventory is always the in-place one (W4d-3: the legacy
    // SBTINV01 format and the request's choice of format were removed).
    // Full graph + one in-flight encoder image + one physical readback image.
    // The final selected admission retains the maps twice plus four controls,
    // and the in-place inventory's header page as a fifth.
    const u64 admitted=5;
    // SEARCH_KEY: SB_NATIVE_RESOURCE_ARTIFACTS (owner 2026-12-15 Q1). Every artifact's fragments, packed in chunk order into its own
    // pages (a page holds one artifact's fragments only), greedy to the page body's capacity. Nothing here depends on a page number.
    struct ResourcePage {std::size_t artifact=0,first=0,end=0;};
    std::vector<ResourcePage> resource_pages;
    if(resources) {
      const u64 capacity=NativeResourceContentPageCapacity(static_cast<u32>(size));
      std::set<Uuid> artifact_ids;
      std::size_t cached_size=0;u64 cached_footprint=0;
      for(std::size_t a=0;a<resources->size();++a) {
        const auto& artifact=(*resources)[a];
        if(!v7(artifact.artifact_uuid)||artifact.fragments.empty()||!artifact_ids.insert(artifact.artifact_uuid).second)
          return Fail(E::invalid_catalog_input);
        u64 used=0;
        for(std::size_t f=0;f<artifact.fragments.size();++f) {
          const auto& fragment=artifact.fragments[f];
          if(fragment.size()<=48||fragment.size()>48+core::catalog::kCatalogResourceFragmentBytes||fragment.compare(0,4,"RSAC")!=0)
            return Fail(E::invalid_catalog_input);
          if(fragment.size()!=cached_size) {
            const auto footprint=NativeResourceContentRowFootprint(fragment.size());
            if(!footprint)return Fail(E::encoding_failure);
            cached_size=fragment.size();cached_footprint=*footprint;
          }
          if(cached_footprint>capacity)return Fail(E::catalog_capacity_exceeded,Bound::row_bytes);
          if(resource_pages.empty()||resource_pages.back().artifact!=a||used+cached_footprint>capacity){resource_pages.push_back({a,f,f});used=0;}
          resource_pages.back().end=f+1;used+=cached_footprint;
        }
      }
    }
    // The allocation maps that cover the content extent grow with it: the map-scaled checks below (and the readback lease's backing,
    // budget x 2 + 1 MiB) take one more map page per `coverage` content pages, plus one for a map boundary. The content bytes themselves
    // are added to the layout's image budget only (PlanNativeCreationCatalogLayout's resource_pages), never to the lease backing.
    // OLD: budget = the caller's maximum_retained_image_bytes.
    if(!resource_pages.empty()) {
      const u64 content_maps=resource_pages.size()/coverage+2;
      if(content_maps>(std::numeric_limits<u64>::max()/2-budget)/size)return Fail(E::resource_exhausted,Bound::image_budget);
      budget+=content_maps*size;
    }
    if(budget/size<controls+2||budget/size<admitted) return Fail(E::resource_exhausted,Bound::image_budget);
    // Q144: the allocation maps grow with total_pages; too many for the budget.
    if(map_end>budget/size-controls-2||maps>(budget/size-admitted)/2||
       maps>std::numeric_limits<std::size_t>::max()-controls) return Fail(E::resource_exhausted,Bound::total_pages_excessive);

    auto planned=detail::PlanNativeCreationCatalogLayout(size,map_end,total,budget,seed,indexes,name_trees.requested(),
        comment_tree.has_value(),true,audit_chain.has_value(),resource_pages.size());
    // OLD: an image-budget refusal here was always bound image_budget (DATABASE.CREATE_FAILED), even when only the allocation maps (which scale
    // with total_pages) pushed the plan over the budget.  NEW (owner 2026-12-02, dry-run planning pass): on an image-budget refusal re-plan the
    // same request with the MINIMUM total_pages (one allocation map); if that plan fits, the refusal belongs to total_pages and is reported as
    // total_pages_excessive (DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE); otherwise it is a genuine image_budget refusal (unchanged).  The extra pass
    // runs only on refusal.
    if(!planned.ok()&&planned.error==detail::NativeCreationLayoutError::resource_exhausted&&planned.bound==Bound::image_budget) {
      const u64 minimum_map_end=1+reserved;
      if(map_end>minimum_map_end&&detail::PlanNativeCreationCatalogLayout(size,minimum_map_end,total,budget,seed,indexes,
          name_trees.requested(),comment_tree.has_value(),true,audit_chain.has_value(),resource_pages.size()).ok())
        planned.bound=Bound::total_pages_excessive;
    }
    if(!planned.ok())return Fail(planned.error==detail::NativeCreationLayoutError::resource_exhausted?E::resource_exhausted:
        planned.error==detail::NativeCreationLayoutError::capacity_exceeded?E::catalog_capacity_exceeded:E::invalid_catalog_input,
        planned.bound);
    auto plan=std::move(*planned.layout);const auto& layouts=plan.relations;
    const auto image_count=plan.image_count,leaf_cells=plan.leaf_cells;
    std::set<Uuid> ids;
    for(const auto& id:{b.database_uuid,b.filespace_uuid,b.page_size_profile_uuid,
        b.checksum_profile_uuid,request.operation_uuid,request.writer_uuid,request.creator.transaction_uuid.value,
        request.policy_snapshot_uuid})
      if(!ids.insert(id).second) return Fail(E::invalid_request);
    // SEARCH_KEY: SB_ONE_DATABASE_UUID (owner Q111 = 1, 2026-11-13): the one
    // database row is keyed by the database UUID itself, already reserved
    // above; that single key is the only identity admitted twice.
    bool database_key_seen=false;
    const auto database_key=[&](const core::catalog::CatalogMetadataVersion& m){
      if(m.record.header.kind!=core::catalog::CatalogRecordKind::database||
         m.record.header.object_uuid.value!=b.database_uuid||database_key_seen)return false;
      database_key_seen=true;return true;};
    // SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT (owner Q120 = 1, 2026-11-14): the genesis policy snapshot row is keyed by
    // the policy-snapshot UUID the issuer is bound to, which is reserved above in the must-differ set. That single
    // key is the only other identity admitted twice (once, as the snapshot row's object identity), and only when
    // the request says the create writes the row.
    bool snapshot_key_seen=false;
    const auto snapshot_key=[&](const core::catalog::CatalogMetadataVersion& m){
      if(!request.policy_snapshot_row||m.object_subtype!=core::catalog::CatalogObjectSubtype::policy_snapshot||
         m.record.header.object_uuid.value!=request.policy_snapshot_uuid||snapshot_key_seen)return false;
      snapshot_key_seen=true;return true;};
    // Validate the complete batch before issuing storage identities or writing.
    // Every admitted row is a first version under this construction transaction.
    // Keep supplied object/row identities reserved against generated identities.
    for(unsigned role=0;role<seed.size();++role) {
      const auto& relation=seed[role];
      if(indexes[role]) {
        const auto& index=*indexes[role];const auto& deps=index.dependencies;
        if(!v7(index.relation_uuid)||!page::NativeBtreeDependenciesValid(deps)||
           deps.descriptor_generation!=1||deps.storage_generation!=1||
           !ids.insert(index.relation_uuid).second||!ids.insert(deps.index_uuid).second)
          return Fail(E::invalid_catalog_input);
        for(const auto& id:{deps.key_profile_uuid,deps.visibility_profile_uuid,deps.dependency_map_uuid}) {
          if(id==index.relation_uuid||id==deps.index_uuid)return Fail(E::invalid_catalog_input);
        }
      }
      for(const auto& record:relation) {
        const auto& m=record.metadata;
        const bool name=m.record.header.kind==core::catalog::CatalogRecordKind::localized_name;
        if(m.authority_scope!=core::catalog::CatalogAuthorityScope::local||
           m.creator_transaction_uuid.kind!=UuidKind::transaction||
           m.creator_transaction_uuid.value!=request.creator.transaction_uuid.value||
           m.creator_local_transaction_id!=1||m.definition_version!=1||m.record.header.deleted||
           m.schema_epoch!=1||m.security_epoch!=1||m.catalog_generation!=1||
           !core::catalog::CatalogIdentifierProfileMatchesDatabase(
             core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogNamingDialectProfileMatchesDatabase(
             core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogNamingCollisionPolicyMatchesDatabase(
             core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !NativeConstructionIntentMatchesRequest(core::catalog::BorrowCatalogMetadataVersion(m),request)||
           !core::catalog::CatalogPolicyDescriptorMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogVerificationPolicyMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogEvidencePolicyMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogAuthorizationPolicyMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogTransactionPolicyMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogLockPolicyMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogIsolationProfileMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogNativeCatalogIndexMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogBuiltinTypeDomainMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogManagementDefinitionMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogCryptoInlinePrivateKeyPolicyMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           ((m.object_subtype==scratchbird::core::catalog::CatalogObjectSubtype::crypto_inline_private_key||core::catalog::IsCatalogCryptoInlinePrivateKeyPolicyPayload(m.record.payload))&&role!=3)||
           name!=record.name.has_value()||
           (name&&(!m.record.payload.empty()||!core::catalog::CatalogNamePayloadMatchesMetadata(*record.name,m)))||
           !core::catalog::CatalogPolicySnapshotMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           !core::catalog::CatalogTextDefinitionMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           // SB_NATIVE_RESOURCE_ARTIFACTS: a resource row binds to its header and database, in the resource relation (role 3) only.
           !core::catalog::CatalogResourceRowMatchesDatabase(core::catalog::BorrowCatalogMetadataVersion(m),b.database_uuid)||
           (core::catalog::IsCatalogResourceRow(core::catalog::BorrowCatalogMetadataVersion(m))&&role!=2)||
           (m.object_subtype==core::catalog::CatalogObjectSubtype::policy_snapshot&&
            (!request.policy_snapshot_row||m.record.header.object_uuid.value!=request.policy_snapshot_uuid))||
           !(database_key(m)||snapshot_key(m)||ids.insert(m.record.header.object_uuid.value).second)||
           !ids.insert(m.record.header.row_uuid.value).second) return Fail(E::invalid_catalog_input);
        if(core::catalog::IsCatalogNamingCollisionPolicyPayload(m.record.payload)){
          const auto body=core::catalog::DecodeCatalogNamingCollisionPolicy(m.record.payload);
          if(!body.ok())return Fail(E::invalid_catalog_input);
          // These are embedded definitions, not repeated references. Reserve
          // their ownership against controls and every other supplied object.
          for(std::size_t i=0;i<body.record->group_count;++i)
            if(!ids.insert(body.record->groups[i].group_uuid).second)return Fail(E::invalid_catalog_input);
        }
      }
    }
    if(request.policy_snapshot_row!=snapshot_key_seen)return Fail(E::invalid_catalog_input);
    // SB_NATIVE_RESOURCE_ARTIFACTS: one artifact row per supplied artifact (bound below), one bundle row when there are artifacts.
    {
      std::size_t artifact_rows=0,bundle_rows=0;
      for(const auto& record:seed[2]) {
        if(record.metadata.object_subtype==core::catalog::CatalogObjectSubtype::resource_artifact)++artifact_rows;
        if(record.metadata.object_subtype==core::catalog::CatalogObjectSubtype::resource_bundle_selection)++bundle_rows;
      }
      const std::size_t supplied=resources?resources->size():0;
      if(artifact_rows!=supplied||bundle_rows!=(supplied?1u:0u))return Fail(E::invalid_catalog_input);
    }
    // SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS: every text definition row in the image is cited by the database record's text defaults
    // (no orphan definition, no definition without a record), the cited charset and collation are the image's one row each, and the
    // collation's parent is that charset.
    {
      std::optional<core::catalog::CatalogDatabaseTextDefaults> cited;
      for(const auto& relation:seed)for(const auto& record:relation) {
        const auto& m=record.metadata;
        if(m.record.header.kind!=core::catalog::CatalogRecordKind::database)continue;
        const auto decoded=core::catalog::DecodeCatalogDatabaseRecord(m.record.payload);
        if(decoded.ok())cited=decoded.record->text_defaults;
      }
      std::size_t charset_rows=0,collation_rows=0;
      std::optional<Uuid> collation_parent;
      for(const auto& relation:seed)for(const auto& record:relation) {
        const auto& m=record.metadata;
        if(m.object_subtype==core::catalog::CatalogObjectSubtype::text_charset_definition) {
          ++charset_rows;if(!cited||m.record.header.object_uuid.value!=cited->charset_uuid.value||m.record.header.deleted)return Fail(E::invalid_catalog_input);
        } else if(m.object_subtype==core::catalog::CatalogObjectSubtype::text_collation_definition) {
          ++collation_rows;if(!cited||m.record.header.object_uuid.value!=cited->collation_uuid.value||m.record.header.deleted)return Fail(E::invalid_catalog_input);
          const auto decoded=core::catalog::DecodeCatalogTextCollationDefinition(m.record.payload);
          if(!decoded.ok()||decoded.record->charset_uuid!=cited->charset_uuid.value)return Fail(E::invalid_catalog_input);
        }
      }
      // A record that cites defaults but whose image holds NO definition row is accepted here: catalog_schema_creation_test pins the
      // structural construction of a V3 record with selectors only (the codec is structural, not resource authority), and the OPEN
      // refuses such a file (charset_missing / collation_missing). When the image holds any definition row, exactly one of each must
      // be cited; rows with no cited defaults are orphans and refused. (Owner question: refuse a dangling citation here too, per the
      // spec's "constructor validates the referenced resources before publication", once that test builds real rows.)
      if(cited?((charset_rows||collation_rows)&&(charset_rows!=1||collation_rows!=1)):(charset_rows||collation_rows))return Fail(E::invalid_catalog_input);
    }
    for(const auto& index:indexes)if(index)
      for(const auto& id:{index->dependencies.key_profile_uuid,index->dependencies.visibility_profile_uuid,
          index->dependencies.dependency_map_uuid})ids.insert(id);
    for(const auto& relation:seed)for(const auto& record:relation)
      ReserveNativeCreationCatalogReferences(record,[&](const Uuid& id){ids.insert(id);});
    const auto issue=[&](UuidKind kind)->Uuid {
      const auto id=issuer.Issue(kind);
      if(id.error==core::uuid::StandaloneUuidV7Error::resource_exhausted) throw E::resource_exhausted;
      if(!id.ok()||!ids.insert(id.value->value).second) throw E::identity_failure;
      return id.value->value;
    };
    const Uuid map_object=issue(UuidKind::object);
    const Uuid timeline{};
    // OLD: `const Uuid locator=issue(UuidKind::object);` a fresh UUID with no locator row. NEW (filespace catalog P2, owner 2026-12-06): the first filespace
    // (the file the client opens) has NO locator row and a NIL locator UUID in its slot; nothing is issued for it.
    const Uuid publication{};
    std::vector<Image> images(image_count);
    const u64 resource_first=plan.resource_first_page,resource_end=plan.resource_first_page+plan.resource_pages;
    if(plan.resource_pages!=resource_pages.size()||(plan.resource_pages&&resource_first!=map_end+controls))return Fail(E::encoding_failure);
    for(u64 n=0;n<images.size();++n) {
      auto& image=images[n];
      // SB_NATIVE_RESOURCE_ARTIFACTS: a content page is type 0x0014, allocated to its artifact (the artifact UUID: no per-page owner).
      const bool content=n>=resource_first&&n<resource_end;
      const u32 type=n==0?1:n<=reserved?1:n<=map_end?3:n<map_end+controls?types[control_at[n-map_end]]:content?kNativeResourceContentPageType:6;
      image.header={b.page_size_bytes,type,b.database_uuid,b.filespace_uuid,
        issue(UuidKind::page),n,1,0,b.page_size_profile_uuid};
      image.allocation=issue(UuidKind::object);
      image.owner=n<=reserved?b.filespace_uuid:n<=map_end?map_object:
          content?(*resources)[resource_pages[n-resource_first].artifact].artifact_uuid:issue(UuidKind::object);
    }
    // SB_TRANSACTION_HEADER_PAGE: the header page belongs to the inventory
    // object, with the inventory page type (a second family under 0x0301).
    const u64 header_page=plan.transaction_header_page;
    images[header_page].header.page_type=0x301;images[header_page].owner=images[at(inventory)].owner;
    const auto ref=[&](u64 n){return disk::NativePageReference{b.filespace_uuid,n,1,b.page_size_profile_uuid};};
    const auto root=[&](u16 kind,u64 n){return disk::FilespaceRootReference{
      kind,images[n].header.page_type,b.filespace_uuid,n,1,b.page_size_profile_uuid,images[n].owner};};
    const auto save=[&](u64 n,auto encoded) {
      if(!encoded.ok()) {
        using Error=decltype(encoded.error);
        if constexpr(requires{Error::resource_exhausted;})
          if(encoded.error==Error::resource_exhausted)throw E::resource_exhausted;
        if constexpr(requires{Error::hash_failure;})
          if(encoded.error==Error::hash_failure)throw E::hash_failure;
        throw E::encoding_failure;
      }
      images[n].bytes=std::move(encoded.bytes);
      const auto hash=core::hash::ComputeSha256Digest(images[n].bytes);
      if(!hash.ok()) throw E::hash_failure;
      images[n].sha256=hash.digest;
    };
    const Uuid creator=request.creator.transaction_uuid.value;
    auto begun=mga::BeginLocalTransaction(mga::MakeEmptyLocalTransactionInventory(),
      request.creator.transaction_uuid,request.creation_utc_millis);
    if(!begun.ok()) return Fail(E::encoding_failure);
    auto committed=mga::CommitLocalTransaction(std::move(begun.inventory),request.creator.local_id,request.creation_utc_millis);
    if(!committed.ok()) return Fail(E::encoding_failure);
    const auto creator_inventory=std::move(committed.inventory);
    {
    // SB_COMPACT_TRANSACTION_STATE_PAGE / SB_TRANSACTION_HEADER_PAGE (owner
    // 2026-11-05): the in-place transaction inventory. Transaction 1, the
    // construction transaction, is committed; Next is 2.
      const auto derived=mga::ComputeLocalTransactionHorizons(creator_inventory);
      if(!derived.ok()||request.creation_utc_millis>std::numeric_limits<u64>::max()/1'000'000)
        return Fail(E::encoding_failure);
      const auto encoded=detail::EncodeNativeCreationTransactionInventory(images[at(inventory)].header,
          images[header_page].header,creator,creator_inventory.next_local_transaction_id,derived.horizons,
          request.creation_utc_millis,request.policy_snapshot_row?request.policy_snapshot_uuid:Uuid{});
      if(!encoded)return Fail(E::encoding_failure);
      const auto keep=[&](u64 n,std::vector<byte> bytes){
        images[n].bytes=std::move(bytes);
        const auto hash=core::hash::ComputeSha256Digest(images[n].bytes);
        if(!hash.ok()) throw E::hash_failure;
        images[n].sha256=hash.digest;
      };
      keep(at(inventory),std::move(encoded->state));keep(header_page,std::move(encoded->headers));
    }

    // SB_NATIVE_RESOURCE_ARTIFACTS: the content pages, tail first, so each page's continuation carries its successor's reference and
    // full-image SHA-256 (the successor's verified trailer: each page is hashed once). Each artifact's head binds its 65577 row below.
    struct ResourceBinding {u64 head=0,pages=0,fragments=0,body_bytes=0;std::array<byte,32> head_sha256{};bool bound=false;};
    std::map<Uuid,ResourceBinding> resource_bindings;
    // SB_PAGE_ZERO_RESOURCE_RESERVATION (owner ruling D, 2026-12-16): the bound rows' retained content total and largest body, for page zero.
    u64 resource_content_total=0,resource_largest_body=0;
    for(std::size_t p=resource_pages.size();p-->0;) {
      const auto& placed=resource_pages[p];const auto& artifact=(*resources)[placed.artifact];
      const u64 n=resource_first+p;
      std::optional<NativeResourceNextPage> next;
      if(p+1<resource_pages.size()&&resource_pages[p+1].artifact==placed.artifact) {
        next.emplace();next->page=ref(n+1);
        std::copy(images[n+1].bytes.end()-32,images[n+1].bytes.end(),next->sha256.begin());
      }
      std::vector<NativeResourceContentRow> rows;rows.reserve(placed.end-placed.first);
      auto& binding=resource_bindings[artifact.artifact_uuid];
      for(auto f=placed.first;f<placed.end;++f) {
        rows.push_back({issue(UuidKind::row),issue(UuidKind::row),artifact.fragments[f]});
        binding.body_bytes+=artifact.fragments[f].size()-48;++binding.fragments;
      }
      NativeResourceContentPageInput input;input.header=images[n].header;input.artifact_uuid=artifact.artifact_uuid;
      input.transaction_uuid=request.creator.transaction_uuid;input.local_transaction_id=1;
      input.continuation=EncodeNativeResourceContinuation(next);input.rows=rows;
      auto encoded=EncodeNativeResourceContentPage(input);
      if(!encoded.ok()) {
        auto failed=Fail(encoded.error==NativeResourceContentPageError::resource_exhausted?E::resource_exhausted:
            encoded.error==NativeResourceContentPageError::hash_failure?E::hash_failure:E::encoding_failure);
        failed.failed_page_number=n;return failed;
      }
      images[n].bytes=std::move(encoded.bytes);
      ++binding.pages;
      if(p==0||resource_pages[p-1].artifact!=placed.artifact) {
        binding.head=n;std::copy(images[n].bytes.end()-32,images[n].bytes.end(),binding.head_sha256.begin());
      }
    }

    NativeCreationWorkspaceReceipt receipt;
    receipt.database_uuid=b.database_uuid;receipt.filespace_uuid=b.filespace_uuid;
    receipt.operation_uuid=request.operation_uuid;receipt.page_zero_uuid=images[0].header.page_uuid;
    receipt.timeline_uuid=timeline;receipt.publication_uuid=publication;receipt.construction_transaction=request.creator;
    receipt.total_pages=total;receipt.free_pages=total-images.size();receipt.map_pages=maps;
    // SB_NATIVE_NAME_TREES: where each names-relation row lands (base page,
    // version), for the trees' cells.
    std::vector<std::pair<u64,Uuid>> name_placement(seed[1].size());
    for(unsigned i=0;i<page::kNativeCatalogRelationRoles;++i) {
      const auto& layout=layouts[i];
      const Uuid relation_uuid=indexes[i]?indexes[i]->relation_uuid:images[layout.bases.front()].owner;
      receipt.relation_uuids[i]=relation_uuid;
      std::vector<page::NativeBtreeCell> navigation_cells;
      if(indexes[i])navigation_cells.reserve(seed[i].size());
      for(std::size_t base=0;base<layout.bases.size();++base) {
      const u64 n=layout.bases[base];images[n].owner=relation_uuid;
      NativeCatalogLeafPage leaf;leaf.header=images[n].header;
      leaf.body.relation_uuid={UuidKind::object,relation_uuid};
      leaf.body.segment_id=leaf.body.segment_generation=leaf.body.page_generation=leaf.body.compaction_generation=1;
      leaf.body.page_number=n;
      u32 slot=0;
      const auto end=base+1<layout.starts.size()?layout.starts[base+1]:seed[i].size();
      for(auto at=layout.starts[base];at<end;++at) {
        const auto& record=seed[i][at];
        auto metadata=record.metadata;
        if(i==5&&audit_chain&&plan.audit_chain_page&&metadata.object_subtype==core::catalog::CatalogObjectSubtype::audit_chain_anchor) {
          // SB_AUDIT_CHAIN_GENESIS_PAGE: the anchor row names the chain's first page, known only now (the plan placed it).
          auto anchor=core::catalog::DecodeCatalogAuditChainAnchor(metadata.record.payload);
          if(!anchor.ok()||anchor.record->chain_uuid!=audit_chain->chain_uuid)return Fail(E::invalid_catalog_input);
          anchor.record->first_page=*plan.audit_chain_page;
          std::array<byte,core::catalog::kCatalogAuditChainAnchorMaxBytes> anchor_bytes;
          const auto anchor_encoded=core::catalog::EncodeCatalogAuditChainAnchorInto(*anchor.record,anchor_bytes);
          if(!anchor_encoded.ok())return Fail(E::invalid_catalog_input);
          metadata.record.payload.assign(reinterpret_cast<const char*>(anchor_encoded.bytes.data()),anchor_encoded.bytes.size());
        }
        if(i==2&&metadata.object_subtype==core::catalog::CatalogObjectSubtype::resource_artifact) {
          // SB_NATIVE_RESOURCE_ARTIFACTS: the artifact row names its chain's head, known only now (the pages are encoded): head page,
          // generation 1, the head image's SHA-256 and the page count. Its fragment and body counts must be the supplied ones.
          auto artifact=core::catalog::DecodeCatalogResourceArtifact(metadata.record.payload);
          const auto found=artifact.ok()?resource_bindings.find(artifact.record->artifact_uuid):resource_bindings.end();
          if(found==resource_bindings.end()||found->second.bound)return Fail(E::invalid_catalog_input);
          auto& bound=found->second;auto& r=*artifact.record;
          if(r.fragment_count!=bound.fragments||r.body_bytes!=bound.body_bytes||r.filespace_uuid!=b.filespace_uuid||
              r.page_size_profile_uuid!=b.page_size_profile_uuid)return Fail(E::invalid_catalog_input);
          r.head_page_number=bound.head;r.head_page_generation=1;r.head_sha256=bound.head_sha256;r.page_count=bound.pages;
          if(r.content_bytes>std::numeric_limits<u64>::max()-resource_content_total)return Fail(E::invalid_catalog_input);
          resource_content_total+=r.content_bytes;resource_largest_body=std::max(resource_largest_body,r.body_bytes);
          std::array<byte,core::catalog::kCatalogResourceArtifactPayloadBytes> artifact_bytes;
          const auto artifact_encoded=core::catalog::EncodeCatalogResourceArtifactInto(r,artifact_bytes);
          if(!artifact_encoded.ok())return Fail(E::invalid_catalog_input);
          metadata.record.payload.assign(reinterpret_cast<const char*>(artifact_encoded.bytes.data()),artifact_encoded.bytes.size());
          bound.bound=true;
        }
        page::RowDataRecord row;row.row_uuid=metadata.record.header.row_uuid;
        row.version_uuid=issue(UuidKind::row);row.transaction_uuid=request.creator.transaction_uuid;
        row.local_transaction_id=1;row.internal_row_ordinal=at+1;row.stable_slot_id=++slot;
        if(i==1)name_placement[at]={n,row.version_uuid};
        row.row_version=row.storage_generation=1;
        if(record.name) {
          const core::catalog::CatalogNameVersionBinding binding{
            {UuidKind::database,b.database_uuid},{UuidKind::filespace,b.filespace_uuid},
            row.row_uuid,{UuidKind::row,row.version_uuid},metadata.record.header.object_uuid,
            row.transaction_uuid,n,slot,1,1,1,metadata.catalog_generation};
          const auto name=core::catalog::EncodeCatalogNameEnvelope({binding,*record.name});
          if(!name.ok()) return Fail(E::invalid_catalog_input);
          metadata.record.payload.assign(name.bytes.begin(),name.bytes.end());
        }
        const auto encoded=core::catalog::EncodeCatalogMetadataVersion(metadata);
        if(!encoded.ok()) return Fail(encoded.diagnostic.diagnostic_code=="SB-CORE-HASH-SHA256-FAILED"
            ?E::hash_failure:E::invalid_catalog_input);
        core::datatypes::DatatypeBinaryValue cell;
        cell.type_id=core::datatypes::CanonicalTypeId::binary;cell.payload=encoded.bytes;
        row.cells.push_back({1,std::move(cell)});
        if(indexes[i]) {
          page::NativeBtreeKey key;
          key.encoded_key.assign(row.row_uuid.value.bytes.begin(),row.row_uuid.value.bytes.end());
          key.row_uuid=row.row_uuid.value;key.version_uuid=row.version_uuid;
          // SB_NATIVE_BTREE_COMPRESSED_PAGE: the cell carries its version's
          // creating transaction (the create's, 1).
          navigation_cells.push_back({std::move(key),false,{},ref(n),row.local_transaction_id});
        }
        leaf.body.rows.push_back(std::move(row));
      }
      auto encoded=EncodeNativeCatalogLeaf(leaf);
      if(!encoded.ok()) return Fail(encoded.error==NativeCatalogLeafError::resource_exhausted
        ?E::resource_exhausted:encoded.error==NativeCatalogLeafError::hash_failure
        ?E::hash_failure:encoded.error==NativeCatalogLeafError::invalid_body
        ?E::catalog_capacity_exceeded:E::invalid_catalog_input);
      save(n,std::move(encoded));
      }
      receipt.catalog_rows[i]=seed[i].size();
      if(!indexes[i]) {
        receipt.relations[i]={static_cast<u16>(i+1),6,ref(layout.bases.front()),relation_uuid};
        continue;
      }
      const auto& deps=indexes[i]->dependencies;receipt.index_dependencies[i]=deps;
      std::sort(navigation_cells.begin(),navigation_cells.end(),[](const auto& a,const auto& b) {
        return page::CompareNativeBtreeKeys(a.key,b.key)<0;
      });
      const auto node=[&](u64 n,u32 type,u16 level) {
        images[n].header.page_type=type;images[n].owner=deps.index_uuid;
        page::NativeBtreePage p;p.header=images[n].header;p.dependencies=deps;
        p.creator_transaction_uuid=creator;p.creator_local_transaction_id=1;
        p.maintenance_state=1;p.tree_level=level;return p;
      };
      // Every level, bottom-up, through the builder recovery shares
      // (SB_CATALOG_BTREE_N_LEVEL): leaves, branches, then the root.
      std::optional<NativeCreationWorkspaceResult> tree_failure;
      const bool built=detail::BuildNativeCreationCatalogBtree(layout,leaf_cells,std::move(navigation_cells),ref,node,
          [&](u64 n,const page::NativeBtreePage& p) {
        auto encoded=page::EncodeNativeBtreePage(p);
        if(!encoded.ok()) {
          tree_failure=Fail(encoded.error==page::NativeBtreeError::resource_exhausted?E::resource_exhausted:
              encoded.error==page::NativeBtreeError::hash_failure?E::hash_failure:E::encoding_failure);
          tree_failure->btree_error=encoded.error;tree_failure->failed_page_number=n;return false;
        }
        save(n,std::move(encoded));return true;
      });
      if(tree_failure)return *tree_failure;
      if(!built)return Fail(E::encoding_failure);
      receipt.relations[i]={static_cast<u16>(i+1),0x200,ref(layout.root),deps.index_uuid};
    }
    for(const auto& [artifact,bound]:resource_bindings)if(!bound.bound)return Fail(E::invalid_catalog_input);
    receipt.resource_first_page=resource_pages.empty()?0:resource_first;receipt.resource_pages=resource_pages.size();
    for(const auto& [artifact,bound]:resource_bindings)receipt.resource_fragments+=bound.fragments;
    if(name_trees.requested()) {
      // SB_NATIVE_NAME_TREES: the two name trees over the names relation, from
      // the same cell seeds the planner packed, now bound to the placed rows.
      if(!plan.name_trees)return Fail(E::encoding_failure);
      auto seeds=detail::BuildNativeCreationNameTreeCellSeeds(seed);
      if(!seeds)return Fail(E::invalid_catalog_input);
      const std::array<const page::NativeBtreeDependencies*,2> tuples{&*name_trees.authoritative,&*name_trees.uuid};
      for(unsigned t=0;t<2;++t) {
        const auto& layout=(*plan.name_trees)[t];const auto& deps=*tuples[t];
        if(layout.cells!=(*seeds)[t].size())return Fail(E::encoding_failure);
        std::vector<page::NativeBtreeCell> cells;cells.reserve(layout.cells);
        for(auto& cell_seed:(*seeds)[t]) {
          page::NativeBtreeKey key;key.encoded_key=std::move(cell_seed.key);
          key.row_uuid=seed[1][cell_seed.row].metadata.record.header.row_uuid.value;
          key.version_uuid=name_placement[cell_seed.row].second;
          page::NativeBtreeCell cell{std::move(key),false,{},ref(name_placement[cell_seed.row].first),1};
          cell.payload=std::move(cell_seed.payload);
          cells.push_back(std::move(cell));
        }
        // The planner's order (key, then row UUID) is the key order: rows are
        // distinct, so the version tie-break never decides.
        for(std::size_t i=1;i<cells.size();++i)
          if(page::CompareNativeBtreeKeys(cells[i-1].key,cells[i].key)>=0)return Fail(E::encoding_failure);
        const auto node=[&](u64 n,u32 type,u16 level) {
          images[n].header.page_type=type;images[n].owner=deps.index_uuid;
          page::NativeBtreePage p;p.header=images[n].header;p.dependencies=deps;
          p.creator_transaction_uuid=creator;p.creator_local_transaction_id=1;
          p.maintenance_state=1;p.tree_level=level;return p;
        };
        std::optional<NativeCreationWorkspaceResult> tree_failure;
        const bool built=detail::BuildNativeCreationCatalogBtree(layout.tree,0,std::move(cells),ref,node,
            [&](u64 n,const page::NativeBtreePage& p) {
          auto encoded=page::EncodeNativeBtreePage(p);
          if(!encoded.ok()) {
            tree_failure=Fail(encoded.error==page::NativeBtreeError::resource_exhausted?E::resource_exhausted:
                encoded.error==page::NativeBtreeError::hash_failure?E::hash_failure:E::encoding_failure);
            tree_failure->btree_error=encoded.error;tree_failure->failed_page_number=n;return false;
          }
          save(n,std::move(encoded));return true;
        },layout.leaf_starts);
        if(tree_failure)return *tree_failure;
        if(!built)return Fail(E::encoding_failure);
        receipt.name_tree_roots[t]=root(static_cast<u16>(22+t),layout.tree.root);
        receipt.name_tree_cells[t]=layout.cells;
        receipt.name_tree_pages[t]=1+layout.tree.navigation.size();
        for(const auto& level:layout.tree.branches)receipt.name_tree_pages[t]+=level.size();
      }
    }
    if(comment_tree) {
      // SB_NATIVE_COMMENT_TREE: the comment tree, its root alone and empty.
      if(!plan.comment_tree_root)return Fail(E::encoding_failure);
      const u64 n=*plan.comment_tree_root;
      images[n].header.page_type=0x200;images[n].owner=comment_tree->index_uuid;
      page::NativeBtreePage p;p.header=images[n].header;p.dependencies=*comment_tree;
      p.creator_transaction_uuid=creator;p.creator_local_transaction_id=1;
      p.maintenance_state=1;p.tree_level=0;
      auto encoded=page::EncodeNativeBtreePage(p);
      if(!encoded.ok()) {
        auto failed=Fail(encoded.error==page::NativeBtreeError::resource_exhausted?E::resource_exhausted:
            encoded.error==page::NativeBtreeError::hash_failure?E::hash_failure:E::encoding_failure);
        failed.btree_error=encoded.error;failed.failed_page_number=n;return failed;
      }
      save(n,std::move(encoded));
      receipt.comment_tree_root=root(24,n);
    }
    {
      // SB_SESSION_LEDGER_ROOT (plan 36 T3, owner Q165 = 1): the session
      // ledger's first page, empty (no connection, session, attachment or
      // settings-change record exists at create), under the transaction
      // inventory page type, named by page-zero root kind 25. Allocated to its
      // own object by the construction transaction like every control page.
      if(!plan.session_ledger_page)return Fail(E::encoding_failure);
      const u64 n=*plan.session_ledger_page;
      images[n].header.page_type=0x301;
      page::SessionLedgerPageFormat ledger;ledger.header=images[n].header;ledger.sequence=0;ledger.next_page=0;
      std::vector<byte> bytes(size);
      if(page::FormatSessionLedgerPage(ledger,bytes)!=page::TipPageError::none)return Fail(E::encoding_failure);
      images[n].bytes=std::move(bytes);
      const auto hash=core::hash::ComputeSha256Digest(images[n].bytes);
      if(!hash.ok())return Fail(E::hash_failure);
      images[n].sha256=hash.digest;
      receipt.session_ledger_root=root(25,n);
    }
    if(audit_chain) {
      // SB_AUDIT_CHAIN_GENESIS_PAGE (durable writers P2): page 0 of the audit chain, the genesis entry in slot 0, allocated to the
      // chain's own object (its UUID), page type 0x0518. No page-zero root names it: the catalog anchor row does.
      if(!plan.audit_chain_page)return Fail(E::encoding_failure);
      const u64 n=*plan.audit_chain_page;
      images[n].header.page_type=page::kAuditChainPageType;images[n].owner=audit_chain->chain_uuid;
      page::AuditPageFormat chain;chain.header=images[n].header;chain.chain_uuid=audit_chain->chain_uuid;chain.sequence=0;
      std::vector<byte> bytes(size);
      if(page::FormatAuditChainPage(chain,bytes)!=page::AuditChainCode::none)return Fail(E::encoding_failure);
      const auto appended=page::AppendAuditEntryBytes(bytes,0,std::span<const byte,512>(audit_chain->genesis_entry.data(),512));
      if(!appended.ok()||!appended.changed)return Fail(E::encoding_failure);
      images[n].bytes=std::move(bytes);
      const auto hash=core::hash::ComputeSha256Digest(images[n].bytes);
      if(!hash.ok())return Fail(E::hash_failure);
      images[n].sha256=hash.digest;
      receipt.audit_chain_page=n;receipt.audit_chain_uuid=audit_chain->chain_uuid;
    }
    for(const auto control:{catalog,configuration,security}) {
      const u64 n=at(control);
      page::NativeCatalogRoot c;c.header=images[n].header;c.object_uuid=images[n].owner;
      c.root_kind=control==catalog?2:control==configuration?6:7;
      c.creator_transaction_uuid=creator;c.creator_local_transaction_id=1;
      c.catalog_generation=c.schema_epoch=c.security_epoch=1;
      if(control==catalog)c.roots.assign(receipt.relations.begin(),receipt.relations.end());
      else c.roots.push_back(receipt.relations[control==configuration?4:3]);
      save(n,page::EncodeNativeCatalogRoot(c));
    }
    page::NativeFilespaceDirectory d;d.header=images[at(directory)].header;
    d.object_uuid=images[at(directory)].owner;d.directory_generation=1;
    d.creator_transaction_uuid=creator;d.creator_local_transaction_id=1;d.total_records=1;
    // SBFDIR03 (SB_CLARIFY_DIRECTORY_SBFDIR03_IN_PLACE): slot 0 is the first filespace: nil locator, no add request, no shadowed filespace, local number 0,
    // state generation 1. OLD: a sealed SBFDIR01 image with a fresh locator UUID.
    d.records.push_back({written_bootstrap,Uuid{},receipt.page_zero_uuid,1,1,total,1,{},{},Uuid{},Uuid{},0,0,0,1});
    save(at(directory),page::EncodeNativeFilespaceDirectory(d));
// SB_MGA_DATABASE_STATE (owner 2026-11-07): the administrative mode only.
    // A complete create is an online, read-write database.
    NativeDatabaseState state;state.header=images[at(system)].header;state.object_uuid=images[at(system)].owner;
    state.creator_transaction_uuid=creator;state.creator_local_transaction_id=1;
    state.mode=NativeDatabaseMode::online;state.flags=0;
    save(at(system),EncodeNativeDatabaseState(state));
  
    page::NativeRetentionPage pins;pins.header=images[at(retention)].header;pins.object_uuid=images[at(retention)].owner;
    pins.epoch=1;pins.creator_transaction_uuid=creator;pins.creator_local_transaction_id=1;
    save(at(retention),page::EncodeNativeRetentionPage(pins));
    const auto derived=mga::ComputeLocalTransactionHorizons(creator_inventory);
    if(!derived.ok()) return Fail(E::encoding_failure);
    // The horizons are the in-place inventory's counters (no horizon root).
    // OLD: `for(i=maps;i>0;--i)` with the map page at index i; NEW: map k (1-based) sits at page k+reserved.
    for(u64 k=maps;k>0;--k) {
      const u64 i=k+reserved;
      page::AllocationMapInplaceFormat f;f.header=images[i].header;f.object_uuid=map_object;f.sequence=k-1;
      f.first_page=(k-1)*coverage;f.total_pages=total;
      // NEW (growth S2, SB_CLARIFY_ALLOCATION_MAP_V2): every map has FULL coverage (family version 2), so the last map also covers slots beyond
      // total_pages (beyond extent: free, recordless, never allocatable) and a later growth inside its range needs no map write.
      // OLD: f.slots=min(coverage,total-first) (a short last map, family version 1).
      f.slots=static_cast<u32>(coverage);
      f.creator_transaction_uuid=creator;f.creator_local_transaction_id=1;
      if(k<maps){f.next_page=i+1;f.next_generation=images[i+1].header.page_generation;}
      std::vector<page::NativeAllocationState> states(f.slots,page::NativeAllocationState::free);
      std::vector<page::NativeAllocationRecord> records;
      const auto end=std::min(f.first_page+f.slots,static_cast<u64>(images.size()));
      for(u64 n=f.first_page;n<end;++n) {
        const auto& image=images[n];states[n-f.first_page]=page::NativeAllocationState::allocated;
        records.push_back({n,image.allocation,image.header.page_uuid,image.owner,creator,1,1,0,image.header.page_type});
      }
      InplaceMapImage encoded;encoded.bytes.resize(size);
      encoded.error=page::EncodeAllocationMapInplacePage(f,states,records,encoded.bytes);
      save(i,std::move(encoded));
    }
    disk::FilespacePageZero zero;zero.bootstrap=written_bootstrap;zero.page_uuid=receipt.page_zero_uuid;
    zero.creation_operation_uuid=request.operation_uuid;zero.writer_identity_uuid=request.writer_uuid;
    zero.page_generation=zero.root_set_generation=1;zero.total_pages=total;zero.free_pages=receipt.free_pages;
    zero.creation_utc_millis=request.creation_utc_millis;
    // SB_PAGE_ZERO_RESOURCE_RESERVATION (owner ruling D, 2026-12-16): the open's resource-stage figure, readable before the catalog (0: no
    // stored pack). OLD: family +220 was reserved zero.
    if(!resource_bindings.empty()) {
      const auto working=core::catalog::CatalogResourceStageWorkingBytes(resource_content_total,resource_largest_body);
      const auto kib=working?core::catalog::CatalogResourceReservationKib(*working):std::nullopt;
      if(!kib)return Fail(E::catalog_capacity_exceeded);
      zero.resource_reservation_kib=*kib;
    }
    // The fixed-root graph names kinds 1-8 and 10 (no kind 9 checkpoint).
    // OLD: a 10-entry list whose kind-9 entry at(checkpoint) was skipped.
    const std::array<std::pair<u16,u64>,9> zero_roots{{{1,at(system)},{2,at(catalog)},{3,1+reserved},
      {4,at(inventory)},{5,at(directory)},{6,at(configuration)},{7,at(security)},{8,at(catalog)},{10,at(retention)}}};
    for(const auto& [kind,page]:zero_roots)zero.roots.push_back(root(kind,page));
    // SB_NATIVE_NAME_TREES: kinds 22 and 23, after the fixed roots.
    for(const auto& tree_root:receipt.name_tree_roots)if(tree_root)zero.roots.push_back(*tree_root);
    // SB_NATIVE_COMMENT_TREE: kind 24, after them.
    if(receipt.comment_tree_root)zero.roots.push_back(*receipt.comment_tree_root);
    // SB_SESSION_LEDGER_ROOT: kind 25, after them.
    if(receipt.session_ledger_root)zero.roots.push_back(*receipt.session_ledger_root);
    auto encoded_zero=disk::EncodeFilespacePageZero(zero);
    if(!encoded_zero.ok()) return Fail(
        encoded_zero.error==disk::FilespacePageZeroError::resource_exhausted?E::resource_exhausted:
        encoded_zero.error==disk::FilespacePageZeroError::hash_provider_failure?E::hash_failure:E::encoding_failure);
    images[0].bytes=std::move(*encoded_zero.bytes);
    // The region's later pages (page 1 at 4096) are carried by images[0].bytes; they are written zero first and
    // overwritten with page zero (the commit point), so their own image is the zero page.
    for(u64 n=1;n<=reserved;++n)images[n].bytes.assign(size,0);
    // The readback's backing (below, in the write) is sized from the budget;
    // a budget it cannot size is refused here, before any write.
    // (Was: checked after the write, before the readback.)
    if(budget>(std::numeric_limits<std::size_t>::max()-(std::size_t{1}<<20))/2)return Fail(E::resource_exhausted);

    // Q134: the assembly is complete. Everything the write needs moves into
    // the plan; nothing below this point is decided without a device.
    auto planned_state=std::make_unique<NativeCreationWorkspacePlan::State>();
    planned_state->request=request;planned_state->budget=budget;planned_state->size=size;
    planned_state->total=total;planned_state->maps=maps;
    planned_state->images=std::move(images);planned_state->plan=std::move(plan);
    planned_state->receipt=std::move(receipt);
    planned_state->name_trees=name_trees;planned_state->comment_tree=comment_tree;
    for(u64 n=resource_first;n<resource_end;++n)
      planned_state->resource_records.emplace_back(planned_state->images[n].owner,planned_state->images[n].header.page_uuid);
    out=std::move(planned_state);
    NativeCreationWorkspaceResult done;done.error=E::none;return done;
  }catch(E error){return Fail(error);}
   catch(const std::bad_alloc&){return Fail(E::resource_exhausted);}
   catch(const std::length_error&){return Fail(E::resource_exhausted);}
   catch(...){return Fail(E::io_failure);}  // as the combined function did
}

// SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN (owner Q134 = 1, 2026-11-14): the
// write. The caller holds the device guard and has checked the device. It
// writes the plan's images, syncs, reads them back, writes page zero last and
// verifies the file the way the server opens it. Its only refusals are the
// device's: I/O, readback mismatch, and a file that does not read back as
// the graph the plan built.
// Q140 (SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK): `progress` is the caller's
// and is set before each step is issued, so a failure or an exception at any
// point leaves it saying at least how far the write went.
NativeCreationWorkspaceResult WriteWorkspaceImpl(disk::FileDevice& device,
    NativeCreationWorkspacePlan::State& planned_state,NativeCreationWriteProgress& progress) noexcept {
  progress=NativeCreationWriteProgress::no_write_issued;
  try {
    const auto& request=planned_state.request;const auto& b=request.bootstrap;
    const u64 budget=planned_state.budget,size=planned_state.size,total=planned_state.total;
    auto& images=planned_state.images;const auto& plan=planned_state.plan;const auto& layouts=plan.relations;
    auto& receipt=planned_state.receipt;const auto& name_trees=planned_state.name_trees;
    const auto& comment_tree=planned_state.comment_tree;
    const Uuid creator=request.creator.transaction_uuid.value;
    const auto ref=[&](u64 n){return disk::NativePageReference{b.filespace_uuid,n,1,b.page_size_profile_uuid};};

    // No writes before the complete graph, identities and receipt are prepared.
    // Device writes are ordered/durable. Coalesce zero initialization within
    // the caller's existing image allowance instead of paying one durable
    // write per page. Keep one image of headroom and cap the working buffer;
    // exact-minimum callers still use the original single-page path.
    // SB_NATIVE_RESOURCE_ARTIFACTS: the image allowance includes the content pages (the layout's budget). OLD: budget/size-images.size()-1.
    const u64 image_allowance=budget/size+plan.resource_pages;
    if(image_allowance<images.size()+1)return Fail(E::resource_exhausted);
    // NEW (2026-12-15): the batch is at least 16 pages and at least 1 MiB (256 pages at 4096, 16 at 128K, unchanged at 64K and up), still
    // within the image allowance: each batch is one O_DSYNC write, and at 4096 the 64 KiB batch made a create with the stored resource
    // pack wait ~17 s on ~2900 durable writes. OLD: std::min<u64>({16,total,image_allowance-images.size()-1}).
    const u64 zero_batch_pages=std::min<u64>({std::max<u64>(16,(u64{1}<<20)/size),total,image_allowance-images.size()-1});
    std::vector<byte> scratch(zero_batch_pages*size,0);
    const auto write=[&](u64 n,const auto& bytes) {
      const auto io=device.WriteAt(n*size,bytes.data(),bytes.size());
      return io.ok()&&io.bytes_transferred==bytes.size();
    };
    const auto compare=[&](u64 n,const std::vector<byte>* expected)->E {
      const auto io=device.ReadAt(n*size,scratch.data(),scratch.size());
      if(!io.ok()||io.bytes_transferred!=scratch.size())return E::io_failure;
      if(expected?scratch!=*expected:!std::all_of(scratch.begin(),scratch.end(),[](byte b){return !b;}))return E::readback_mismatch;
      return E::none;
    };
    progress=NativeCreationWriteProgress::page_zero_never_issued;  // Q140
    for(u64 n=0;n<total;) {
      const u64 pages=std::min(zero_batch_pages,total-n),bytes=pages*size;
      const auto io=device.WriteAt(n*size,scratch.data(),bytes);
      if(!io.ok()||io.bytes_transferred!=bytes)return Fail(E::io_failure);
      n+=pages;
    }
    // (2026-12-15) the buffer keeps its zero_batch_pages size for the image runs below; OLD: scratch.resize(size) here.
// SB_NATIVE_FIXED_ROOT_READ: careful write. Every page but page zero,
    // a barrier and a full readback (page zero still zero); then page zero,
    // a barrier and its readback. Page zero is the commit point: a file
    // whose page zero is not complete is not a database.
    // NEW: the page-zero region's extra pages (page 1 at 4096) are zero until the commit write of page zero covers them; they are not written twice.
    // OLD: every page from 1 was written.
    const u64 region_extra=disk::FilespacePageZeroRegionPages(static_cast<u32>(size))-1;
    // SB_NATIVE_RESOURCE_ARTIFACTS (2026-12-15): contiguous page images are written in runs of up to zero_batch_pages pages through the
    // zero-initialization buffer above (already inside the image allowance), not one durable write per page: the stored resource pack
    // adds thousands of content pages (22k at 4096), and one O_DSYNC write each cost ~3 ms (a 4096 create took 76 s, all of it waiting
    // on per-page durable writes). Same pages, same bytes, same barrier and full readback below; only the write grouping changes.
    // OLD: for(u64 n=1;n<images.size();++n){if(n<=region_extra)continue;if(!write(n,images[n].bytes))return Fail(E::io_failure);}
    {
      u64 run_first=0,run_pages=0;
      const auto flush=[&]{
        if(!run_pages)return true;
        const auto io=device.WriteAt(run_first*size,scratch.data(),run_pages*size);
        const bool ok=io.ok()&&io.bytes_transferred==run_pages*size;
        run_pages=0;return ok;
      };
      for(u64 n=1;n<images.size();++n) {
        if(n<=region_extra)continue;
        if(zero_batch_pages<2||images[n].bytes.size()!=size) {
          if(!flush()||!write(n,images[n].bytes))return Fail(E::io_failure);
          continue;
        }
        if(run_pages&&(run_first+run_pages!=n||run_pages==zero_batch_pages)&&!flush())return Fail(E::io_failure);
        if(!run_pages)run_first=n;
        std::copy(images[n].bytes.begin(),images[n].bytes.end(),scratch.begin()+static_cast<std::ptrdiff_t>(run_pages*size));
        ++run_pages;
      }
      if(!flush())return Fail(E::io_failure);
    }
    scratch.resize(size);
    if(!device.Sync().ok())return Fail(E::io_failure);
    for(u64 n=0;n<total;++n) {
      const auto error=compare(n,n>0&&n<images.size()?&images[n].bytes:nullptr);
      if(error!=E::none){auto failed=Fail(error);failed.failed_page_number=n;return failed;}
    }
    progress=NativeCreationWriteProgress::page_zero_issued;  // Q140: from here, never removed
    if(!write(0,images[0].bytes)||!device.Sync().ok())return Fail(E::io_failure);
    scratch.resize(images[0].bytes.size());  // the whole page-zero region (OLD: one page)
    if(const auto error=compare(0,&images[0].bytes);error!=E::none){
      auto failed=Fail(error);failed.failed_page_number=0;return failed;
    }
  
    images.clear();std::vector<byte>().swap(scratch);
    const std::vector<disk::NativeFilespaceDevice> devices{{b.filespace_uuid,b.page_size_profile_uuid,&device}};
    // SB_NATIVE_FIXED_ROOT_READ: read the file back the way the server does.
    // The backed fixed-root lease verifies page zero, the in-place inventory,
    // the allocation chain and the directory, and binds every fixed root to
    // an allocated page of its type and object created by a committed
    // transaction. Every catalog relation page is then bound to its own
    // allocation record, and every relation is read through page zero below.
    // Q134: the plan refuses such a budget before any write; kept as a guard.
    if(budget>(std::numeric_limits<std::size_t>::max()-(std::size_t{1}<<20))/2)return Fail(E::resource_exhausted);
    const std::size_t backing_bytes=static_cast<std::size_t>(budget)*2+(std::size_t{1}<<20);
    std::unique_ptr<byte[]> backing(new byte[backing_bytes]);
    auto fixed=AcquireNativeFixedRootBackedLease(b.database_uuid,devices,b.filespace_uuid,
        {budget,backing_bytes},{backing.get(),backing_bytes});
    if(!fixed.ok()) {
      struct {NativeFixedRootMemoryError fixed_root_error;disk::FilespacePageZeroError page_zero_error;
        page::NativeInventoryError inventory_error;page::NativeAllocationError allocation_error;
        page::NativeDirectoryError directory_error;} findings{fixed.error,fixed.page_zero_error,fixed.inventory_error,
        fixed.allocation_error,fixed.directory_error};
      return Fail(FixedRootCause(findings));
    }
    const auto& lease=*fixed.lease;
    if(lease.identity().page_zero_uuid!=receipt.page_zero_uuid||lease.identity().filespace_uuid!=b.filespace_uuid||
        lease.identity().database_uuid!=b.database_uuid)return Fail(E::graph_failure);
    for(const auto& r:lease.roots()){
      if(r.kind==24) {  // SB_NATIVE_COMMENT_TREE
        if(!receipt.comment_tree_root||receipt.comment_tree_root->page_number!=r.page_number||
            receipt.comment_tree_root->object_uuid!=r.object_uuid||r.page_type!=0x200)return Fail(E::graph_failure);
        continue;
      }
      if(r.kind==25) {  // SB_SESSION_LEDGER_ROOT
        if(!receipt.session_ledger_root||receipt.session_ledger_root->page_number!=r.page_number||
            receipt.session_ledger_root->object_uuid!=r.object_uuid||r.page_type!=0x301)return Fail(E::graph_failure);
        continue;
      }
      const bool tree=r.kind==22||r.kind==23;
      if(r.kind==9||(r.kind>10&&!tree)||(tree&&!name_trees.requested()))return Fail(E::graph_failure);
      if(tree&&(!receipt.name_tree_roots[r.kind-22]||receipt.name_tree_roots[r.kind-22]->page_number!=r.page_number||
          receipt.name_tree_roots[r.kind-22]->object_uuid!=r.object_uuid||r.page_type!=0x200))return Fail(E::graph_failure);
    }
    if(name_trees.requested()&&(!lease.Root(22)||!lease.Root(23)))return Fail(E::graph_failure);
    if(comment_tree.has_value()!=(lease.Root(24)!=nullptr))return Fail(E::graph_failure);
    if(!lease.Root(25))return Fail(E::graph_failure);  // SB_SESSION_LEDGER_ROOT: every create has one
    const auto allocated=[&](const auto& target,u32 type,const Uuid& owner)->E {
      if(target.filespace_uuid!=b.filespace_uuid||target.page_size_profile_uuid!=b.page_size_profile_uuid)return E::graph_failure;
      std::vector<byte> bytes(size);
      const auto io=device.ReadAt(target.page_number*size,bytes.data(),bytes.size());
      if(!io.ok()||io.bytes_transferred!=bytes.size())return E::io_failure;
      const disk::NativeCommonPageHeaderBinding binding{{b.database_uuid,b.filespace_uuid,b.page_size_profile_uuid},
        target.page_number,target.page_generation,type,{}};
      const auto header=disk::DecodeNativeCommonPageHeader(bytes.data(),128,&binding);
      if(!header.ok())return Cause(header.error);
      const auto* record=detail::NativeFixedRootRecord(lease.allocation(),target.page_number);
      return record&&record->owner_uuid==owner&&record->page_uuid==header.header->page_uuid&&record->page_type==type&&
          record->page_generation==target.page_generation&&record->creator_transaction_uuid==creator&&
          record->creator_local_transaction_id==1&&record->creator_operation_uuid.is_nil()?E::none:E::graph_failure;
    };
    for(const auto& r:receipt.relations)
      if(const auto error=allocated(r.page,r.page_type,r.object_uuid);error!=E::none){auto failed=Fail(error);failed.failed_page_number=r.page.page_number;return failed;}
    for(unsigned i=0;i<layouts.size();++i) {
      for(const auto n:layouts[i].bases)
        if(const auto error=allocated(ref(n),6,receipt.relation_uuids[i]);error!=E::none){auto failed=Fail(error);failed.failed_page_number=n;return failed;}
      for(const auto n:layouts[i].navigation)
        if(const auto error=allocated(ref(n),0x202,receipt.index_dependencies[i]->index_uuid);error!=E::none){auto failed=Fail(error);failed.failed_page_number=n;return failed;}
      for(const auto& level:layouts[i].branches)for(const auto n:level)
        if(const auto error=allocated(ref(n),0x201,receipt.index_dependencies[i]->index_uuid);error!=E::none){auto failed=Fail(error);failed.failed_page_number=n;return failed;}
    }
    if(plan.session_ledger_page)  // SB_SESSION_LEDGER_ROOT: allocated to its own object, the transaction inventory type.
      if(const auto error=allocated(ref(*plan.session_ledger_page),0x301,receipt.session_ledger_root->object_uuid);error!=E::none){
        auto failed=Fail(error);failed.failed_page_number=*plan.session_ledger_page;return failed;}
    if(plan.audit_chain_page)  // SB_AUDIT_CHAIN_GENESIS_PAGE: allocated to the chain's object, page type 0x0518.
      if(const auto error=allocated(ref(*plan.audit_chain_page),page::kAuditChainPageType,receipt.audit_chain_uuid);error!=E::none){
        auto failed=Fail(error);failed.failed_page_number=*plan.audit_chain_page;return failed;}
    // SB_NATIVE_RESOURCE_ARTIFACTS: every content page is allocated to its artifact, type 0x0014, by the construction transaction. The
    // bytes were compared above; this checks the records the lease read (no page is read again).
    if(planned_state.resource_records.size()!=plan.resource_pages)return Fail(E::graph_failure);
    for(u64 k=0;k<plan.resource_pages;++k) {
      const u64 n=plan.resource_first_page+k;
      const auto* record=detail::NativeFixedRootRecord(lease.allocation(),n);
      const auto& [owner,page_uuid]=planned_state.resource_records[k];
      if(!record||record->owner_uuid!=owner||record->page_uuid!=page_uuid||record->page_type!=kNativeResourceContentPageType||
          record->page_generation!=1||record->creator_transaction_uuid!=creator||record->creator_local_transaction_id!=1||
          !record->creator_operation_uuid.is_nil()){auto failed=Fail(E::graph_failure);failed.failed_page_number=n;return failed;}
    }
    if(plan.comment_tree_root)  // SB_NATIVE_COMMENT_TREE: allocated to the tree's index.
      if(const auto error=allocated(ref(*plan.comment_tree_root),0x200,comment_tree->index_uuid);error!=E::none){
        auto failed=Fail(error);failed.failed_page_number=*plan.comment_tree_root;return failed;}
    if(plan.name_trees)for(unsigned t=0;t<2;++t) {
      // SB_NATIVE_NAME_TREES: every tree page is allocated to the tree's index.
      const auto& layout=(*plan.name_trees)[t].tree;const auto& index=t?name_trees.uuid->index_uuid:name_trees.authoritative->index_uuid;
      if(const auto error=allocated(ref(layout.root),0x200,index);error!=E::none){auto failed=Fail(error);failed.failed_page_number=layout.root;return failed;}
      for(const auto n:layout.navigation)
        if(const auto error=allocated(ref(n),0x202,index);error!=E::none){auto failed=Fail(error);failed.failed_page_number=n;return failed;}
      for(const auto& level:layout.branches)for(const auto n:level)
        if(const auto error=allocated(ref(n),0x201,index);error!=E::none){auto failed=Fail(error);failed.failed_page_number=n;return failed;}
    }
  
    const NativeCatalogSource catalog_source=NativeCatalogSource::PageZero(b.filespace_uuid);
    for(std::size_t i=0;i<receipt.relations.size();++i) {
      const auto& relation=receipt.relations[i];
      if(!receipt.index_dependencies[i]) {
        const auto leaf=ReadNativeCatalogLeafFromOpenDevice(device,b.database_uuid,relation);
        if(!leaf.ok()||leaf.page->body.rows.size()!=receipt.catalog_rows[i])return Fail(
            leaf.error==NativeCatalogLeafError::resource_exhausted?E::resource_exhausted:
            leaf.error==NativeCatalogLeafError::hash_failure?E::hash_failure:
            leaf.error==NativeCatalogLeafError::io_failure?E::io_failure:E::graph_failure);
      }
      if(receipt.catalog_rows[i]||receipt.index_dependencies[i]) {
        const auto committed=ReadNativeCommittedCatalogVersionsFromOpenDevices(b.database_uuid,
          devices,catalog_source,2,static_cast<u16>(i+1),
          {receipt.relation_uuids[i],receipt.index_dependencies[i]},budget);
        if(!committed.ok()||committed.rows.size()!=receipt.catalog_rows[i]) {
          auto failed=Fail(committed.error==NativePinnedCatalogReadError::resource_exhausted?E::resource_exhausted:
              committed.error==NativePinnedCatalogReadError::io_failure?E::io_failure:
              committed.source.relation.error==NativeCatalogRelationError::resource_exhausted?E::resource_exhausted:
              committed.source.relation.error==NativeCatalogRelationError::hash_failure?E::hash_failure:E::graph_failure);
          failed.failed_page_number=relation.page.page_number;
          failed.catalog_read_error=committed.error;failed.catalog_relation_error=committed.source.relation.error;
          failed.btree_error=committed.source.relation.tree_error;
          if(failed.error==E::graph_failure)failed.error=Cause(committed.source.error);
          if(failed.error==E::graph_failure)failed.error=Cause(committed.source.relation.error);
          if(failed.error==E::graph_failure)failed.error=Cause(committed.source.relation.tree_error);
          if(failed.error==E::graph_failure)failed.error=Cause(committed.source.relation.leaf_error);
          if(failed.error==E::graph_failure&&committed.source.page_zero_source)failed.error=FixedRootCause(committed.source);
          return failed;
        }
      }
    }
    NativeCreationWorkspaceResult result;result.error=E::none;result.receipt=std::move(receipt);return result;
  }catch(E error){return Fail(error);}
   catch(const std::bad_alloc&){return Fail(E::resource_exhausted);}
   catch(const std::length_error&){return Fail(E::resource_exhausted);}
   catch(...){return Fail(E::io_failure);}
}
}  // namespace

NativeCreationWorkspacePlanResult PlanIndexedNativeCreationWorkspace(
    const NativeFilespaceInitializationRequest& request,const NativeCreationCatalogSeed& seed,
    const NativeCreationCatalogIndexes& indexes,u64 budget,core::uuid::StandaloneUuidV7Issuer& issuer,
    const NativeCreationCatalogNameTrees& name_trees,
    const std::optional<page::NativeBtreeDependencies>& comment_tree,
    const std::optional<NativeCreationAuditChainSeed>& audit_chain,
    const NativeCreationResourceArtifacts* resources) noexcept {
  NativeCreationWorkspacePlanResult result;
  std::unique_ptr<NativeCreationWorkspacePlan::State> state;
  const auto planned=PlanWorkspaceImpl(nullptr,request,seed,indexes,budget,issuer,name_trees,comment_tree,state,audit_chain,resources);
  result.error=planned.error;result.failed_page_number=planned.failed_page_number;result.btree_error=planned.btree_error;
  result.capacity_bound=planned.capacity_bound;  // Q144
  if(planned.error==E::none&&state)result.plan=NativeCreationWorkspacePlan(std::move(state));
  else if(planned.error==E::none)result.error=E::invalid_request;
  return result;
}

NativeCreationWorkspaceResult WriteNativeCreationWorkspacePlanOnOpenDevice(
    disk::FileDevice& device,NativeCreationWorkspacePlan&& plan) noexcept {
  // The plan is consumed: whatever happens below, it is not written twice.
  auto state=plan.release();
  if(!state)return Fail(E::invalid_request);
  const auto guard=device.AcquireOperationGuard();
  if(const auto checked=CheckOwnedEmptyDevice(device);checked!=E::none){
    auto failed=Fail(checked);failed.write_progress=NativeCreationWriteProgress::no_write_issued;return failed;}
  auto progress=NativeCreationWriteProgress::unknown;
  auto written=WriteWorkspaceImpl(device,*state,progress);
  written.write_progress=progress;
  return written;
}

NativeCreationWorkspaceResult InitializeIndexedNativeCreationWorkspaceOnOpenDevice(
    disk::FileDevice& device,const NativeFilespaceInitializationRequest& request,
    const NativeCreationCatalogSeed& seed,const NativeCreationCatalogIndexes& indexes,u64 budget,
    core::uuid::StandaloneUuidV7Issuer& issuer,const NativeCreationCatalogNameTrees& name_trees,
    const std::optional<page::NativeBtreeDependencies>& comment_tree,
    const std::optional<NativeCreationAuditChainSeed>& audit_chain,
    const NativeCreationResourceArtifacts* resources) noexcept {
  // Q134: plan then write, under one device guard, with the device checked at
  // the point the combined function always checked it (same refusal order).
  const auto guard=device.AcquireOperationGuard();
  std::unique_ptr<NativeCreationWorkspacePlan::State> state;
  auto planned=PlanWorkspaceImpl(&device,request,seed,indexes,budget,issuer,name_trees,comment_tree,state,audit_chain,resources);
  if(planned.error!=E::none){planned.write_progress=NativeCreationWriteProgress::no_write_issued;return planned;}
  if(!state){auto failed=Fail(E::invalid_request);failed.write_progress=NativeCreationWriteProgress::no_write_issued;return failed;}
  auto progress=NativeCreationWriteProgress::unknown;
  auto written=WriteWorkspaceImpl(device,*state,progress);
  written.write_progress=progress;
  return written;
}
}  // namespace scratchbird::storage::database
