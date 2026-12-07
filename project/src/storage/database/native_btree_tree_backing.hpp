// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_index_btree_page.hpp"
#include "native_storage_memory.hpp"
#include "disk_device.hpp"
#include "uuid.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <limits>
#include <memory>
#include <system_error>
#include <type_traits>

namespace scratchbird::storage::database {
struct NativeBtreeTreeMemoryLimits {
  std::size_t maximum_pages=0,maximum_retained_image_bytes=0;
  // SEARCH_KEY: SB_FILESPACE_PER_MEMBER_BUFFERS (filespace catalog step 1). The scratch that holds ONE member's page-zero image at a time (each member is
  // read into it in turn): the LARGEST single member region, in bytes. 0 = the old derivation, the region of the workspace profile. The workspace profile
  // (`maximum_profile`) is the page profile of the member that holds the tree's pages; the retained image bytes are a byte budget in which each page costs
  // ITS OWN size (not the profile's), so a member of another page size needs no larger tree workspace unless a page of it is read (refused at the page).
  std::size_t page_zero_bytes=0;
};
inline std::size_t NativeBtreeZeroScratchBytes(std::size_t largest,const NativeBtreeTreeMemoryLimits& limits) noexcept {
  return limits.page_zero_bytes?limits.page_zero_bytes:disk::FilespacePageZeroRegionBytes(largest);
}
// Index cells per page of the native catalog B-tree, by page size: one
// definition for the creation layout that builds the tree and for the bounds
// that read it back (SB_NATIVE_HOSTED_CATALOG_ROW_BOUND). Construction builds
// as many levels as the rows need (SB_CATALOG_BTREE_N_LEVEL).
// SB_NATIVE_BTREE_COMPRESSED_PAGE (owner Q37 = 1): pages are SBBTP002, whose
// cells are prefix-compressed and vary in size; the shape uses the largest a
// row-UUID tree's cell can be, so every planned page encodes: 62 bytes for a
// leaf cell (flags, shared and suffix counts 1 each, the whole 16-byte key as a
// restart cell stores it, the version UUID 16, a creator up to 10 bytes of
// LEB128, a compact reference 16, a quarter-byte share of the jump table rounded
// up), at least as large as a branch cell, after the 640-byte prefix; a leaf or
// branch also carries two 56-byte fences, the root none. (SBBTP001's fixed cell
// was 164 bytes.)
inline constexpr std::size_t kNativeCatalogBtreeWorstCellBytes = 62;
inline constexpr std::size_t NativeCatalogBtreeRootCells(std::size_t page_size) noexcept {
  return page_size>640?(page_size-640)/kNativeCatalogBtreeWorstCellBytes:0;
}
inline constexpr std::size_t NativeCatalogBtreeLeafCells(std::size_t page_size) noexcept {
  return page_size>640+112?(page_size-640-112)/kNativeCatalogBtreeWorstCellBytes:0;
}
// SEARCH_KEY: SB_CATALOG_BTREE_N_LEVEL. The shape of the native catalog B-tree
// that native create builds for `rows` index cells, and that the read bounds
// size against. Leaves hold NativeCatalogBtreeLeafCells cells each. While a
// level has more pages than the root can point to (root cells + 1 children),
// a branch level is added above it, each branch pointing to up to leaf cells
// + 1 children. Rows that fit the root alone make a one-page tree whose root is
// its leaf. level_pages[l] counts the pages at tree level l; the root is
// level depth-1. depth 0 means no shape: a page size with no cell room, or a
// tree deeper than kMaximumDepth (not reachable from a canonical page size).
struct NativeCatalogBtreeShape {
  static constexpr std::size_t kMaximumDepth=16;
  std::size_t depth=0;
  std::array<std::size_t,kMaximumDepth> level_pages{};
  constexpr bool ok() const noexcept {return depth!=0;}
  // Leaf pages under the root; zero when the root is the only page.
  constexpr std::size_t leaves() const noexcept {return depth>1?level_pages[0]:0;}
  // Branch pages between the leaves and the root.
  constexpr std::size_t branches() const noexcept {
    std::size_t n=0;for(std::size_t l=1;l+1<depth;++l)n+=level_pages[l];return n;
  }
  constexpr std::size_t pages() const noexcept {return depth?leaves()+branches()+1:0;}
};
inline constexpr NativeCatalogBtreeShape NativeCatalogBtreeShapeFor(std::size_t page_size,std::size_t rows) noexcept {
  NativeCatalogBtreeShape shape;
  const auto root=NativeCatalogBtreeRootCells(page_size),cells=NativeCatalogBtreeLeafCells(page_size);
  if(!root||!cells)return shape;
  if(rows<=root){shape.depth=1;shape.level_pages[0]=1;return shape;}
  std::size_t level=0,count=rows/cells+(rows%cells!=0);
  shape.level_pages[level++]=count;
  while(count>root+1) {
    if(level+1>=NativeCatalogBtreeShape::kMaximumDepth)return {};
    count=count/(cells+1)+(count%(cells+1)!=0);
    shape.level_pages[level++]=count;
  }
  shape.level_pages[level++]=1;shape.depth=level;
  return shape;
}
enum class NativeBtreeTreeMemoryError {
  none, invalid_request, memory_binding_failure, memory_allocation_failure,
  tree_failure, resource_exhausted, lock_failure
};
struct NativeBtreeTreeReadResult {
  NativeBtreeTreeMemoryError error=NativeBtreeTreeMemoryError::invalid_request;
  NativeStorageMemoryError memory_error=NativeStorageMemoryError::none;
  page::NativeBtreeError tree_error=page::NativeBtreeError::none;
  disk::FilespaceBootstrapError bootstrap_error=disk::FilespaceBootstrapError::none;
  disk::FilespacePageZeroError page_zero_error=disk::FilespacePageZeroError::none;
  core::platform::Status allocation_status,io_status;
  core::platform::DiagnosticRecord allocation_diagnostic,io_diagnostic;
  disk::BoundedIoResult io;
  core::platform::Uuid io_filespace_uuid;
  core::platform::u64 physical_bytes_read=0,retained_image_bytes=0;
  std::span<const page::NativeBtreePageViewResult> pages;
  std::span<const std::size_t> leaves;
  bool ok() const noexcept {return error==NativeBtreeTreeMemoryError::none&&!pages.empty()&&!leaves.empty();}
};
struct NativeBtreeTreeMemoryResult : NativeBtreeTreeReadResult {
  NativeStorageArena arena;
  bool ok() const noexcept {return NativeBtreeTreeReadResult::ok()&&bool(arena);}
};
namespace btree_memory_detail {
using core::platform::Uuid;
using core::platform::u64;
using core::platform::byte;
using Lock=std::unique_lock<std::recursive_mutex>;
using Batch=disk::FileDevice::ReadLatencyBatch;
constexpr auto missing=std::numeric_limits<std::size_t>::max();
struct Pending {
  disk::NativePageReference ref;
  std::size_t parent=missing;
  core::platform::u16 level=0;
  std::optional<page::NativeBtreeKeyView> low,high;
  bool unlisted=false;  // SB_CATALOG_SPLIT_LAG: reached by a sibling link only
};
struct File {
  disk::NativeFilespaceDevice source;
  u64 total_pages=0;
  core::platform::u32 size=0,flags=0,role=0;
};
// Explicit construction counts cover partial lock acquisition. Unlock every
// device before observations publish, then release backing in the caller.
struct Fences {
  Lock* locks=nullptr;Batch* batches=nullptr;
  std::size_t locked=0,observations=0;
  ~Fences(){while(locked)std::destroy_at(locks+--locked);
    while(observations)std::destroy_at(batches+--observations);}
};
inline u64 Hash(const Uuid& id,u64 number=0) noexcept {
  u64 h=14695981039346656037ULL;
  for(auto b:id.bytes){h^=b;h*=1099511628211ULL;}
  for(unsigned i=0;i<8;++i){h^=(number>>(8*i))&255;h*=1099511628211ULL;}
  return h;
}
inline std::size_t LargestProfile(std::span<const disk::NativeFilespaceDevice> files) noexcept {
  std::size_t largest=0;
  for(const auto& f:files){const auto* p=disk::FindCanonicalFilespacePageProfile(f.page_size_profile_uuid);
    if(!p)return 0;largest=std::max(largest,static_cast<std::size_t>(p->page_size_bytes));}
  return largest;
}
} // namespace btree_memory_detail

// Complete physical backing, not a retained-image estimate. A zero result means
// invalid/overflowing limits. Sparse trees still retain the admitted full charge.
inline std::size_t NativeBtreeTreeWorkspaceBytes(const core::platform::Uuid& maximum_profile,
    std::size_t maximum_devices,NativeBtreeTreeMemoryLimits limits) noexcept {
  using namespace btree_memory_detail;
  const auto* profile=disk::FindCanonicalFilespacePageProfile(maximum_profile);
  const auto largest=profile?profile->page_size_bytes:0;const auto n=limits.maximum_pages;
  if(!largest||!maximum_devices||!n||!limits.maximum_retained_image_bytes||n>(missing-1)/2)return 0;
  std::size_t bytes=0;
  const auto add=[&](std::size_t count,std::size_t width,std::size_t alignment){
    if(count>(missing-(alignment-1))/width)return false;
    const auto amount=count*width+alignment-1;
    if(amount>missing-bytes)return false;bytes+=amount;return true;};
  const auto array=[&]<class T>(std::size_t count){return add(count,sizeof(T),alignof(T));};
  if(!array.template operator()<disk::NativeFilespaceDevice>(maximum_devices)||!array.template operator()<File>(maximum_devices)||!array.template operator()<Lock>(maximum_devices)||
     !array.template operator()<Batch>(maximum_devices)||!array.template operator()<Pending>(n)||
     !array.template operator()<page::NativeBtreePageViewResult>(n)||
     !array.template operator()<std::size_t>(n)||!array.template operator()<std::size_t>(std::min(n,std::size_t{65536}))||
     !array.template operator()<std::size_t>(2*n+1)||!array.template operator()<std::size_t>(2*n+1)||
     !array.template operator()<page::NativeBtreeCellView>(limits.maximum_retained_image_bytes/page::kNativeBtreeMinimumCellBytes)||
     !array.template operator()<page::NativeBtreeReferenceSlot>(page::NativeBtreePageViewBackingRequirements(largest).reference_slots)||
     !array.template operator()<disk::FilespaceRootReference>(32)||
     !add(NativeBtreeZeroScratchBytes(largest,limits),1,largest)||!add(limits.maximum_retained_image_bytes,1,largest)||  // OLD: add(largest,1,largest) (page zero was one page); step 1: the scratch is the largest MEMBER region when given
     // SB_NATIVE_BTREE_COMPRESSED_PAGE: each page's rebuilt keys, at most its size.
     !add(limits.maximum_retained_image_bytes,1,1))return 0;
  return bytes;
}

class NativeBtreeTreePreparedMemory;
struct NativeBtreeTreePreparedResult;
namespace btree_memory_detail { struct Reader; }
class NativeBtreeTreeLeaseReader;
class NativeBtreeTreePreparedMemory {
 public:
  NativeBtreeTreePreparedMemory() noexcept=default;
  NativeBtreeTreePreparedMemory(const NativeBtreeTreePreparedMemory&)=delete;
  NativeBtreeTreePreparedMemory& operator=(const NativeBtreeTreePreparedMemory&)=delete;
  NativeBtreeTreePreparedMemory(NativeBtreeTreePreparedMemory&&) noexcept=default;
  NativeBtreeTreePreparedMemory& operator=(NativeBtreeTreePreparedMemory&&) noexcept=default;
  explicit operator bool() const noexcept{return bool(arena_);}
 private:
  NativeStorageArena arena_;
  NativeBtreeTreeMemoryLimits limits_;
  std::size_t largest_=0;
  std::span<disk::NativeFilespaceDevice> sources_;
  std::span<btree_memory_detail::File> files_;
  std::span<btree_memory_detail::Lock> locks_;
  std::span<btree_memory_detail::Batch> batches_;
  std::span<btree_memory_detail::Pending> pending_;
  std::span<page::NativeBtreePageViewResult> pages_;
  std::span<std::size_t> leaves_,levels_,slots_,identities_;
  std::span<page::NativeBtreeCellView> cells_;
  std::span<page::NativeBtreeReferenceSlot> references_;
  std::span<disk::FilespaceRootReference> roots_;
  std::span<core::platform::byte> zero_bytes_,image_bytes_,key_bytes_;
  friend struct btree_memory_detail::Reader;
  friend class NativeBtreeTreeLeaseReader;
  friend NativeBtreeTreePreparedResult PrepareNativeBtreeTreeRead(const core::platform::Uuid&,
      std::size_t,NativeBtreeTreeMemoryLimits,NativeStorageMemory&,const NativeStorageMemoryBinding&) noexcept;
  friend NativeBtreeTreeMemoryResult ReadNativeBtreeTreeWithMemoryFromOpenDevices(
      const core::platform::Uuid&,std::span<const disk::NativeFilespaceDevice>,
      const disk::NativePageReference&,const page::NativeBtreeDependencies&,
      NativeBtreeTreeMemoryLimits,NativeStorageMemory&,const NativeStorageMemoryBinding&) noexcept;
};
struct NativeBtreeTreePreparedResult {
  NativeBtreeTreeMemoryError error=NativeBtreeTreeMemoryError::invalid_request;
  NativeStorageMemoryError memory_error=NativeStorageMemoryError::none;
  core::platform::Status allocation_status;
  core::platform::DiagnosticRecord allocation_diagnostic;
  NativeBtreeTreePreparedMemory workspace;
  bool ok() const noexcept{return error==NativeBtreeTreeMemoryError::none&&bool(workspace);}
};
// These bounds reserve backing only; they do not identify or authorize devices.
inline NativeBtreeTreePreparedResult PrepareNativeBtreeTreeRead(
    const core::platform::Uuid& maximum_profile,std::size_t maximum_devices,
    NativeBtreeTreeMemoryLimits limits,NativeStorageMemory& memory,
    const NativeStorageMemoryBinding& binding) noexcept {
  using namespace btree_memory_detail;
  NativeBtreeTreePreparedResult out;
  try {
    out.memory_error=memory.CheckBinding(binding);
    if(out.memory_error!=NativeStorageMemoryError::none){out.error=NativeBtreeTreeMemoryError::memory_binding_failure;return out;}
    const auto bytes=NativeBtreeTreeWorkspaceBytes(maximum_profile,maximum_devices,limits);
    if(!bytes)return out;
    const auto largest=disk::FindCanonicalFilespacePageProfile(maximum_profile)->page_size_bytes;
    auto payload=memory.CreateArena(binding,bytes,largest);
    out.memory_error=payload.error;out.allocation_status=payload.backing.status;
    out.allocation_diagnostic=std::move(payload.backing.diagnostic);
    if(!payload.ok()){out.error=NativeBtreeTreeMemoryError::memory_allocation_failure;return out;}
    bool allocated=true;
    const auto raw=[&]<class A>(std::size_t count)->std::span<A>{
      const auto block=payload.arena.Allocate(count*sizeof(A),alignof(A));
      if(!block.ok()){allocated=false;return {};}
      return {static_cast<A*>(block.pointer),count};};
    const auto array=[&]<class A>(std::size_t count){
      static_assert(std::is_trivially_destructible_v<A>);
      auto s=raw.template operator()<A>(count);std::uninitialized_value_construct_n(s.data(),s.size());return s;};
    auto sources=array.template operator()<disk::NativeFilespaceDevice>(maximum_devices);
    auto files=array.template operator()<File>(maximum_devices);
    auto locks=raw.template operator()<Lock>(maximum_devices);auto batches=raw.template operator()<Batch>(maximum_devices);
    auto pending=array.template operator()<Pending>(limits.maximum_pages);
    auto pages=array.template operator()<page::NativeBtreePageViewResult>(limits.maximum_pages);
    auto leaves=array.template operator()<std::size_t>(limits.maximum_pages);
    auto levels=array.template operator()<std::size_t>(std::min(limits.maximum_pages,std::size_t{65536}));
    auto slots=array.template operator()<std::size_t>(2*limits.maximum_pages+1);
    auto identities=array.template operator()<std::size_t>(2*limits.maximum_pages+1);
    auto cells=array.template operator()<page::NativeBtreeCellView>(limits.maximum_retained_image_bytes/page::kNativeBtreeMinimumCellBytes);
    auto references=array.template operator()<page::NativeBtreeReferenceSlot>(page::NativeBtreePageViewBackingRequirements(largest).reference_slots);
    auto roots=array.template operator()<disk::FilespaceRootReference>(32);
    // OLD: Allocate(largest,largest).  NEW: the page-zero image is the whole region (2 pages at 4096).
    const auto zero_bytes=payload.arena.Allocate(NativeBtreeZeroScratchBytes(largest,limits),largest);  // step 1: per-member scratch when given
    const auto image_bytes=payload.arena.Allocate(limits.maximum_retained_image_bytes,largest);
    const auto key_bytes=payload.arena.Allocate(limits.maximum_retained_image_bytes,1);
    if(!allocated||!zero_bytes.ok()||!image_bytes.ok()||!key_bytes.ok()){out.error=NativeBtreeTreeMemoryError::resource_exhausted;return out;}

    auto& w=out.workspace;w.arena_=std::move(payload.arena);w.limits_=limits;w.largest_=largest;
    w.sources_=sources;w.files_=files;w.locks_=locks;w.batches_=batches;w.pending_=pending;w.pages_=pages;
    w.leaves_=leaves;w.levels_=levels;w.slots_=slots;w.identities_=identities;
    w.cells_=cells;w.references_=references;w.roots_=roots;
    w.zero_bytes_={static_cast<byte*>(zero_bytes.pointer),zero_bytes.bytes};
    w.image_bytes_={static_cast<byte*>(image_bytes.pointer),image_bytes.bytes};
    w.key_bytes_={static_cast<byte*>(key_bytes.pointer),key_bytes.bytes};
    out.error=NativeBtreeTreeMemoryError::none;
  }catch(const std::bad_alloc&){out.error=NativeBtreeTreeMemoryError::resource_exhausted;}
   catch(const std::length_error&){out.error=NativeBtreeTreeMemoryError::resource_exhausted;}
   catch(const std::system_error&){out.error=NativeBtreeTreeMemoryError::lock_failure;}
  return out;
}
namespace btree_memory_detail {
struct Reader {
 static NativeBtreeTreeReadResult Run(const Uuid& database,std::span<const disk::NativeFilespaceDevice> supplied,
     std::span<Batch> batches,const disk::NativePageReference& root,
     page::NativeBtreeDependencies dependencies,NativeBtreeTreePreparedMemory& w,
     std::size_t image_limit=std::numeric_limits<std::size_t>::max(),
     const Uuid* selected_index=nullptr) noexcept {
  using E=NativeBtreeTreeMemoryError;using T=page::NativeBtreeError;
  NativeBtreeTreeReadResult out;
  const auto fail=[&](T e){out.error=e==T::resource_exhausted?E::resource_exhausted:E::tree_failure;out.tree_error=e;};
  try {
    if(!w||w.arena_.binding().database_uuid!=database||supplied.empty()||supplied.size()!=batches.size())return out;
    if(!core::uuid::IsEngineIdentityUuid(database)||!core::uuid::IsEngineIdentityUuid(root.filespace_uuid)||
       !root.page_number||!root.page_generation||!disk::FindCanonicalFilespacePageProfile(root.page_size_profile_uuid))return out;
    if(selected_index?!core::uuid::IsEngineIdentityUuid(*selected_index):!page::NativeBtreeDependenciesValid(dependencies)){
      fail(T::invalid_dependencies);return out;}
    if(supplied.size()>w.files_.size()){fail(T::resource_exhausted);return out;}
    auto files=w.files_.first(supplied.size());
    for(std::size_t i=0;i<files.size();++i){
      const auto& f=supplied[i];const auto* p=disk::FindCanonicalFilespacePageProfile(f.page_size_profile_uuid);
      if(!f.device||!p||!core::uuid::IsEngineIdentityUuid(f.filespace_uuid)||
          (i&&!(supplied[i-1].filespace_uuid<f.filespace_uuid))){fail(T::invalid_filespace);return out;}
      // OLD: if(p->page_size_bytes>w.largest_) refuse (any larger member refused the whole read). NEW: refused where a PAGE of it is read (below) or where its
      // page-zero region does not fit the scratch.
      for(std::size_t j=0;j<i;++j)if(supplied[j].device==f.device){fail(T::invalid_filespace);return out;}
      files[i]={f};
    }
    auto limits=w.limits_;limits.maximum_retained_image_bytes=std::min(limits.maximum_retained_image_bytes,image_limit);
    auto pending=w.pending_;auto pages=w.pages_;auto leaves=w.leaves_;
    auto levels=w.levels_;auto slots=w.slots_;auto identities=w.identities_;auto cells=w.cells_;
    auto references=w.references_;auto roots=w.roots_;auto zero_bytes=w.zero_bytes_;auto image_bytes=w.image_bytes_;auto key_bytes=w.key_bytes_;
    std::fill(slots.begin(),slots.end(),missing);std::fill(identities.begin(),identities.end(),missing);
    std::fill(levels.begin(),levels.end(),missing);
    const auto read=[&](std::size_t i,u64 offset,void* data,std::size_t size){
      auto io=batches[i].ReadAtBounded(offset,data,size);out.physical_bytes_read+=io.bytes_transferred;
      out.io=io;out.io_filespace_uuid=files[i].source.filespace_uuid;
      out.io_status=disk::BoundedIoStatus(io);
      const bool complete=io.ok()&&io.bytes_transferred==size;
      // Populate the declared diagnostic field, not only the status and the raw
      // receipt. A consumer reading io_diagnostic cannot be expected to
      // re-render the cause from io. See `STORAGE-REFUSAL-RECEIPT-RETAINED`.
      if(!complete&&files[i].source.device)
        out.io_diagnostic=disk::RenderBoundedIoResult(io,files[i].source.device->path()).diagnostic;
      return complete;};
    for(std::size_t i=0;i<files.size();++i){auto& f=files[i];
      const disk::FilespaceBootstrapBinding expected{database,f.source.filespace_uuid,f.source.page_size_profile_uuid};
      disk::SerializedFilespaceBootstrap prefix{};
      if(!read(i,0,prefix.data(),prefix.size())){fail(T::io_failure);return out;}
      const auto bootstrap=disk::DecodeFilespaceBootstrap(prefix.data(),prefix.size(),&expected);
      if(!bootstrap.ok()){out.bootstrap_error=bootstrap.error;fail(T::invalid_filespace);return out;}
      f.size=bootstrap.preamble->page_size_bytes;
      const auto zero_region=disk::FilespacePageZeroRegionBytes(f.size);  // OLD: f.size
      if(zero_region>zero_bytes.size()){fail(T::resource_exhausted);return out;}  // NEW: its own code, not an io failure
      if(!read(i,0,zero_bytes.data(),zero_region)){fail(T::io_failure);return out;}
      const std::span<const byte> image{static_cast<const byte*>(zero_bytes.data()),zero_region};
      if(!std::equal(prefix.begin(),prefix.end(),image.begin())){
        out.page_zero_error=disk::FilespacePageZeroError::probe_changed;fail(T::invalid_filespace);return out;}
      const auto zero=disk::DecodeFilespacePageZeroInto(image,roots,&expected);
      if(!zero.ok()){out.page_zero_error=zero.error;
        fail(zero.error==disk::FilespacePageZeroError::hash_provider_failure?T::hash_failure:T::invalid_filespace);return out;}
      f.total_pages=zero.record->total_pages;f.role=zero.record->bootstrap.filespace_role;f.flags=zero.record->bootstrap.flags;
      auto size=batches[i].SizeBounded();out.io=size;out.io_status=disk::BoundedIoStatus(size);
      if(!size.ok()){fail(T::io_failure);return out;}
      if(f.total_pages>std::numeric_limits<u64>::max()/f.size||size.size_bytes<f.total_pages*f.size){out.page_zero_error  /*OLD: != (R2)*/=disk::FilespacePageZeroError::invalid_capacity;fail(T::invalid_filespace);return out;}
    }
    const auto filespace=[&](const disk::NativePageReference& ref){
      const auto f=std::lower_bound(files.begin(),files.end(),ref.filespace_uuid,[](const auto& a,const auto& id){return a.source.filespace_uuid<id;});
      return f==files.end()||f->source.filespace_uuid!=ref.filespace_uuid||f->source.page_size_profile_uuid!=ref.page_size_profile_uuid||ref.page_number>=f->total_pages?
        files.size():static_cast<std::size_t>(f-files.begin());};
    std::size_t pending_count=1,count=0,leaf_count=0,image_used=0,cells_used=0;pending[0]={root};
    std::bitset<65536> unlisted_level;  // whether the last page read at each level was unlisted
    while(pending_count){const auto next=pending[--pending_count];const auto fs=filespace(next.ref);
      if(fs==files.size()){fail(T::invalid_filespace);return out;}const auto& f=files[fs];
      // Bootstrap validation admits the registered role. Index placement is
      // architect-selectable across roles, not restricted to data/index files.
      if(f.flags&disk::FilespaceBootstrapFlag::payload_encrypted){fail(T::encrypted_requires_crypto_authority);return out;}
      if(f.flags&disk::FilespaceBootstrapFlag::cluster_authority_required){fail(T::cluster_requires_authority);return out;}
      auto slot=Hash(next.ref.filespace_uuid,next.ref.page_number)%slots.size();
      while(slots[slot]!=missing){const auto& h=pages[slots[slot]].page->header;
        if(h.filespace_uuid==next.ref.filespace_uuid&&h.page_number==next.ref.page_number){
          fail(next.unlisted?T::tree_fence_mismatch:T::tree_reference_mismatch);return out;}
        if(++slot==slots.size())slot=0;}
      if(count==pages.size()||f.size>w.largest_||f.size>limits.maximum_retained_image_bytes-image_used){fail(T::resource_exhausted);return out;}  // NEW: f.size>w.largest_ (the member's pages exceed the workspace profile)
      auto* image=static_cast<byte*>(image_bytes.data())+image_used;
      if(!read(fs,next.ref.page_number*f.size,image,f.size)){fail(T::io_failure);return out;}
      const core::platform::u32 type=next.parent==missing?0x200:next.level?0x201:0x202;
      const disk::NativeCommonPageHeaderBinding expected{{database,next.ref.filespace_uuid,next.ref.page_size_profile_uuid},next.ref.page_number,next.ref.page_generation,type,{}};
      const auto common=disk::DecodeNativeCommonPageHeader(image,128,&expected);
      if(!common.ok()){fail(common.error==disk::NativeCommonPageHeaderError::binding_mismatch?T::binding_mismatch:T::invalid_header);return out;}
      if(common.header->flags&1u){fail(T::encrypted_requires_crypto_authority);return out;}
      if(common.header->flags&2u){fail(T::cluster_requires_authority);return out;}
      if(common.header->flags&12u){fail(T::header_policy_requires_authority);return out;}
      const auto required=page::NativeBtreePageViewBackingRequirements(f.size);
      if(required.cells>cells.size()-cells_used||required.key_bytes>key_bytes.size()-image_used){fail(T::resource_exhausted);return out;}
      // Keys rebuilt into this page's share of the key bytes (as large as its image).
      auto decoded=page::DecodeNativeBtreePageInto({image,f.size},{cells.subspan(cells_used,required.cells),references,
          key_bytes.subspan(image_used,required.key_bytes)});
      if(!decoded.ok()){fail(decoded.error);return out;}
      const auto& p=*decoded.page;
      // Only the selected-catalog reader may request root discovery. The actual
      // selected root fixes the index identity; every descendant must retain
      // the complete exact dependency tuple read from that root.
      if(selected_index&&next.parent==missing){
        if(p.dependencies.index_uuid!=*selected_index){fail(T::binding_mismatch);return out;}
        dependencies=p.dependencies;
      }
      if(p.dependencies!=dependencies){fail(T::binding_mismatch);return out;}
      const auto in_range=[&](const auto& r){return !r||r->filespace_uuid!=next.ref.filespace_uuid||r->page_number<f.total_pages;};
      if(!in_range(p.parent)||!in_range(p.left)||!in_range(p.right)||!in_range(p.first_child)){
        fail(T::invalid_reference);return out;}
      for(const auto& c:p.cells)if(!in_range(c.child)||!in_range(c.base_page)){fail(T::invalid_reference);return out;}
      auto identity=Hash(p.header.page_uuid)%identities.size();
      while(identities[identity]!=missing){if(pages[identities[identity]].page->header.page_uuid==p.header.page_uuid){fail(T::tree_reference_mismatch);return out;}
        if(++identity==identities.size())identity=0;}
      if(p.tree_level>=levels.size()){fail(T::resource_exhausted);return out;}
      const auto previous=levels[p.tree_level];
      // SB_CATALOG_SPLIT_LAG (owner Q45 = 1): a page whose split has not
      // reached its parent is validated against its own high fence; its right
      // sibling, which no parent lists yet, is visited next at this level.
      const bool lags=next.parent!=missing&&page::detail::NativeBtreeSplitLags(p,*pages[next.parent].page,next.high);
      const auto topology=page::detail::ValidateNativeBtreeTraversalStep(p,next.parent==missing?nullptr:&*pages[next.parent].page,
        next.level,next.low,lags?p.high_fence:next.high,previous==missing?nullptr:&*pages[previous].page,
        previous!=missing&&unlisted_level.test(p.tree_level));
      // SB_CATALOG_SPLIT_LAG: an unlisted sibling that fails is the short fence.
      if(topology!=T::none){fail(next.unlisted?T::tree_fence_mismatch:topology);return out;}
      for(const auto& cell:p.cells)if(cell.base_page&&filespace(*cell.base_page)==files.size()){fail(T::invalid_filespace);return out;}
      slots[slot]=identities[identity]=levels[p.tree_level]=count;
      pages[count]=decoded;image_used+=f.size;cells_used+=required.cells;
      unlisted_level.set(p.tree_level,next.unlisted);
      const auto index=count++;
      if(lags){
        if(pending_count==pending.size()){fail(T::resource_exhausted);return out;}
        Pending sibling{*p.right,next.parent,next.level,p.high_fence,next.high};sibling.unlisted=true;
        pending[pending_count++]=sibling;
      }
      if(!p.tree_level){leaves[leaf_count++]=index;continue;}
      if(p.cells.size()+1>pending.size()-pending_count){fail(T::resource_exhausted);return out;}
      const auto child_level=static_cast<core::platform::u16>(p.tree_level-1);
      for(std::size_t i=p.cells.size();i>0;--i){const auto& c=p.cells[i-1];
        pending[pending_count++]={*c.child,index,child_level,c.key,i==p.cells.size()?p.high_fence:std::optional{p.cells[i].key}};}
      pending[pending_count++]={*p.first_child,index,child_level,p.low_fence,p.cells.front().key};
    }
    for(const auto index:levels)if(index!=missing&&pages[index].page->right){fail(T::tree_sibling_mismatch);return out;}
    out.pages=pages.first(count);out.leaves=leaves.first(leaf_count);out.retained_image_bytes=image_used;

    out.error=E::none;return out;
  }catch(const std::bad_alloc&){out.error=E::resource_exhausted;}
   catch(const std::length_error&){out.error=E::resource_exhausted;}
   catch(const std::system_error&){out.error=E::lock_failure;}
  return out;
 }
};
} // namespace btree_memory_detail
} // namespace scratchbird::storage::database
