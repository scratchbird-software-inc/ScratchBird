// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_catalog_visibility_lease_reader.hpp"
#include "native_decoded_storage_ranges.hpp"
#include "native_read_source_identity.hpp"

namespace scratchbird::storage::database {
// SEARCH_KEY: SB_NATIVE_CATALOG_CAPTURE_BOUND (owner Q219 = yes, 2026-11-15).
// Which bound a cohort read's resource_exhausted filled: one of the capture's
// own limits (NativeCatalogCaptureLimits), or the read's own (its relation
// slots, its verification image budget, a tree workspace it was not given).
// NativeCatalogCohortInspection::capture_bound carries it, with failing_role
// and failing_selector naming the relation when the bound filled while one
// was read (0 otherwise). (Was: resource_exhausted alone; rows and text bytes
// were not told apart.)
enum class NativeCatalogCaptureBound : u8 {
  none,
  rows,                   // maximum_rows: the captured row slots
  text_bytes,             // maximum_text_bytes: row payloads, name text, name-tree cell keys and payloads
  name_tree_cells,        // maximum_name_tree_cells
  physical_pages,         // maximum_physical_pages
  physical_page_conflict, // a page captured twice with different identities (not a size bound)
  initial_control_pages,  // maximum_initial_control_pages
  filespaces,             // maximum_filespaces
  transactions,           // maximum_transactions: the inventory is larger
  relations,              // the capture's fixed relation slots
  relation_slots,         // the inspection's fixed relation slots
  image_bytes,            // the read's maximum verification image bytes
  tree_workspace          // a name or comment tree on page zero, no tree workspace prepared
};
inline const char* NativeCatalogCaptureBoundName(NativeCatalogCaptureBound bound) noexcept {
  using B=NativeCatalogCaptureBound;
  switch(bound){
    case B::none:return "none";
    case B::rows:return "rows";
    case B::text_bytes:return "text_bytes";
    case B::name_tree_cells:return "name_tree_cells";
    case B::physical_pages:return "physical_pages";
    case B::physical_page_conflict:return "physical_page_conflict";
    case B::initial_control_pages:return "initial_control_pages";
    case B::filespaces:return "filespaces";
    case B::transactions:return "transactions";
    case B::relations:return "relations";
    case B::relation_slots:return "relation_slots";
    case B::image_bytes:return "image_bytes";
    case B::tree_workspace:return "tree_workspace";
  }
  return "unknown";
}
struct NativeCatalogCaptureLimits {
  usize maximum_rows=0,maximum_text_bytes=0,maximum_filespaces=0;
  // Zero requests catalog/directory data only. A nonzero bound retains the
  // complete selected inventory; a partial transaction prefix is never exposed.
  usize maximum_transactions=0;
  // Optional complete physical catalog graph, including roots, navigation
  // and base leaves. Zero requests row/inventory capture only.
  usize maximum_physical_pages=0;
  // Optional complete initial checkpoint/map/inventory/directory identities.
  // Only an actual generation-one source can supply this creation graph.
  usize maximum_initial_control_pages=0;
  // SB_NATIVE_NAME_TREES: optional copy of every name tree cell (both trees),
  // for the engine to compare with the captured name rows. Zero captures the
  // trees' tuples and counts only.
  usize maximum_name_tree_cells=0;
};
// SB_NATIVE_NAME_TREES: one name tree as read from page zero: its root kind
// (22 authoritative, 23 UUID-to-name), the dependency tuple its pages carry,
// its root and what it held.
struct NativeCapturedNameTree {
  u16 root_kind=0;
  page::NativeBtreeDependencies dependencies;
  disk::NativePageReference root;
  usize cells=0,pages=0;
};
// One name tree leaf cell, its key and payload copied into admitted backing.
struct NativeCapturedNameTreeCell {
  u16 tree=0;  // 0 authoritative, 1 UUID-to-name
  std::span<const byte> key,payload;
  Uuid row_uuid,version_uuid;
  u64 creator_local_transaction_id=0,superseding_local_transaction_id=0;
};
struct NativeCapturedTransactionInventory {
  u64 generation=0;
  page::NativeTransactionInventoryConstView inventory;
};
struct NativeCapturedCatalogRow {
  u16 selector=0,role=0;
  NativeCatalogVisibleRow row;
};
// SB_CLARIFY_NATIVE_CATALOG_INDEX_PROFILE_ROWS: each captured relation's
// actual identity and, when indexed, the dependency tuple its index pages
// carry. Storage records them; the engine compares them with the catalog's
// profile and dependency-map rows.
struct NativeCapturedCatalogRelation {
  u16 selector=0,role=0;
  Uuid relation_uuid;
  std::optional<page::NativeBtreeDependencies> index_dependencies;
};
struct NativeCapturedCatalogPage {
  disk::NativeCommonPageHeader header;
  Uuid owner_uuid;
};
inline usize NativeCatalogCaptureWorkspaceBytes(NativeCatalogCaptureLimits limits) noexcept {
  // NativeStorageArena normalizes every allocation to max_align_t, including
  // the text block that follows the fixed row array.
  constexpr auto pad=7*(alignof(std::max_align_t)-1);
  if(!limits.maximum_rows||!limits.maximum_text_bytes||!limits.maximum_filespaces||limits.maximum_text_bytes>SIZE_MAX-pad||
      limits.maximum_rows>(SIZE_MAX-pad-limits.maximum_text_bytes)/sizeof(NativeCapturedCatalogRow))return 0;
  const auto rows=limits.maximum_rows*sizeof(NativeCapturedCatalogRow)+pad+limits.maximum_text_bytes;
  if(limits.maximum_filespaces>(SIZE_MAX-rows)/sizeof(page::NativeFilespaceDirectoryRecord))return 0;
  const auto filespaces=rows+limits.maximum_filespaces*sizeof(page::NativeFilespaceDirectoryRecord);
  if(limits.maximum_transactions>(SIZE_MAX-filespaces)/sizeof(transaction::mga::TransactionInventoryEntry))return 0;
  const auto inventory=filespaces+limits.maximum_transactions*sizeof(transaction::mga::TransactionInventoryEntry);
  if(limits.maximum_physical_pages>(SIZE_MAX-inventory)/sizeof(NativeCapturedCatalogPage))return 0;
  const auto physical=inventory+limits.maximum_physical_pages*sizeof(NativeCapturedCatalogPage);
  if(limits.maximum_initial_control_pages>(SIZE_MAX-physical)/sizeof(NativeCapturedCatalogPage))return 0;
  const auto controls=physical+limits.maximum_initial_control_pages*sizeof(NativeCapturedCatalogPage);
  if(limits.maximum_name_tree_cells>(SIZE_MAX-controls)/sizeof(NativeCapturedNameTreeCell))return 0;
  return controls+limits.maximum_name_tree_cells*sizeof(NativeCapturedNameTreeCell);
}
class NativeCatalogCohortLeaseReader;
struct NativeCatalogCapturePreparedResult;
// Immutable selected rows for the engine's subsequent semantic verification.
// Every variable view is copied into admitted backing while the source is
// fenced. No source-page view survives reuse of the relation reader. This
// capture issues neither a verification receipt nor reference/permission proof.
class NativeCatalogCapture {
 public:
  NativeCatalogCapture() noexcept=default;
  NativeCatalogCapture(const NativeCatalogCapture&)=delete;
  NativeCatalogCapture& operator=(const NativeCatalogCapture&)=delete;
  NativeCatalogCapture(NativeCatalogCapture&& other) noexcept {Swap(other);}
  NativeCatalogCapture& operator=(NativeCatalogCapture&& other) noexcept {
    if(this!=&other){NativeCatalogCapture incoming(std::move(other));Swap(incoming);}return *this;
  }
  bool ok() const noexcept{return source_.has_value();}
  explicit operator bool() const noexcept{return bool(arena_);}
  std::span<const NativeCapturedCatalogRow> rows() const noexcept {
    return ok()?rows_.first(count_):std::span<const NativeCapturedCatalogRow>{};
  }
  const std::optional<NativeReadSourceIdentity>& source() const noexcept{return source_;}
  std::span<const page::NativeFilespaceDirectoryRecord> filespaces() const noexcept {
    return ok()?filespaces_.first(filespace_count_):std::span<const page::NativeFilespaceDirectoryRecord>{};
  }
  // SB_FILESPACE_OPEN_PLAN_GENERATIONS (filespace catalog step 1): the generation of the directory chain the capture read (the first page's directory
  // generation), kept with the source so the open can compare it with the one its pre-adoption plan was built from. 0 when nothing was captured.
  u64 directory_generation() const noexcept{return ok()?directory_generation_:0;}
  usize text_bytes() const noexcept{return ok()?used_:0;}
  bool has_physical_pages() const noexcept{return ok()&&!physical_pages_.empty();}
  std::span<const NativeCapturedCatalogPage> physical_pages() const noexcept {
    return ok()?physical_pages_.first(physical_page_count_):std::span<const NativeCapturedCatalogPage>{};
  }
  bool has_initial_controls() const noexcept{return ok()&&initial_controls_complete_;}
  std::span<const NativeCapturedCatalogPage> initial_control_pages() const noexcept {
    return has_initial_controls()?initial_control_pages_.first(initial_control_page_count_):std::span<const NativeCapturedCatalogPage>{};
  }
  std::optional<NativeCapturedTransactionInventory> inventory() const noexcept {
    return ok()?inventory_:std::nullopt;
  }
  std::span<const NativeCapturedCatalogRelation> relations() const noexcept {
    return ok()?std::span<const NativeCapturedCatalogRelation>{relations_}.first(relation_count_):std::span<const NativeCapturedCatalogRelation>{};
  }
  // SB_NATIVE_NAME_TREES: the two name trees when page zero had them (both or
  // neither), and their cells when the limits asked for them.
  const std::array<std::optional<NativeCapturedNameTree>,2>& name_trees() const noexcept {return name_trees_;}
  bool has_name_tree_cells() const noexcept{return ok()&&!name_tree_cells_.empty();}
  std::span<const NativeCapturedNameTreeCell> name_tree_cells() const noexcept {
    return ok()?name_tree_cells_.first(name_tree_cell_count_):std::span<const NativeCapturedNameTreeCell>{};
  }
  // SB_NATIVE_COMMENT_TREE: the comments relation's (target, language) tree
  // when page zero had it (root kind 24). The reader bound every cell to its
  // comment row version and its key to that row's target and language.
  const std::optional<NativeCapturedNameTree>& comment_tree() const noexcept {return comment_tree_;}
  // Consumers may supply scratch storage, but it must not overwrite either
  // the fixed rows or their retained variable fields (including unused backing).
  bool DisjointWorkspace(std::span<const std::byte> workspace) const noexcept {
    return disk::detail::DisjointNativeDecodeRegions(workspace,rows_,text_,filespaces_,transactions_,physical_pages_,initial_control_pages_,
        name_tree_cells_,std::span<const NativeCatalogCapture>{this,1});
  }
 private:
  void Swap(NativeCatalogCapture& other) noexcept {
    using std::swap;swap(arena_,other.arena_);swap(rows_,other.rows_);swap(text_,other.text_);
    swap(count_,other.count_);swap(used_,other.used_);swap(source_,other.source_);
    swap(filespaces_,other.filespaces_);swap(filespace_count_,other.filespace_count_);
    swap(transactions_,other.transactions_);swap(inventory_,other.inventory_);
    swap(physical_pages_,other.physical_pages_);swap(physical_page_count_,other.physical_page_count_);
    swap(initial_control_pages_,other.initial_control_pages_);swap(initial_control_page_count_,other.initial_control_page_count_);
    swap(initial_controls_complete_,other.initial_controls_complete_);swap(directory_generation_,other.directory_generation_);
    swap(relations_,other.relations_);swap(relation_count_,other.relation_count_);
    swap(name_trees_,other.name_trees_);swap(name_tree_cells_,other.name_tree_cells_);swap(name_tree_cell_count_,other.name_tree_cell_count_);
    swap(comment_tree_,other.comment_tree_);
  }
  void Begin() noexcept {source_.reset();inventory_.reset();count_=used_=filespace_count_=physical_page_count_=0;
    initial_control_page_count_=0;initial_controls_complete_=false;relation_count_=0;directory_generation_=0;
    name_trees_={};name_tree_cell_count_=0;comment_tree_.reset();}
  // SB_NATIVE_CATALOG_CAPTURE_BOUND (Q219): each append says which bound it
  // filled, none on success. (Was: bool.)
  using Bound=NativeCatalogCaptureBound;
  Bound AppendNameTreeCell(u16 tree,const page::NativeBtreeCellView& cell) noexcept {
    if(name_tree_cells_.empty())return Bound::none;
    if(name_tree_cell_count_==name_tree_cells_.size())return Bound::name_tree_cells;
    NativeCapturedNameTreeCell value{tree,cell.key.encoded_key,cell.payload,cell.key.row_uuid,cell.key.version_uuid,
        cell.creator_local_transaction_id,cell.superseding_local_transaction_id};
    if(!Copy(value.key)||!Copy(value.payload))return Bound::text_bytes;
    name_tree_cells_[name_tree_cell_count_++]=value;return Bound::none;
  }
  Bound AppendRelation(const NativeCapturedCatalogRelation& relation) noexcept {
    if(relation_count_==relations_.size())return Bound::relations;
    relations_[relation_count_++]=relation;return Bound::none;
  }
  Bound AppendPhysical(const disk::NativeCommonPageHeader& h,const Uuid& owner) noexcept {
    if(physical_pages_.empty())return Bound::none;
    return AppendPhysicalTo(physical_pages_,physical_page_count_,h,owner,Bound::physical_pages);
  }
  // SB_OPEN_COHORT_STREAM: append without the search for a prior entry of the same page (that search is O(pages) per append and
  // O(pages^2) over a relation). The caller appends each page once (the cohort reader keeps a hashed page registry); the
  // repeats a corrupt file can still produce are removed or refused once, after the final sort (DedupePhysicalSorted).
  Bound AppendPhysicalUnchecked(const disk::NativeCommonPageHeader& h,const Uuid& owner) noexcept {
    if(physical_pages_.empty())return Bound::none;
    if(physical_page_count_==physical_pages_.size())return Bound::physical_pages;
    physical_pages_[physical_page_count_++]={h,owner};return Bound::none;
  }
  // After the pages are sorted by (filespace, page number): the same page twice with the same identity is kept once; with
  // different identities it is physical_page_conflict (the result AppendPhysicalTo gave one append at a time).
  Bound DedupePhysicalSorted() noexcept {
    usize out=0;
    for(usize i=0;i<physical_page_count_;++i){
      if(out){const auto& p=physical_pages_[out-1];const auto& h=physical_pages_[i].header;
        if(p.header.filespace_uuid==h.filespace_uuid&&p.header.page_number==h.page_number){
          const auto& q=physical_pages_[i];
          if(p.owner_uuid==q.owner_uuid&&p.header.database_uuid==h.database_uuid&&p.header.page_size_profile_uuid==h.page_size_profile_uuid&&
              p.header.page_size_bytes==h.page_size_bytes&&p.header.page_type==h.page_type&&p.header.page_uuid==h.page_uuid&&
              p.header.page_generation==h.page_generation&&p.header.flags==h.flags)continue;
          return Bound::physical_page_conflict;
        }}
      physical_pages_[out++]=physical_pages_[i];
    }
    physical_page_count_=out;return Bound::none;
  }
  // `full`: the bound a full `pages` is (physical or initial control pages).
  static Bound AppendPhysicalTo(std::span<NativeCapturedCatalogPage> pages,usize& count,
      const disk::NativeCommonPageHeader& h,const Uuid& owner,Bound full) noexcept {
    for(const auto& prior:pages.first(count)){
      const auto& p=prior.header;
      if(p.filespace_uuid!=h.filespace_uuid||p.page_number!=h.page_number)continue;
      return prior.owner_uuid==owner&&p.database_uuid==h.database_uuid&&p.page_size_profile_uuid==h.page_size_profile_uuid&&
          p.page_size_bytes==h.page_size_bytes&&p.page_type==h.page_type&&p.page_uuid==h.page_uuid&&
          p.page_generation==h.page_generation&&p.flags==h.flags?Bound::none:Bound::physical_page_conflict;
    }
    if(count==pages.size())return full;
    pages[count++]={h,owner};return Bound::none;
  }
  bool Copy(std::string_view& value) noexcept {
    if(value.size()>text_.size()-used_)return false;
    if(value.empty()){value={};return true;}
    auto* target=text_.data()+used_;std::memcpy(target,value.data(),value.size());
    used_+=value.size();value={reinterpret_cast<const char*>(target),value.size()};return true;
  }
  bool Copy(std::span<const byte>& value) noexcept {
    if(value.size()>text_.size()-used_)return false;
    if(value.empty()){value={};return true;}
    auto target=text_.subspan(used_,value.size());std::memcpy(target.data(),value.data(),value.size());
    used_+=value.size();value=target;return true;
  }
  Bound Append(u16 selector,u16 role,const NativeCatalogVisibleRow& source) noexcept {
    if(count_==rows_.size())return Bound::rows;
    NativeCapturedCatalogRow value{selector,role,source};auto& metadata=value.row.metadata;
    if(!Copy(metadata.record.payload))return Bound::text_bytes;
    if(value.row.name_payload){
      if(std::holds_alternative<core::catalog::CatalogNameEntryView>(*value.row.name_payload)){
        // (A vector holds no borrowed bytes: SB_CATALOG_NO_TEXT_IDENTIFIERS.)
        auto& entry=std::get<core::catalog::CatalogNameEntryView>(*value.row.name_payload);
        // SB_NATIVE_NAME_ROW_V4: the raw text is the entry's only borrowed
        // bytes. (Was: also display, both keys and the full path.)
        if(!Copy(entry.raw_name_text))return Bound::text_bytes;
      }
    }
    rows_[count_++]=value;return Bound::none;
  }
  NativeStorageArena arena_;
  std::span<NativeCapturedCatalogRow> rows_;
  std::span<byte> text_;
  std::span<page::NativeFilespaceDirectoryRecord> filespaces_;
  std::span<transaction::mga::TransactionInventoryEntry> transactions_;
  std::span<NativeCapturedCatalogPage> physical_pages_;
  std::span<NativeCapturedCatalogPage> initial_control_pages_;
  usize initial_control_page_count_=0;
  bool initial_controls_complete_=false;
  u64 directory_generation_=0;
  std::optional<NativeCapturedTransactionInventory> inventory_;
  usize filespace_count_=0,physical_page_count_=0;
  usize count_=0,used_=0;
  std::optional<NativeReadSourceIdentity> source_;
  std::array<NativeCapturedCatalogRelation,2*page::kNativeCatalogRelationRoles> relations_{};
  usize relation_count_=0;
  std::array<std::optional<NativeCapturedNameTree>,2> name_trees_{};
  std::span<NativeCapturedNameTreeCell> name_tree_cells_;
  usize name_tree_cell_count_=0;
  std::optional<NativeCapturedNameTree> comment_tree_;
  friend class NativeCatalogCohortLeaseReader;
  friend NativeCatalogCapturePreparedResult PrepareNativeCatalogCapture(
      NativeCatalogCaptureLimits,NativeStorageMemory&,const NativeStorageMemoryBinding&) noexcept;
};
struct NativeCatalogCapturePreparedResult {
  NativeStorageMemoryError error=NativeStorageMemoryError::invalid_binding;
  core::platform::Status allocation_status;
  core::platform::DiagnosticRecord allocation_diagnostic;
  NativeCatalogCapture capture;
  bool ok() const noexcept{return error==NativeStorageMemoryError::none&&bool(capture);}
};
inline NativeCatalogCapturePreparedResult PrepareNativeCatalogCapture(NativeCatalogCaptureLimits limits,
    NativeStorageMemory& memory,const NativeStorageMemoryBinding& binding) noexcept {
  NativeCatalogCapturePreparedResult out;const auto bytes=NativeCatalogCaptureWorkspaceBytes(limits);
  if(!bytes)return out;
  auto allocation=memory.CreateArena(binding,bytes,alignof(NativeCapturedCatalogRow));
  out.error=allocation.error;out.allocation_status=allocation.backing.status;
  out.allocation_diagnostic=std::move(allocation.backing.diagnostic);
  if(!allocation.ok())return out;
  const auto rows=allocation.arena.Allocate(limits.maximum_rows*sizeof(NativeCapturedCatalogRow),alignof(NativeCapturedCatalogRow));
  const auto text=allocation.arena.Allocate(limits.maximum_text_bytes,1);
  const auto filespaces=allocation.arena.Allocate(limits.maximum_filespaces*sizeof(page::NativeFilespaceDirectoryRecord),
      alignof(page::NativeFilespaceDirectoryRecord));
  if(!rows.ok()||!text.ok()||!filespaces.ok()){out.error=NativeStorageMemoryError::resource_exhausted;return out;}
  static_assert(std::is_trivially_destructible_v<NativeCapturedCatalogRow>);
  auto* data=static_cast<NativeCapturedCatalogRow*>(rows.pointer);
  std::uninitialized_value_construct_n(data,limits.maximum_rows);
  static_assert(std::is_trivially_destructible_v<page::NativeFilespaceDirectoryRecord>);
  auto* members=static_cast<page::NativeFilespaceDirectoryRecord*>(filespaces.pointer);
  std::uninitialized_value_construct_n(members,limits.maximum_filespaces);
  out.capture.arena_=std::move(allocation.arena);out.capture.rows_={data,limits.maximum_rows};
  out.capture.filespaces_={members,limits.maximum_filespaces};
  if(limits.maximum_transactions){
    using Entry=transaction::mga::TransactionInventoryEntry;
    static_assert(std::is_trivially_destructible_v<Entry>);
    const auto entries=out.capture.arena_.Allocate(limits.maximum_transactions*sizeof(Entry),alignof(Entry));
    if(!entries.ok()){out.capture={};out.error=NativeStorageMemoryError::resource_exhausted;return out;}
    auto* transactions=static_cast<Entry*>(entries.pointer);
    std::uninitialized_value_construct_n(transactions,limits.maximum_transactions);
    out.capture.transactions_={transactions,limits.maximum_transactions};
  }
  if(limits.maximum_physical_pages){
    const auto pages=out.capture.arena_.Allocate(limits.maximum_physical_pages*sizeof(NativeCapturedCatalogPage),alignof(NativeCapturedCatalogPage));
    if(!pages.ok()){out.capture={};out.error=NativeStorageMemoryError::resource_exhausted;return out;}
    auto* values=static_cast<NativeCapturedCatalogPage*>(pages.pointer);
    std::uninitialized_value_construct_n(values,limits.maximum_physical_pages);
    out.capture.physical_pages_={values,limits.maximum_physical_pages};
  }
  if(limits.maximum_initial_control_pages){
    const auto pages=out.capture.arena_.Allocate(limits.maximum_initial_control_pages*sizeof(NativeCapturedCatalogPage),alignof(NativeCapturedCatalogPage));
    if(!pages.ok()){out.capture={};out.error=NativeStorageMemoryError::resource_exhausted;return out;}
    auto* values=static_cast<NativeCapturedCatalogPage*>(pages.pointer);
    std::uninitialized_value_construct_n(values,limits.maximum_initial_control_pages);
    out.capture.initial_control_pages_={values,limits.maximum_initial_control_pages};
  }
  if(limits.maximum_name_tree_cells){
    static_assert(std::is_trivially_destructible_v<NativeCapturedNameTreeCell>);
    const auto cells=out.capture.arena_.Allocate(limits.maximum_name_tree_cells*sizeof(NativeCapturedNameTreeCell),alignof(NativeCapturedNameTreeCell));
    if(!cells.ok()){out.capture={};out.error=NativeStorageMemoryError::resource_exhausted;return out;}
    auto* values=static_cast<NativeCapturedNameTreeCell*>(cells.pointer);
    std::uninitialized_value_construct_n(values,limits.maximum_name_tree_cells);
    out.capture.name_tree_cells_={values,limits.maximum_name_tree_cells};
  }
  out.capture.text_={static_cast<byte*>(text.pointer),text.bytes};out.error=NativeStorageMemoryError::none;return out;
}
} // namespace scratchbird::storage::database
